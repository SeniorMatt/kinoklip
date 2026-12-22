#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# publish_nightly.sh -- puts the nightly build on GitHub as the rolling "nightly" pre-release:
# https://github.com/SeniorMatt/kinoklip/releases/tag/nightly
#
# Usage: scripts/publish_nightly.sh [notes-file]
#        scripts/publish_nightly.sh --notes-only   (rewrites the page text of the current nightly release)
#        scripts/publish_nightly.sh --from DIR     (GitHub Actions, .github/workflows/nightly.yml: the
#                                               files come from DIR, the commit is already on GitHub)
#
# DIR holds KinoklipNightly-x86_64.AppImage + .zsync (required) and, when the daily run made them,
# KinoklipNightly-aarch64.AppImage + .zsync, KinoklipNightly-windows-x86_64{.zip,-setup.exe} and
# KinoklipNightly-macos-arm64.dmg (missing when the macOS build failed; the page text says so). The
# release keeps exactly that set, replaced on every publish, and the "nightly" tag moves to the
# build's commit. The page text ends with a marker "kk-nightly-sha: <commit>" that nightly.yml reads
# to skip a day without new commits, and the in-app updater reads to see a newer nightly. Windows
# files get a .sha256 next to them (the in-app updater verifies it). A nightly AppImage opened with
# Gear Lever updates from here: its update information looks for KinoklipNightly-* in the newest
# release that has them. Release copies look for Kinoklip-* and never see these files.
#
# Old "Dev" AppImages (before the rename) look for KinoklipDev-*.zsync in the newest release, so
# the x86_64 AppImage is also published once under that name, with the .zsync header rewritten; it
# can go after a few months (docs/releases/readme.md).
set -euo pipefail

cd "$(dirname "${BASH_SOURCE[0]}")/.."
OUT=dist/nightly
TAG=nightly

log() { echo "publish_nightly: $*" >&2; }
NOTES_ONLY=
FROM_CI=
if [ "${1:-}" = --notes-only ]; then NOTES_ONLY=1; shift; fi
if [ "${1:-}" = --from ]; then
    [ -n "${2:-}" ] || { log "--from needs a directory"; exit 2; }
    OUT="$2"
    FROM_CI=1
    shift 2
    export APPIMAGE_EXTRACT_AND_RUN=1 # no FUSE on a CI runner
fi
IMAGE="$OUT/KinoklipNightly-x86_64.AppImage"
FROM_CI_COMMIT=""
[ -f "$OUT/commit.txt" ] && FROM_CI_COMMIT="$(tr -d '[:space:]' < "$OUT/commit.txt")"
[ -f "$IMAGE" ] && [ -f "$IMAGE.zsync" ] || { log "no $IMAGE (+ .zsync): run scripts/nightly_build.sh"; exit 1; }

STAMP="$("$IMAGE" --version 2>/dev/null | tail -n1)" # "Kinoklip 1.9.0 nightly (abc1234)"
COMMIT="$(sed -n 's/.*nightly (\([0-9a-f]*\)).*/\1/p' <<<"$STAMP")"
[ -z "$FROM_CI_COMMIT" ] || COMMIT="$FROM_CI_COMMIT"
[ -n "$COMMIT" ] || { log "cannot read the commit from: $STAMP"; exit 1; }
git cat-file -e "$COMMIT^{commit}" || { log "unknown commit $COMMIT"; exit 1; }
[ -n "$FROM_CI" ] || git merge-base --is-ancestor "$COMMIT" origin/main 2>/dev/null || {
    log "pushing main (the nightly build's commit must be on GitHub)"
    git push -q origin main
}

FILES=$(cd "$OUT" && ls KinoklipNightly-* 2>/dev/null | grep -v '\.sha256$' | sort)
(cd "$OUT" && sha256sum $FILES > SHA256SUMS-nightly.txt)
for f in $FILES; do
    case "$f" in *windows* | *macos*) (cd "$OUT" && sha256sum "$f" > "$f.sha256") ;; esac
done

NOTES="${1:-}"
if [ -z "$NOTES" ]; then
    NOTES="$(mktemp)"
    trap 'rm -f "$NOTES"' EXIT
    LAST="$(git describe --tags --abbrev=0 --match 'v*' "$COMMIT")"
    {
        # Centred icon (resources/icons/app/kinoklip-nightly.aseprite), name, download link; then the
        # changes users see (docs, packaging and script commits left out), up to the first ";".
        RAW="https://raw.githubusercontent.com/SeniorMatt/kinoklip/$COMMIT/resources/icons/app"
        DL="https://github.com/SeniorMatt/kinoklip/releases/download/$TAG/KinoklipNightly-x86_64.AppImage"
        echo "<p align=\"center\"><img src=\"$RAW/kinoklip-nightly-128.png\" width=\"128\" alt=\"Kinoklip Nightly\"></p>"
        echo "<p align=\"center\">The next version, built $(date -u +%F) from <code>$COMMIT</code></p>"
        echo "<p align=\"center\"><a href=\"$DL\"><b>Download KinoklipNightly-x86_64.AppImage</b></a></p>"
        echo
        echo "> [!WARNING]"
        echo "> The automatic tests passed, but nobody has used this build yet. Keep backups of your projects."
        echo
        echo "Windows: the zip is portable and the -setup.exe installs per user; both can update from inside the app (Help > Check for Updates)."
        echo
        if [ -f "$OUT/KinoklipNightly-macos-arm64.dmg" ]; then
            echo "macOS (preview, Apple silicon): KinoklipNightly-macos-arm64.dmg is not notarized; after the first try, allow it in System Settings > Privacy & Security > Open Anyway."
        elif [ -n "$FROM_CI" ]; then
            echo "macOS: the preview build or its tests failed for this commit, so there is no dmg today."
        fi
        echo
        echo "Open it with Gear Lever once, and every new nightly build arrives as a one-click update."
        echo
        echo "### New since ${LAST#v}"
        git log --no-merges --format='%s' "$LAST..$COMMIT" |
            { grep -vE '^(Docs|Notes|Nix|Readme|Roadmap|Menu reference|Release notes|Status|CI|Tests?|Nightly channel|Nightly icon|Nightly release page|Nightly builds|Release pages?|publish_nightly|nightly_build|package_linux|check_[a-z_]+|scripts?)\b' || true; } |
            sed -E 's/;.*//; s/ \([^)]*$//' | sed 's/^/- /' > "$NOTES.list"
        if [ -s "$NOTES.list" ]; then cat "$NOTES.list"; else echo "- Nothing yet: the same as the ${LAST#v} release"; fi
        rm -f "$NOTES.list"
        echo
        echo "<!-- kk-nightly-sha: $COMMIT -->"
    } > "$NOTES"
fi

if [ -n "$NOTES_ONLY" ]; then
    gh release edit "$TAG" --notes-file "$NOTES" >/dev/null
    log "page text rewritten"
    exit 0
fi

git tag -f "$TAG" "$COMMIT" >/dev/null
git push -q -f origin "refs/tags/$TAG"

if gh release view "$TAG" >/dev/null 2>&1; then
    gh release edit "$TAG" --title "Kinoklip Nightly" --notes-file "$NOTES" \
        --prerelease --latest=false --draft=false >/dev/null
else
    gh release create "$TAG" --verify-tag --title "Kinoklip Nightly" \
        --notes-file "$NOTES" --prerelease --latest=false >/dev/null
fi
# The AppImages first, the .zsync files last: an updater that reads a new .zsync finds the new file.
UPLOADS=$(cd "$OUT" && ls KinoklipNightly-* | grep -v '\.zsync$')
for f in $UPLOADS; do gh release upload "$TAG" "$OUT/$f" --clobber; done
for f in $(cd "$OUT" && ls KinoklipNightly-*.zsync 2>/dev/null); do gh release upload "$TAG" "$OUT/$f" --clobber; done
gh release upload "$TAG" "$OUT/SHA256SUMS-nightly.txt" --clobber

# Alias for builds made before the rename (see the header).
LEG="$(mktemp -d)"
cp "$IMAGE" "$LEG/KinoklipDev-x86_64.AppImage"
python3 -I - "$IMAGE.zsync" "$LEG/KinoklipDev-x86_64.AppImage.zsync" <<'PY'
import sys
data = open(sys.argv[1], "rb").read()
head, sep, tail = data.partition(b"\n\n")
head = head.replace(b"KinoklipNightly-", b"KinoklipDev-")
open(sys.argv[2], "wb").write(head + sep + tail)
PY
gh release upload "$TAG" "$LEG/KinoklipDev-x86_64.AppImage" --clobber
gh release upload "$TAG" "$LEG/KinoklipDev-x86_64.AppImage.zsync" --clobber
rm -rf "$LEG"

# Assets that are no longer part of the set (an arm64 file of a day that built none stays: a failed
# day publishes nothing at all, so the set is always complete).
gh release view "$TAG" --json assets -q '.assets[].name' |
    { grep -E '^Kinoklip-(dev|nightly)-' || true; } | while read -r a; do gh release delete-asset "$TAG" "$a" -y; done

# A day whose macOS build failed must not keep an older dmg next to newer files.
if [ -n "$FROM_CI" ] && [ ! -f "$OUT/KinoklipNightly-macos-arm64.dmg" ]; then
    for a in KinoklipNightly-macos-arm64.dmg KinoklipNightly-macos-arm64.dmg.sha256; do
        gh release delete-asset "$TAG" "$a" -y >/dev/null 2>&1 || true
    done
fi

log "published $STAMP: https://github.com/SeniorMatt/kinoklip/releases/tag/$TAG"
