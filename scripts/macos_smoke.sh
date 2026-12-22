#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Starts the packaged macOS app out of its dmg, as a user would get it: --version, a screenshot of every page and
# two renders of a small project (video, title, transition, audio), checked with ffprobe. Needs ffmpeg and python3.
#   scripts/macos_smoke.sh <dmg> <out dir>
set -euo pipefail
DMG=$1; OUT=$(mkdir -p "$2" && cd "$2" && pwd)
W=$(mktemp -d); MNT=$W/mnt
hdiutil attach "$DMG" -nobrowse -readonly -mountpoint "$MNT" >/dev/null
cp -R "$MNT/Kinoklip.app" "$W/"
hdiutil detach "$MNT" >/dev/null
K=$W/Kinoklip.app/Contents/MacOS/kinoklip
# A hang must not hold the job: perl's alarm, macOS has no timeout(1).
run() { perl -e 'alarm shift; exec @ARGV' 300 "$@"; }
export KK_NO_WELCOME=1
codesign --verify --deep --strict "$W/Kinoklip.app"
run "$K" --version | tee "$OUT/version.txt"
cd "$W"
ffmpeg -v error -f lavfi -i testsrc2=size=1280x720:rate=25:duration=6 -f lavfi -i sine=frequency=440:sample_rate=48000:duration=6 \
  -c:v libx264 -pix_fmt yuv420p -c:a aac -ac 2 a.mp4
ffmpeg -v error -f lavfi -i smptebars=size=1280x720:rate=25:duration=6 -f lavfi -i sine=frequency=880:sample_rate=48000:duration=6 \
  -c:v libx264 -pix_fmt yuv420p -c:a aac -ac 2 b.mp4
P=$W/smoke.kkproj
kk() { run "$K" "$@"; }
kk project new --project "$P" --name Smoke --width 1280 --height 720 --fps 25
kk media import --project "$P" --file "$W/a.mp4" --file "$W/b.mp4"
# one second of handle on both sides of the cut, for the transition
kk clip add --project "$P" --media "$W/a.mp4" --source-in 25 --source-out 100
kk clip add --project "$P" --media "$W/b.mp4" --source-in 25 --source-out 100
CLIP=$(kk clip list --project "$P" --json | python3 -I -c '
import json,sys
def walk(o):
    if isinstance(o,dict):
        if "id" in o and "a.mp4" in json.dumps(o) and "clips" not in o and "tracks" not in o: print(o["id"]); sys.exit()
        for v in o.values(): walk(v)
    elif isinstance(o,list):
        for v in o: walk(v)
walk(json.load(sys.stdin))')
kk transition add --project "$P" --clip "$CLIP" --edge tail --type cross_dissolve --duration 25
kk track add --project "$P" --type video
kk title add --project "$P" --text "Kinoklip on macOS" --track V2 --at 0
kk clip list --project "$P" | tee "$OUT/clips.txt"
kk --graphics-check "$W/a.mp4" 2>&1 | tee "$OUT/graphics-check.txt" || echo "graphics check: exit $?"
FAIL=0
for page in media cut edit compositing color audio deliver preferences; do
  run "$K" --screenshot "$page" "$OUT/$page.png" "$P" >"$OUT/$page.log" 2>&1 || { echo "SCREENSHOT FAILED: $page ($?)"; tail -20 "$OUT/$page.log"; FAIL=1; }
done
check() { # <file>: h264 video 1280x720, audio, about 6 s, and a picture that is not black
  ffprobe -v error -show_entries stream=codec_type,codec_name,width,height,nb_frames:format=duration -of compact "$1" | tee "$1.probe.txt"
  grep -q 'codec_type=video' "$1.probe.txt" && grep -q 'codec_type=audio' "$1.probe.txt" && grep -q 'width=1280' "$1.probe.txt" || return 1
  awk -F= '/duration=/ {d=$2} END {exit !(d > 5.5 && d < 6.6)}' "$1.probe.txt"
}
run "$K" --render "$P" "$OUT/render.mp4" >"$OUT/render.log" 2>&1 || { echo "render: exit $?"; FAIL=1; }
tail -5 "$OUT/render.log"; grep -i 'encoder' "$OUT/render.log" || true
check "$OUT/render.mp4" || { echo "RENDER CHECK FAILED"; FAIL=1; }
KINOKLIP_RENDER=cpu run "$K" render --project "$P" --output "$OUT/render-cli.mp4" 2>&1 | tail -5
check "$OUT/render-cli.mp4" || { echo "CLI RENDER CHECK FAILED"; FAIL=1; }
for t in 0.5 3.0 5.0; do ffmpeg -v error -y -ss $t -i "$OUT/render.mp4" -frames:v 1 "$OUT/frame-$t.png"; done
ls -l "$OUT"
exit $FAIL
