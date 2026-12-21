#!/bin/bash
# Build the working tree on GitHub Actions (never locally) and fetch the bench binaries.
#   scripts/ci_build.sh [tests=quick|none|full|leaks] [perf=1|0]
# Snapshots tracked + new files of src tests scripts cmake resources CMakeLists.txt .github on top of HEAD
# (own temporary index, the real one is untouched), force-pushes it to branch perf-ci, dispatches linux-build.yml,
# waits, downloads into build-ci/<shortsha>/ ($B/kinoklip, $B/test_projectperf, $B/bench -> build-perf/bench)
# and prints that directory. Use it as KK_BUILD=<dir> for scripts/bench_perf.sh.
# KK_CI_EXCLUDE="paths" builds those paths as in HEAD.
# KK_CI_BASE=<commit> builds that commit's sources with HEAD's workflow. KK_CI_BRANCH=<name> uses that branch instead of perf-ci
# (separate branches build in parallel; one branch queues, e.g. next to a 5 h leaks run).
# KK_CI_HEAD=1 builds exactly HEAD plus the workflow file (no working-tree changes).
set -eu
BRANCH=${KK_CI_BRANCH:-perf-ci}
TESTS=${1:-quick}; PERF=${2:-1}
cd "$(dirname "$0")/.."; ROOT=$PWD
GH() { if command -v gh >/dev/null; then gh "$@"; else distrobox enter dev -- gh "$@"; fi; }
TMPI=$(mktemp -u "${TMPDIR:-/tmp}/kk-ci-index.XXXXXX"); trap 'rm -f "$TMPI"' EXIT
export GIT_INDEX_FILE=$TMPI
if [ -n "${KK_CI_BASE:-}" ]; then   # build another commit's sources with HEAD's workflow (e.g. a before/after bench base)
  git read-tree "$KK_CI_BASE"; git rm -rqf --cached .github; git read-tree --prefix=.github/ HEAD:.github; KK_CI_HEAD=1
else git read-tree HEAD; fi
git add -A -- .github
[ -n "${KK_CI_HEAD:-}" ] || for d in src tests scripts cmake resources CMakeLists.txt .github; do [ -e "$d" ] && git add -A -- "$d"; done
[ -z "${KK_CI_EXCLUDE:-}" ] || git reset -q HEAD -- $KK_CI_EXCLUDE   # paths to build as in HEAD, e.g. "src/render/GlGrade.cpp src/render/GlGrade.h"
TREE=$(git write-tree)
COMMIT=$(git -c user.name="Senior Matthew" -c user.email="ci@localhost" commit-tree "$TREE" -p HEAD -m "ci snapshot")
unset GIT_INDEX_FILE
SHORT=$(echo "$COMMIT" | cut -c1-7)
echo "snapshot $SHORT (working copy on $(git rev-parse --short HEAD))" >&2
git push -q --force origin "$COMMIT:refs/heads/$BRANCH"
T0=$(date -u +%Y-%m-%dT%H:%M:%SZ)
GH workflow run linux-build.yml --ref $BRANCH -f ref="$COMMIT" -f tests="$TESTS" -f only="${KK_CI_ONLY:-}" -f perf="$([ "$PERF" = 0 ] && echo false || echo true)" >/dev/null
RUN=
for i in $(seq 30); do
  sleep 4
  RUN=$(GH run list --workflow linux-build.yml --branch $BRANCH --event workflow_dispatch --limit 5 --json databaseId,createdAt \
        -q "[.[]|select(.createdAt>=\"$T0\")]|sort_by(.createdAt)|last|.databaseId // empty") || true
  [ -n "$RUN" ] && break
done
[ -n "$RUN" ] || { echo "run not found" >&2; exit 1; }
echo "run $RUN https://github.com/SeniorMatt/kinoklip/actions/runs/$RUN" >&2
S0=$(date +%s)
FAILED=0
GH run watch "$RUN" --exit-status --interval 30 >/dev/null 2>&1 || FAILED=1
if [ $FAILED = 1 ]; then
  echo "CI FAILED (run $RUN). Last 30 lines of the failing step:" >&2
  GH run view "$RUN" --log-failed 2>&1 | tail -n 30 >&2
  # the perf bundle is uploaded before the tests run: a red test step still leaves a usable bench build
  GH run view "$RUN" --json jobs -q '.jobs[].steps[]|select(.name=="Tests" and .conclusion=="failure")|.name' | grep -q Tests && [ "$PERF" != 0 ] \
    || exit 1
  echo "WARNING: only the Tests step failed; bench binaries are still fetched" >&2
fi
[ $FAILED = 0 ] && echo "CI ok after $(( $(date +%s) - S0 )) s of watching" >&2
OUT=$ROOT/build-ci/$SHORT; rm -rf "$OUT"; mkdir -p "$OUT"
if [ "$PERF" != 0 ]; then
  GH run download "$RUN" -n kinoklip-perf-x86_64 -D "$OUT/.dl" >/dev/null
  zstd -dc "$OUT/.dl/kinoklip-perf-x86_64.tar.zst" | tar -C "$OUT" -xf -
  rm -rf "$OUT/.dl"
  [ -e "$ROOT/build-perf/bench" ] && ln -sfn "$ROOT/build-perf/bench" "$OUT/bench"
fi
echo "$OUT"
