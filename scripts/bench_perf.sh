#!/bin/bash
# Perf baseline for Kinoklip 2.0: playback, render and ffmpeg floors on one GPU.
# Run inside the dev distrobox from the source root:
#   scripts/bench_perf.sh nv|intel [runs] > out.txt
# "nv" needs a wrapper that exposes the host NVIDIA libs (KK_NV_WRAP=/path/kkenv.sh).
# "intel" (KK_INTEL_WRAP adds the host iHD VAAPI driver) forces Mesa iris on the iGPU (DRI_PRIME), the closest match to a laptop iGPU.
set -u; export LC_ALL=C
GPU=${1:-nv}; RUNS=${2:-3}
B=${KK_BUILD:-build-perf}; P=$B/bench; OUT=${KK_BENCH_OUT:-/tmp/kkbench}; mkdir -p "$OUT"
M=tests/data/generated/perf
export QT_QPA_PLATFORM=offscreen
if [ "$GPU" = nv ]; then W=${KK_NV_WRAP:?set KK_NV_WRAP}; HWDEC=cuda; ENC=h264_nvenc
else W=${KK_INTEL_WRAP:-env}; export DRI_PRIME=pci-0000_00_02_0; HWDEC=vaapi; ENC=h264_vaapi; fi
ONLY=${KK_BENCH_ONLY:-play,render,floor}  # comma list of sections to run
T=10  # bench projects are 10 s long; floors read the same 10 s

t() { local s e; s=$(date +%s.%N); "$@" >/dev/null 2>&1; local rc=$?; e=$(date +%s.%N)
      printf '%.2f%s' "$(awk "BEGIN{print $e-$s}")" "$([ $rc = 0 ] || echo '(fail)')"; }

echo "# gpu=$GPU runs=$RUNS $(date -I) load=$(cut -d' ' -f1 /proc/loadavg)"
[[ $ONLY == *play* ]] && {
echo "## playback 1920x1080 viewer, full quality, 6 s (fps | dropped | ms/frame stages)"
for p in plain reverse speed2x speed05x titles color fusion effects audio hevc4k; do
  for r in $(seq "$RUNS"); do
    l=$(KK_PROJECT=$PWD/$P/$p.kkproj KK_VIEWER=1920x1080 KK_PERF_HW=1 $W $B/test_projectperf 2>&1 \
        | grep -o "| $p | .*" | head -n1)
    echo "play $p r$r ${l:-FAILED}"
  done
done
}
[[ $ONLY == *render* ]] && {
echo "## render whole project (seconds)"
for job in plain:youtube_1080p plain:h265_mp4 plain:master_prores_hq reverse:youtube_1080p \
           speed2x:youtube_1080p speed05x:youtube_1080p titles:youtube_1080p color:youtube_1080p \
           fusion:youtube_1080p effects:youtube_1080p audio:audio_wav hevc4k:youtube_4k; do
  p=${job%%:*}; pr=${job#*:}; ext=mp4
  case $pr in master_*) ext=mov;; audio_wav) ext=wav;; esac
  line="render $p $pr"
  for r in $(seq "$RUNS"); do line="$line $(t $W $B/kinoklip --render $P/$p.kkproj $OUT/$p-$pr.$ext --preset $pr)"; done
  echo "$line"
done
}
[[ $ONLY == *floor* ]] || exit 0
echo "## floors: ffmpeg alone (seconds)"
for f in screen_1080p60.mp4 hevc_2160p30.mp4; do
  hw=(-hwaccel "$HWDEC"); [ "$HWDEC" = vaapi ] && hw+=(-hwaccel_device /dev/dri/renderD128)
  line="floor decode-hw $f"; for r in $(seq "$RUNS"); do line="$line $(t $W ffmpeg -nostdin -y "${hw[@]}" -t $T -i $M/$f -f null -)"; done; echo "$line"
  line="floor decode-sw $f"; for r in $(seq "$RUNS"); do line="$line $(t $W ffmpeg -nostdin -y -t $T -i $M/$f -f null -)"; done; echo "$line"
done
if [ "$ENC" = h264_vaapi ]; then encargs=(-vaapi_device /dev/dri/renderD128 -vf format=nv12,hwupload -c:v h264_vaapi)
else encargs=(-c:v h264_nvenc); fi
line="floor transcode-$ENC screen_1080p60.mp4"
for r in $(seq "$RUNS"); do line="$line $(t $W ffmpeg -nostdin -y -t $T -i $M/screen_1080p60.mp4 "${encargs[@]}" -c:a aac $OUT/floor.mp4)"; done; echo "$line"
line="floor transcode-prores screen_1080p60.mp4"
for r in $(seq "$RUNS"); do line="$line $(t $W ffmpeg -nostdin -y -t $T -i $M/screen_1080p60.mp4 -c:v prores_ks -profile:v 3 -c:a pcm_s16le $OUT/floor.mov)"; done; echo "$line"
