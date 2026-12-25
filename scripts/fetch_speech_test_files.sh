#!/usr/bin/env bash
# Downloads the files of the real speech tests (tests/transcribe/test_transcribereal.cpp and
# test_transcribevad.cpp), each pinned by SHA-256, into <dir> and appends the variables the tests read
# to $GITHUB_ENV (or prints them when that is not set):
#   KK_WHISPER_MODEL  the tiny Whisper model (MIT, OpenAI Whisper by way of ggerganov/whisper.cpp)
#   KK_WHISPER_VAD    the Silero speech detector (MIT, ggml-org/whisper-vad)
#   KK_WHISPER_CLIP   the public-domain JFK excerpt shipped with whisper.cpp
#   KK_STEMS_MODEL    Open-Unmix UMX-HQ as ONNX (MIT), for tests/media/test_stems.cpp
# Usage: scripts/fetch_speech_test_files.sh <dir>
set -euo pipefail
DIR=${1:?usage: fetch_speech_test_files.sh <dir>}
mkdir -p "$DIR"
get() { # file url sha256
    curl -fsSL --retry 3 -o "$DIR/$1" "$2"
    echo "$3  $DIR/$1" | sha256sum -c - >/dev/null
}
get ggml-tiny-q5_1.bin https://huggingface.co/ggerganov/whisper.cpp/resolve/5359861c739e955e79d9a303bcbc70fb988958b1/ggml-tiny-q5_1.bin 818710568da3ca15689e31a743197b520007872ff9576237bda97bd1b469c3d7
get ggml-silero-v6.2.0.bin https://huggingface.co/ggml-org/whisper-vad/resolve/9ffd54a1e1ee413ddf265af9913beaf518d1639b/ggml-silero-v6.2.0.bin 2aa269b785eeb53a82983a20501ddf7c1d9c48e33ab63a41391ac6c9f7fb6987
get jfk.wav https://raw.githubusercontent.com/ggml-org/whisper.cpp/v1.9.6/samples/jfk.wav 59dfb9a4acb36fe2a2affc14bacbee2920ff435cb13cc314a08c13f66ba7860e
get umxhq.onnx https://huggingface.co/rostrumstudios/umxhq/resolve/6fbcfeab53e846b0fdbf4ae94ea5217453f785b9/umxhq.onnx b26b5f5a4ff0e919825d28b355bac648908a271f00990bf8ca2f238c87863ec9
OUT=${GITHUB_ENV:-/dev/stdout}
path() { if command -v cygpath >/dev/null 2>&1; then cygpath -m "$1"; else echo "$1"; fi; } # Windows runner
{
    echo "KK_WHISPER_MODEL=$(path "$DIR/ggml-tiny-q5_1.bin")"
    echo "KK_WHISPER_VAD=$(path "$DIR/ggml-silero-v6.2.0.bin")"
    echo "KK_STEMS_MODEL=$(path "$DIR/umxhq.onnx")"
    echo "KK_WHISPER_CLIP=$(path "$DIR/jfk.wav")"
} >>"$OUT"
