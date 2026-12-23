#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# package_windows.sh - makes the portable Windows folder Kinoklip-windows-x86_64/ (and the zip) from a finished
# MSYS2 UCRT64 build. Run it in an MSYS2 UCRT64 shell (docs/building-windows.md).
#
#   scripts/package_windows.sh [build-dir] [out-dir]     (defaults: build-win, dist/windows)
#
# Layout (like the Linux install, so the program finds share/kinoklip next to bin/):
#   bin/kinoklip.exe, the probe programs, Qt and MSYS2 DLLs, Qt plugins (windeployqt)
#   share/kinoklip/{plugins,plugin-examples,translations}
set -euo pipefail

ROOT=$(cd "$(dirname "$0")/.." && pwd)
BUILD=${1:-$ROOT/build-win}
OUT=${2:-$ROOT/dist/windows}
NAME=Kinoklip-windows-x86_64
DIR=$OUT/$NAME
PREFIX=${MSYSTEM_PREFIX:-/ucrt64}

log() { echo "package_windows: $*"; }

rm -rf "$DIR" "$OUT/$NAME.zip"
mkdir -p "$DIR/bin" "$DIR/share/kinoklip/translations"

for exe in kinoklip kinoklip-ofx-probe kinoklip-audio-probe kinoklip-hwenc-probe; do
    cp "$BUILD/$exe.exe" "$DIR/bin/"
done

# The speech engine (whisper.cpp): its DLLs next to the exe, the CPU variants in bin/kinoklip-ggml, the
# only folder the program loads them from (the fastest one the CPU supports is picked at run time).
for dll in whisper ggml ggml-base; do
    # MinGW: ggml drops the "lib" prefix, whisper keeps it
    for f in "$BUILD/$dll.dll" "$BUILD/lib$dll.dll"; do
        if [ -f "$f" ]; then cp "$f" "$DIR/bin/"; fi
    done
done
if ls "$BUILD"/kinoklip-ggml/ggml-cpu-*.dll >/dev/null 2>&1; then
    mkdir -p "$DIR/bin/kinoklip-ggml"
    cp "$BUILD"/kinoklip-ggml/ggml-cpu-*.dll "$DIR/bin/kinoklip-ggml/"
    log "speech engine: $(ls "$DIR/bin/kinoklip-ggml" | wc -l) CPU variants"
fi

# Qt: the platform plugin, image formats, multimedia backend, styles, TLS and the rest
windeployqt6 --release --no-translations --no-system-d3d-compiler --no-opengl-sw \
    --dir "$DIR/bin" "$DIR/bin/kinoklip.exe" || windeployqt-qt6 --release --dir "$DIR/bin" "$DIR/bin/kinoklip.exe"
# The Qt plugins windeployqt skips (it only follows imports of the exe): image formats, TLS, multimedia
for d in imageformats iconengines tls platforms styles multimedia generic networkinformation; do
    if [ -d "$PREFIX/share/qt6/plugins/$d" ]; then
        mkdir -p "$DIR/bin/$d"
        cp -n "$PREFIX/share/qt6/plugins/$d/"*.dll "$DIR/bin/$d/" 2>/dev/null || true
    fi
done

# libheif decodes HEIC/AVIF through runtime plugins (first, so their DLLs are collected too)
find "$PREFIX" \( -iname '*heif*.dll' -o -iname '*de265*.dll' -o -iname '*aom*.dll' -o -iname '*dav1d*.dll' \) 2>/dev/null | head -12 || true
if [ -d "$PREFIX/lib/libheif" ]; then
    mkdir -p "$DIR/bin/libheif"
    cp -r "$PREFIX/lib/libheif/." "$DIR/bin/libheif/"
fi

# ONNX Runtime (Background Removal): Microsoft's DLLs (MIT) from KK_ORT_DIR, laid out by the workflow
if [ -n "${KK_ORT_DIR:-}" ] && [ -d "$KK_ORT_DIR" ]; then
    cp "$KK_ORT_DIR"/*.dll "$DIR/bin/"
    cp "$KK_ORT_DIR/LICENSE" "$DIR/licence-onnxruntime.txt" 2>/dev/null || true
    cp "$KK_ORT_DIR/ThirdPartyNotices.txt" "$DIR/third-party-onnxruntime.txt" 2>/dev/null || true
else
    log "no KK_ORT_DIR: Background Removal reports itself unavailable"
fi

# Every MSYS2 DLL the programs and the plugins need, then a check with a clean PATH
python3 "$ROOT/scripts/windows_collect_dlls.py" "$DIR/bin" "$PREFIX" || COLLECT_FAILED=1

# Software OpenGL (Mesa llvmpipe) as a fallback for PCs without a usable GL driver is NOT bundled: Windows
# drivers provide opengl32.dll. (The CI runner copies it next to its test programs only.)

# Colour emoji for titles and captions (Noto Color Emoji, SIL OFL 1.1): KK_EMOJI_FONT, else a font package
mkdir -p "$DIR/share/kinoklip/fonts"
EMOJI=${KK_EMOJI_FONT:-}
[ -n "$EMOJI" ] || EMOJI=$(find "$PREFIX/share/fonts" -iname 'NotoColorEmoji*.ttf' 2>/dev/null | head -n1 || true)
if [ -n "$EMOJI" ] && [ -f "$EMOJI" ]; then
    cp "$EMOJI" "$DIR/share/kinoklip/fonts/NotoColorEmoji.ttf"
else
    log "WARNING: no Noto Color Emoji font (Windows' Segoe UI Emoji is used)"
fi

# Kinoklip's own data
mkdir -p "$DIR/share/kinoklip/plugins"
cp -r "$ROOT/plugins/bundled/." "$DIR/share/kinoklip/plugins/"
mkdir -p "$DIR/share/kinoklip/plugin-examples"
cp -r "$ROOT/plugins/examples/." "$DIR/share/kinoklip/plugin-examples/"
cp "$ROOT/docs/plugins/plugin.schema.json" "$DIR/share/kinoklip/"
for code in ru de uk es zh_CN; do
    f=$PREFIX/share/qt6/translations/qtbase_$code.qm
    if [ -f "$f" ]; then cp "$f" "$DIR/share/kinoklip/translations/"; else log "WARNING: no $f"; fi
done
cp "$ROOT/license.md" "$ROOT/attribution.md" "$DIR/" 2>/dev/null || true
if [ -n "${KK_NIGHTLY_BUILD:-}" ]; then
    mkdir -p "$DIR/share/kinoklip"
    echo "$KK_NIGHTLY_BUILD" > "$DIR/share/kinoklip/nightly-build"
fi

# Everything the installer (packaging/windows/kinoklip.iss) adds besides the package
cp "$ROOT/packaging/windows/kinoklip.ico" "$ROOT/packaging/windows/kinoklip-nightly.ico" "$OUT/"

du -sh "$DIR"
(cd "$OUT" && 7z a -tzip -mx=5 "$NAME.zip" "$NAME" >/dev/null 2>&1 || zip -qr "$NAME.zip" "$NAME")
ls -l "$OUT/$NAME.zip"
[ -z "${COLLECT_FAILED:-}" ] || { echo "package_windows: DLLs are missing (see above)"; exit 1; }
