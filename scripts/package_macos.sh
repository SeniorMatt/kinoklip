#!/bin/bash
# Package build/kinoklip.app into an unsigned (ad-hoc signed) Kinoklip-<version>-macos-arm64.dmg (runs on a Mac).
#   scripts/package_macos.sh <build dir> <version> <out dir>     (the dmg is named after the architecture of the Mac it runs on)
#   KK_NIGHTLY_BUILD=<short commit>  makes it a nightly (the marker file the program reads)
# Steps: .icns from resources/icons/app, macdeployqt, dylibbundler for what it left (FFmpeg etc.), a check that
# nothing points to /opt/homebrew or /usr/local, ad-hoc codesign, dmg.
set -eu
B=$1; V=$2; OUT=$3
ROOT=$(cd "$(dirname "$0")/.." && pwd)
APP=$B/Kinoklip.app
[ -d "$APP" ] || APP=$(find "$B" -maxdepth 2 -name '*.app' | head -1)
mkdir -p "$OUT"
# icon
IS=$B/Kinoklip.iconset; rm -rf "$IS"; mkdir -p "$IS"
SRC=$ROOT/resources/icons/app/kinoklip-512.png
if [ -n "${KK_NIGHTLY_BUILD:-}" ]; then SRC=$ROOT/resources/icons/app/kinoklip-nightly-512.png; fi
for s in 16 32 64 128 256 512; do sips -z $s $s "$SRC" --out "$IS/r$s.png" >/dev/null; done
mv "$IS/r16.png" "$IS/icon_16x16.png";   cp "$IS/r32.png" "$IS/icon_16x16@2x.png"
mv "$IS/r32.png" "$IS/icon_32x32.png";   mv "$IS/r64.png" "$IS/icon_32x32@2x.png"
mv "$IS/r128.png" "$IS/icon_128x128.png"; cp "$IS/r256.png" "$IS/icon_128x128@2x.png"
mv "$IS/r256.png" "$IS/icon_256x256.png"; cp "$IS/r512.png" "$IS/icon_256x256@2x.png"
mv "$IS/r512.png" "$IS/icon_512x512.png"
mkdir -p "$APP/Contents/Resources"
iconutil -c icns "$IS" -o "$APP/Contents/Resources/Kinoklip.icns"
# Qt frameworks and plugins, then everything else the program links (FFmpeg and its codec libraries)
EXE=$APP/Contents/MacOS/kinoklip
# The helper programs Kinoklip starts from its own folder (plugin and hardware encoder probes)
HELPERS=
for h in kinoklip-ofx-probe kinoklip-hwenc-probe kinoklip-audio-probe; do
  cp "$B/$h" "$APP/Contents/MacOS/$h"; HELPERS="$HELPERS -executable=$APP/Contents/MacOS/$h"
done
# share/kinoklip (bundled plugins, nightly marker): data belongs in Resources; Contents/share points there
SHARE=$APP/Contents/Resources/share/kinoklip
rm -rf "$APP/Contents/Resources/share" "$APP/Contents/share"; mkdir -p "$SHARE"
cp -R "$ROOT/plugins/bundled" "$SHARE/plugins"
cp -R "$ROOT/plugins/examples" "$SHARE/plugin-examples"
cp "$ROOT/docs/plugins/plugin.schema.json" "$SHARE/"
if [ -n "${KK_NIGHTLY_BUILD:-}" ]; then echo "$KK_NIGHTLY_BUILD" > "$SHARE/nightly-build"; fi
cp "$ROOT/license.md" "$ROOT/attribution.md" "$APP/Contents/Resources/"
ln -s Resources/share "$APP/Contents/share"
# The command line runs on Qt's offscreen platform, which macdeployqt does not bring
OFF=$APP/Contents/PlugIns/platforms/libqoffscreen.dylib
mkdir -p "$(dirname "$OFF")"
cp "$(brew --prefix qtbase)/share/qt/plugins/platforms/libqoffscreen.dylib" "$OFF"; chmod u+w "$OFF"
macdeployqt "$APP" -always-overwrite $HELPERS "-executable=$OFF"
mkdir -p "$APP/Contents/Frameworks"
# Image formats and input methods whose Qt frameworks Homebrew's macdeployqt does not bring: they cannot load.
rm -f "$APP/Contents/PlugIns/imageformats/libqpdf.dylib" "$APP/Contents/PlugIns/platforminputcontexts/libqtvirtualkeyboardplugin.dylib"
# What still points to Homebrew (the plugins' libraries, mostly). Never -od: it empties Frameworks first. When a
# library cannot be found dylibbundler asks for its folder on stdin, so answer "quit" instead of looping.
homebrew_refs() { otool -L "$1" 2>/dev/null | tail -n +2 | grep -E '^[[:space:]]+(/opt/homebrew|/usr/local)' >/dev/null; }
find "$APP/Contents" -type f \( -perm -u+x -o -name '*.dylib' \) | while read -r f; do
  homebrew_refs "$f" || continue
  echo quit | dylibbundler -cd -of -b -x "$f" -d "$APP/Contents/Frameworks" -p @executable_path/../Frameworks/ \
    -s /opt/homebrew/lib -s /opt/homebrew/opt >/dev/null || echo "dylibbundler failed on $f"
done
# check
BAD=0
while read -r f; do
  if homebrew_refs "$f"; then
    echo "NOT RELOCATED: $f"; otool -L "$f" | grep -E '/opt/homebrew|/usr/local'; BAD=1
  fi
done < <(find "$APP" -type f \( -perm -u+x -o -name '*.dylib' \) )
[ $BAD = 0 ] || { echo "bundle still points to Homebrew"; exit 1; }
# The oldest macOS the program starts on: the highest requirement of anything in the bundle (the Homebrew
# libraries are built for the macOS of the build machine).
MIN=$(find "$APP/Contents" -type f \( -perm -u+x -o -name '*.dylib' \) -exec otool -l {} \; 2>/dev/null |
  awk '$1 == "minos" {print $2}' | sort -t. -k1,1n -k2,2n | tail -1)
echo "needs macOS $MIN or newer"
[ -z "$MIN" ] || /usr/libexec/PlistBuddy -c "Set :LSMinimumSystemVersion $MIN" "$APP/Contents/Info.plist"
codesign --force --deep -s - "$APP"
codesign --verify --deep --strict "$APP"
D=$OUT/Kinoklip-$V-macos-$(uname -m).dmg
rm -f "$D"; ST=$B/dmgroot; rm -rf "$ST"; mkdir -p "$ST"; cp -R "$APP" "$ST/"; ln -s /Applications "$ST/Applications"
hdiutil create -volname "Kinoklip $V" -srcfolder "$ST" -ov -format UDZO "$D"
ls -l "$D"
