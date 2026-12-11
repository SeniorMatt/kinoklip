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

# Every MSYS2 DLL the programs and the Qt plugins need (ntldd lists them recursively)
collect() {
    ntldd -R "$1" 2>/dev/null | awk '{print $3}' | tr '\\' '/' | grep -i "^$(cygpath -m "$PREFIX")\|^/ucrt64\|^[a-zA-Z]:/.*ucrt64" || true
}
for pass in 1 2 3; do
    for f in "$DIR"/bin/*.exe "$DIR"/bin/*.dll $(find "$DIR/bin" -mindepth 2 -name '*.dll'); do
        for dll in $(collect "$f"); do
            u=$(cygpath -u "$dll" 2>/dev/null || echo "$dll")
            [ -f "$u" ] && cp -n "$u" "$DIR/bin/"
        done
    done
done

# libheif decodes HEIC/AVIF through runtime plugins
if [ -d "$PREFIX/lib/libheif" ]; then
    mkdir -p "$DIR/bin/libheif"
    cp -r "$PREFIX/lib/libheif/." "$DIR/bin/libheif/"
fi

# Software OpenGL (Mesa llvmpipe) as a fallback for PCs without a usable GL driver is NOT bundled: Windows
# drivers provide opengl32.dll. (The CI runner copies it next to its test programs only.)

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
if [ -n "${KK_DEV_BUILD:-}" ]; then
    mkdir -p "$DIR/share/kinoklip"
    echo "$KK_DEV_BUILD" > "$DIR/share/kinoklip/dev-build"
fi

du -sh "$DIR"
(cd "$OUT" && 7z a -tzip -mx=5 "$NAME.zip" "$NAME" >/dev/null 2>&1 || zip -qr "$NAME.zip" "$NAME")
ls -l "$OUT/$NAME.zip"
