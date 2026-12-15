#!/bin/bash
# Perf baseline for Kinoklip 2.0: playback, render and ffmpeg floors on one GPU.
# Run inside the dev distrobox from the source root:
#   scripts/bench_perf.sh nv|intel [runs] > out.txt
# "nv" needs a wrapper that exposes the host NVIDIA libs (KK_NV_WRAP=/path/kkenv.sh).
# "intel" (scripts/bench_intel_env.sh adds the host iHD VAAPI driver; without it VAAPI is unavailable and the export silently uses libx264) forces Mesa iris on the iGPU (DRI_PRIME), the closest match to a laptop iGPU.
set -u; export LC_ALL=C
GPU=${1:-nv}; RUNS=${2:-3}
B=${KK_BUILD:-build-perf}; P=$B/bench; OUT=${KK_BENCH_OUT:-/tmp/kkbench}; mkdir -p "$OUT"
M=tests/data/generated/perf
# Never mix GPUs in one cache: the hardware-encoder probe result is cached on disk and a stale
# "unavailable" (probed without the NVIDIA libs) silently falls back to libx264/libx265.
export XDG_CACHE_HOME=$OUT/cache-$GPU
# Qt on Wayland renders on the compositor's GPU (the Intel iGPU here), so "nv" must use the
# offscreen platform (NVIDIA EGL device) to really measure NVIDIA; "intel" uses Wayland (iris).
if [ "$GPU" = nv ]; then export QT_QPA_PLATFORM=${QT_QPA_PLATFORM_NV:-offscreen}
else export QT_QPA_PLATFORM=${QT_QPA_PLATFORM_INTEL:-wayland}; fi
if [ "$GPU" = nv ]; then W=${KK_NV_WRAP:?set KK_NV_WRAP}; HWDEC=cuda; ENC=h264_nvenc; ENC5=hevc_nvenc
else W=${KK_INTEL_WRAP:-$PWD/scripts/bench_intel_env.sh}; export DRI_PRIME=pci-0000_00_02_0; HWDEC=vaapi; ENC=h264_vaapi; ENC5=hevc_vaapi; fi
ONLY=${KK_BENCH_ONLY:-play,render,floor,cpu}  # comma list of sections to run
T=10  # bench projects are 10 s long; floors read the same 10 s

t() { local s e; s=$(date +%s.%N); "$@" >/dev/null 2>&1; local rc=$?; e=$(date +%s.%N)
      printf '%.2f%s' "$(awk "BEGIN{print $e-$s}")" "$([ $rc = 0 ] || echo '(fail)')"; }

echo "# gpu=$GPU runs=$RUNS $(date -I) load=$(cut -d' ' -f1 /proc/loadavg)"
[[ $ONLY == *play* ]] && {
echo "## playback 1920x1080 viewer, full quality, 6 s (fps | dropped | ms/frame stages)"
for p in plain prores reverse speed2x speed05x titles color fusion effects audio hevc4k; do
  for r in $(seq "$RUNS"); do
    l=$(KK_PROJECT=$PWD/$P/$p.kkproj KK_VIEWER=1920x1080 KK_PERF_HW=1 $W $B/test_projectperf 2>&1 \
        | grep -o "| $p | .*" | head -n1)
    echo "play $p r$r ${l:-FAILED}"
  done
done
}
[[ $ONLY == *render* ]] && {
echo "## render whole project (seconds)"
for job in plain:youtube_1080p plain:h265_mp4 plain:master_prores_hq prores:master_prores_hq prores:youtube_1080p reverse:youtube_1080p \
           speed2x:youtube_1080p speed05x:youtube_1080p titles:youtube_1080p color:youtube_1080p \
           fusion:youtube_1080p effects:youtube_1080p audio:audio_wav hevc4k:youtube_4k hevc4k:h265_mp4; do
  p=${job%%:*}; pr=${job#*:}; ext=mp4
  case $pr in master_*) ext=mov;; audio_wav) ext=wav;; esac
  line="render $p $pr"
  for r in $(seq "$RUNS"); do line="$line $(t $W $B/kinoklip --render $P/$p.kkproj $OUT/$p-$pr.$ext --preset $pr)"; done
  echo "$line"
done
}
[[ $ONLY == *floor* ]] && {
echo "## floors: ffmpeg alone (seconds)"
for f in screen_1080p60.mp4 hevc_2160p30.mp4; do
  hw=(-hwaccel "$HWDEC"); [ "$HWDEC" = vaapi ] && hw+=(-hwaccel_device /dev/dri/renderD128)
  line="floor decode-hw $f"; for r in $(seq "$RUNS"); do line="$line $(t $W ffmpeg -nostdin -y "${hw[@]}" -t $T -i $M/$f -f null -)"; done; echo "$line"
  line="floor decode-sw $f"; for r in $(seq "$RUNS"); do line="$line $(t $W ffmpeg -nostdin -y -t $T -i $M/$f -f null -)"; done; echo "$line"
done
encargs() { # $1 = encoder name
  case $1 in
    *_vaapi) echo "-vaapi_device /dev/dri/renderD128 -vf format=nv12,hwupload -c:v $1";;
    *) echo "-c:v $1";; esac; }
fl() { # name, input, extra input args, encoder args, ext
  local line="floor $1"; for r in $(seq "$RUNS"); do
    line="$line $(t $W ffmpeg -nostdin -y -t $T $3 -i $2 $4 $OUT/floor.$5)"; done; echo "$line"; }
fl "transcode-$ENC screen_1080p60.mp4" $M/screen_1080p60.mp4 "" "$(encargs $ENC) -c:a aac" mp4
fl "transcode-$ENC5 screen_1080p60.mp4" $M/screen_1080p60.mp4 "" "$(encargs $ENC5) -c:a aac" mp4
fl "transcode-prores screen_1080p60.mp4" $M/screen_1080p60.mp4 "" "-c:v prores_ks -profile:v 3 -c:a pcm_s16le" mov
fl "transcode-prores prores_1080p60.mov" $M/prores_1080p60.mov "" "-c:v prores_ks -profile:v 3" mov
fl "transcode-$ENC prores_1080p60.mov" $M/prores_1080p60.mov "" "$(encargs $ENC)" mp4
fl "decode-sw prores_1080p60.mov" $M/prores_1080p60.mov "" "-f null" null
fl "transcode-$ENC hevc_2160p30.mp4" $M/hevc_2160p30.mp4 "" "$(encargs $ENC)" mp4
fl "transcode-$ENC5 hevc_2160p30.mp4" $M/hevc_2160p30.mp4 "" "$(encargs $ENC5)" mp4
fl "audio-fx bench_sine.wav" $M/bench_sine.wav "" "-af equalizer=f=100:g=2,acompressor -c:a pcm_s16le" wav
}
# playback CPU of the audio project (user+sys seconds for the 6 s run, with audio output off by KK_NO_AUDIO)
[[ $ONLY == *cpu* ]] && for p in plain audio; do
  line="cpu $p"; for r in $(seq "$RUNS"); do
    KK_NO_AUDIO=1 KK_PROJECT=$PWD/$P/$p.kkproj KK_VIEWER=1920x1080 KK_PERF_HW=1 /usr/bin/time -o $OUT/cpu.txt -f '%U %S' $W $B/test_projectperf >/dev/null 2>&1
    c=$(awk '{printf "%.1f", $1+$2}' $OUT/cpu.txt)
    line="$line $c"; done; echo "$line"; done
