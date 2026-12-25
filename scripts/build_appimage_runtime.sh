#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# The AppImage runtime (the program in front of the .AppImage file): AppImage/type2-runtime at the
# tag package_linux.sh pins, with packaging/linux/runtime-no-fuse.patch, so a start without FUSE
# says so and still works. Run in an alpine:3.21 container, as their own build does.
#
# Usage: build_appimage_runtime.sh <out-file>
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
OUT="${1:?usage: build_appimage_runtime.sh <out-file>}"
case "$OUT" in /*) ;; *) OUT="$PWD/$OUT" ;; esac # busybox realpath has no -m
TAG=20251108
COMMIT_DIR="$(mktemp -d)"
trap 'rm -rf "$COMMIT_DIR"' EXIT

apk add --no-cache bash alpine-sdk util-linux strace file autoconf automake libtool xz \
    eudev-dev gettext-dev linux-headers meson git patch \
    zstd-dev zstd-static zlib-dev zlib-static clang musl-dev mimalloc-dev
git clone -q --depth 1 -b "$TAG" https://github.com/AppImage/type2-runtime "$COMMIT_DIR/src"
cd "$COMMIT_DIR/src"
patch -p1 < "$ROOT/packaging/linux/runtime-no-fuse.patch"
bash scripts/common/install-dependencies.sh
bash scripts/build-runtime.sh
mkdir -p "$(dirname "$OUT")"
cp out/runtime-"$(uname -m)" "$OUT"
