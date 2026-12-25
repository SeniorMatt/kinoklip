set -e
base=https://incompetech.com/music/royalty-free/mp3-royaltyfree
mkdir -p songs
for t in "Carefree" "Aitech" "Inspired" "Local Forecast" "Heartbreaking" "Americana" "Starting Out Waltz Vivace" "Starting Out Waltz Allegretto" "Cipher2" "Sneaky Snitch"; do
  curl -sfL -o "songs/$t.mp3" "$base/$(echo "$t" | sed 's/ /%20/g').mp3" || { echo "missing $t"; continue; }
  ffmpeg -v error -i "songs/$t.mp3" -ac 2 -ar 48000 -f f32le "songs/$t.f32"
done
curl -sfL -A "media-check/1.0" -o "songs/Chopin rubato.ogg" "https://commons.wikimedia.org/wiki/Special:FilePath/Chopin-waltz-op-69-no-1-in-a-flat-major.ogg" && ffmpeg -v error -i "songs/Chopin rubato.ogg" -ac 2 -ar 48000 -f f32le "songs/Chopin rubato.f32" || echo missing Chopin
def=""; grep -q confidence src/core/MusicRemix.h && def=-DHAS_CONFIDENCE
g++ -std=c++20 -O2 -fPIC $def -Isrc $(pkg-config --cflags Qt6Core) probe/probe.cpp src/core/MusicRemix.cpp $(pkg-config --libs Qt6Core) -o probe/probe
cd songs && ../probe/probe *.f32 | sed 's/\.f32//'
