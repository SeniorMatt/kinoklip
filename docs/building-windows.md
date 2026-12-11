# Building Kinoklip for Windows (preview)

Kinoklip builds on Windows 10/11 x86_64 with [MSYS2](https://www.msys2.org/) (UCRT64 environment, GCC).
GitHub Actions does the same on every run of `.github/workflows/windows-build.yml`
(`gh workflow run windows-build.yml --ref <branch> -f tests=quick`); the portable zip is the workflow artifact
`Kinoklip-windows-x86_64`.

Every quick test passes on Windows except `test_translations` (label `windows-pending`, `KK_TESTS_WINDOWS_PENDING` in
`CMakeLists.txt`; it needs lupdate-fresh `.ts` files, which the Linux workflow does not have either).

The workflow takes about 50 minutes cold. `-f focus="test_ofx test_session"` builds and runs only those tests (about
10 minutes, no package). `-f release=true` on a tag also uploads the zip and the installer to that tag's GitHub
release when the release exists (nothing is published by the workflow otherwise).

Files it makes: `Kinoklip-windows-x86_64.zip` (portable folder), `Kinoklip-windows-x86_64-setup.exe` (Inno Setup
installer, per user, no administrator rights, Start menu entry, `.kkproj` / `.kinoklip` association, uninstaller;
script `packaging/windows/kinoklip.iss`). After building, CI installs the setup silently
(`/VERYSILENT /CURRENTUSER`), runs `kinoklip.exe --version` and takes an Edit and a Color page screenshot from the
installed copy, then uninstalls.

## Packages

In an "MSYS2 UCRT64" shell:

```sh
pacman -S --needed git zip p7zip python \
  mingw-w64-ucrt-x86_64-{toolchain,cmake,ninja,ccache,pkgconf,ntldd} \
  mingw-w64-ucrt-x86_64-{qt6-base,qt6-svg,qt6-multimedia,qt6-tools,qt6-translations,qt6-imageformats} \
  mingw-w64-ucrt-x86_64-{ffmpeg,libheif,libraw,mesa}
```

ONNX Runtime (Background Removal): Microsoft's release DLL (MIT) from the pinned NuGet package that the Linux
workflow uses too (see the "ONNX Runtime and the emoji font" step); pass `-DKK_ORT_INCLUDE=<include dir>
-DKK_ORT_LIBRARY=<onnxruntime.dll>` to CMake and set `KK_ORT_DIR` to the folder of DLLs for the packaging script.
KDE Frameworks and lilv (LV2) are not used on Windows.

## Build

```sh
cmake -S . -B build-win -G Ninja -DCMAKE_BUILD_TYPE=Release -DKK_USE_KF6=OFF
cmake --build build-win -j4
```

## Tests

```sh
mkdir -p tests/data/generated && scripts/make_test_media.sh
# software OpenGL (no GPU needed): Mesa's llvmpipe from https://github.com/pal1000/mesa-dist-win (release-msvc, x64/),
# opengl32.dll copied as opengl32sw.dll next to the test programs, libgallium_wgl.dll as it is;
# configure with -DKK_TEST_SOFTWARE_GL=ON. (On a PC with a GPU leave that option off: the tests use the driver.)
# MSYS2's bash must come before the Windows folder's WSL bash.exe
export PATH="/ucrt64/bin:/usr/bin:$PATH"
GALLIUM_DRIVER=llvmpipe ctest --test-dir build-win -L quick -j2 --output-on-failure
# the tests that use the compositor / OpenGL (label gl) again on the real "windows" platform
(cd build-win && QT_QPA_PLATFORM=windows ./test_compositor.exe)
```

## Package

```sh
scripts/package_windows.sh build-win dist/windows
```

makes `dist/windows/Kinoklip-windows-x86_64/` (`bin/kinoklip.exe` with its DLLs and Qt plugins from
`windeployqt6`, libheif's decoder plug-ins in `bin/libheif` when libheif has plug-in DLLs (MSYS2's has none: found through `LIBHEIF_PLUGIN_PATH`, set at start),
`onnxruntime.dll`, `share/kinoklip/...` with the Noto Color Emoji font) and the zip next to it. Start
`bin\kinoklip.exe`. The installer is made from that folder with Inno Setup:

```sh
ISCC.exe /DAppVersion=1.17.0 /DSourceDir=dist\windows\Kinoklip-windows-x86_64 /DOutputDir=dist\windows packaging\windows\kinoklip.iss
```

## The program on Windows

`kinoklip.exe` is a GUI-subsystem program: no console window from the Start menu. Started from a terminal it
attaches to the parent console, so `--version`, `--help` and the command-line commands print there (when the
output goes to a pipe or a file it is used as it is). Settings are an ini file, `%APPDATA%\kinoklip\Kinoklip.ini`
(not the registry). The icon and the version information are in the exe's resources.

## What is left out on Windows

See spec section 268 in [behavior-spec.md](behavior-spec.md): FUSE and the AppImage update channel (zsync), VA-API,
D-Bus (portals, notifications), Wayland, LV2, KDE Frameworks. File dialogs are Qt's native Windows dialogs;
OpenFX and CLAP plugins load from the standard Windows folders.
