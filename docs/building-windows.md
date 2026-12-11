# Building Kinoklip for Windows (preview)

Kinoklip builds on Windows 10/11 x86_64 with [MSYS2](https://www.msys2.org/) (UCRT64 environment, GCC).
GitHub Actions does the same on every run of `.github/workflows/windows-build.yml`
(`gh workflow run windows-build.yml --ref <branch> -f tests=quick`); the portable zip is the workflow artifact
`Kinoklip-windows-x86_64`.

Tests that still assume Linux are labelled `windows-pending` (list: `KK_TESTS_WINDOWS_PENDING` in `CMakeLists.txt`);
run them with `ctest -L windows-pending`.

## Packages

In an "MSYS2 UCRT64" shell:

```sh
pacman -S --needed git zip p7zip python \
  mingw-w64-ucrt-x86_64-{toolchain,cmake,ninja,ccache,pkgconf,ntldd} \
  mingw-w64-ucrt-x86_64-{qt6-base,qt6-svg,qt6-multimedia,qt6-tools,qt6-translations,qt6-imageformats} \
  mingw-w64-ucrt-x86_64-{ffmpeg,libheif,libraw,mesa}
```

Optional: `mingw-w64-ucrt-x86_64-onnxruntime` (Background Removal) when the package exists. KDE Frameworks
and lilv (LV2) are not used on Windows.

## Build

```sh
cmake -S . -B build-win -G Ninja -DCMAKE_BUILD_TYPE=Release -DKK_USE_KF6=OFF
cmake --build build-win -j4
```

## Tests

```sh
mkdir -p tests/data/generated && scripts/make_test_media.sh
# software OpenGL 3.3 next to the test programs (no GPU needed)
cp /ucrt64/bin/opengl32.dll build-win/
QT_QPA_PLATFORM=offscreen GALLIUM_DRIVER=llvmpipe ctest --test-dir build-win -L quick -j2 --output-on-failure
```

## Package

```sh
scripts/package_windows.sh build-win dist/windows
```

makes `dist/windows/Kinoklip-windows-x86_64/` (`bin/kinoklip.exe` with its DLLs and Qt plugins from
`windeployqt6`, `share/kinoklip/...`) and the zip next to it. Start `bin\kinoklip.exe`.

## What is left out on Windows

See spec section 268 in [behavior-spec.md](behavior-spec.md): FUSE and the AppImage update channel (zsync), VA-API,
D-Bus (portals, notifications), Wayland, LV2, KDE Frameworks. File dialogs are Qt's native Windows dialogs;
OpenFX and CLAP plugins load from the standard Windows folders.
