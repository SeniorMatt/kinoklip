#!/bin/sh
# Usage: fetch_ai_test_clip.sh DIR
# Fetches two seconds of Tears of Steel (CC BY 3.0, (c) Blender Foundation, mango.blender.org),
# the real footage of test_aireal, as DIR/tos.mkv. Not part of the repository.
set -eu
dir=$1
mkdir -p "$dir"
[ -s "$dir/tos.mkv" ] && exit 0
url=https://download.blender.org/demo/movies/ToS/tears_of_steel_720p.mov
for try in 1 2 3 4 5 6; do
    if ffmpeg -y -v error -ss 25 -i "$url" -frames:v 49 -an -c:v ffv1 "$dir/part.mkv"; then
        mv "$dir/part.mkv" "$dir/tos.mkv"
        exit 0
    fi
    sleep $((try * 30)) # the server limits how often it is asked
done
exit 1
