#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# A .deb and an .rpm of a built AppImage: its whole bundle (own Qt and libraries) in
# /opt/kinoklip, a /usr/bin/kinoklip that starts it, and the menu entry, icons and file type.
#
# Usage: package_distro.sh <AppImage> <output folder>      (needs dpkg-deb and rpmbuild)
set -euo pipefail
IMG="$(realpath "${1:?usage: package_distro.sh <AppImage> <output folder>}")"
OUT="$(realpath -m "${2:?usage: package_distro.sh <AppImage> <output folder>}")"
APP_ID=org.kinoklip.Kinoklip
WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT

chmod +x "$IMG"
(cd "$WORK" && "$IMG" --appimage-extract >/dev/null)
APPDIR="$WORK/squashfs-root"
VERSION="$("$APPDIR/AppRun" --version 2>/dev/null | grep -aoE '[0-9]+\.[0-9]+\.[0-9]+' | head -1)"
[ -n "$VERSION" ] || { echo "no version from the AppImage" >&2; exit 1; }

ROOT="$WORK/root"
mkdir -p "$ROOT/opt" "$ROOT/usr/bin" "$ROOT/usr/share" "$OUT"
for dir in applications icons mime/packages metainfo; do
    [ -d "$APPDIR/usr/share/$dir" ] || continue
    mkdir -p "$ROOT/usr/share/$dir"
    cp -a "$APPDIR/usr/share/$dir/." "$ROOT/usr/share/$dir/"
done
sed -i 's|^Exec=[^ ]*|Exec=kinoklip|; /^TryExec=/d; /^X-AppImage/d' \
    "$ROOT/usr/share/applications/$APP_ID.desktop"
cp -a "$APPDIR" "$ROOT/opt/kinoklip"
# The package has its own menu entry: AppRun must not write one into the home folder.
printf '#!/bin/sh\nexport KINOKLIP_NO_DESKTOP_ENTRY=1\nexec /opt/kinoklip/AppRun "$@"\n' >"$ROOT/usr/bin/kinoklip"
chmod 755 "$ROOT/usr/bin/kinoklip"
chmod -R u+rwX,go+rX,go-w "$ROOT"

SUMMARY="Video editor"
DESCRIPTION="Kinoklip is a video editor with editing, color, compositing and audio pages."

mkdir -p "$WORK/deb"
cp -a "$ROOT/." "$WORK/deb/"
mkdir -p "$WORK/deb/DEBIAN"
cat >"$WORK/deb/DEBIAN/control" <<CONTROL
Package: kinoklip
Version: $VERSION
Architecture: amd64
Maintainer: SeniorMatt <noreply@github.com>
Depends: libc6, libfontconfig1, libfreetype6
Section: video
Priority: optional
Homepage: https://github.com/SeniorMatt/kinoklip
Description: $SUMMARY
 $DESCRIPTION
CONTROL
dpkg-deb --root-owner-group -Zzstd --build "$WORK/deb" "$OUT/kinoklip_${VERSION}_amd64.deb"

# The bundle brings its libraries: no generated dependencies, nothing stripped or rewritten.
cat >"$WORK/kinoklip.spec" <<SPEC
Name: kinoklip
Version: $VERSION
Release: 1
Summary: $SUMMARY
License: GPL-3.0-or-later
URL: https://github.com/SeniorMatt/kinoklip
AutoReqProv: no
Requires: fontconfig, freetype

%description
$DESCRIPTION

%install
cp -a "$ROOT/." "%{buildroot}/"

%files
/opt/kinoklip
/usr/bin/kinoklip
/usr/share/*/*
SPEC
rpmbuild -bb --target x86_64 --define "_topdir $WORK/rpm" --define "__os_install_post %{nil}" \
    --define "debug_package %{nil}" --define "_build_id_links none" \
    --define "_binary_payload w9.zstdio" "$WORK/kinoklip.spec" >/dev/null
cp "$WORK"/rpm/RPMS/x86_64/*.rpm "$OUT/"
ls -l "$OUT"
