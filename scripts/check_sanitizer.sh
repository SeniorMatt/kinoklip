#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Build with UndefinedBehaviorSanitizer or ThreadSanitizer, run tests and list the findings.
# (AddressSanitizer with leak checks is scripts/check_leaks.sh.)
#
#   scripts/check_sanitizer.sh undefined|thread [build dir] [ctest -R pattern]
#
# Environment: KK_JOBS (default 2), KK_SAN_TIMEOUT per test in seconds (default 1800).
# The findings are printed once each, with a count, and kept in <build dir>/sanitizer-logs.
# Exit code: 0 clean, 1 a finding or a failed test, 2 build or setup failure.
set -u
cd "$(dirname "$0")/.." || exit 2
SAN=${1:-}
case "$SAN" in
  undefined) DEFAULT='^test_(timeline|timelinemodel|edit|editops|project|projectfile|projectmerge|title|titles|keyframes|retime|audio|audiodsp|mixer|color|grade|masks|export|clonetool|remoterender|commands|subtitles|media)' ;;
  thread) DEFAULT='^test_(playbackengine|playbacklogic|playbackgap|videodecoder|mediacache|varispeed|compviewerview|comprender|rendermemory|export|clonetool|remoterender|audioengine|renderqueue)' ;;
  *) echo "usage: $0 undefined|thread [build dir] [ctest -R pattern]" >&2; exit 2 ;;
esac
BUILD=${2:-build-$SAN}
PATTERN=${3:-$DEFAULT}
JOBS=${KK_JOBS:-2}
[ -f "$BUILD/build.ninja" ] ||
  cmake -S . -B "$BUILD" -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo -DKK_SANITIZE="$SAN" || exit 2
mapfile -t TARGETS < <(ctest --test-dir "$BUILD" -N -R "$PATTERN" |
  sed -n 's/^ *Test *#[0-9]*: \(test_[A-Za-z0-9_]*\)$/\1/p')
[ ${#TARGETS[@]} -gt 0 ] || { echo "no test matches the pattern"; exit 2; }
cmake --build "$BUILD" -j"$JOBS" --target "${TARGETS[@]}" || { echo "build failed"; exit 2; }
LOGS=$(realpath -m "$BUILD/sanitizer-logs")
rm -rf "$LOGS"; mkdir -p "$LOGS"
export UBSAN_OPTIONS="print_stacktrace=1:halt_on_error=0:log_path=$LOGS/finding"
export TSAN_OPTIONS="halt_on_error=0:second_deadlock_stack=1:exitcode=0:log_path=$LOGS/finding:suppressions=$(pwd)/scripts/tsan.supp"
export QT_QPA_PLATFORM=offscreen KK_NO_AUDIO=1
ctest --test-dir "$BUILD" -j"$JOBS" --timeout "${KK_SAN_TIMEOUT:-1800}" --output-on-failure \
  -R "$PATTERN" > "$LOGS/ctest.log" 2>&1
CT=$?
tail -n 40 "$LOGS/ctest.log"
echo "== findings ($SAN) =="
if [ "$SAN" = undefined ]; then
  FOUND=$(cat "$LOGS"/finding.* 2>/dev/null | grep -a "runtime error:" | sort | uniq -c | sort -rn)
else
  FOUND=$(cat "$LOGS"/finding.* 2>/dev/null | grep -a "^SUMMARY: ThreadSanitizer" | sort | uniq -c | sort -rn)
fi
echo "${FOUND:-none}"
[ "$CT" = 0 ] && [ -z "$FOUND" ]
