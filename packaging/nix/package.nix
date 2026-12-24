# Kinoklip built from source with nixpkgs libraries (flake.nix: packages.default).
{ lib
, stdenv
, src
, fetchurl
, cmake
, ninja
, pkg-config
, python3
, ccache
, qt6
, kdePackages
, ffmpeg
, libheif
, libraw
, lilv
, onnxruntime
, libva
, libGL
, libxkbcommon
, wayland
, noto-fonts-color-emoji
}:

let
  # The version is read from project(... VERSION x.y.z) in CMakeLists.txt, the single source.
  cmakeText = builtins.readFile (src + "/CMakeLists.txt");
  versionLine = lib.findFirst (l: builtins.match "project\\(.* VERSION [0-9.]+ .*" l != null) null
    (lib.splitString "\n" cmakeText);
  version = builtins.head (builtins.match ".* VERSION ([0-9.]+) .*" versionLine);
  # Speech engine of Subtitles from Audio: the release CMakeLists.txt pins (no network in the sandbox).
  whisper = fetchurl {
    url = "https://github.com/ggml-org/whisper.cpp/archive/refs/tags/v1.9.6.tar.gz";
    sha256 = "7ab15dc88022d2425ad94dcffd8abbf1b6d7018089b4e48d6b40780738e0b445";
  };
  # Draco-compressed 3D models: the release CMakeLists.txt pins.
  draco = fetchurl {
    url = "https://github.com/google/draco/archive/refs/tags/1.5.7.tar.gz";
    sha256 = "bf6b105b79223eab2b86795363dfe5e5356050006a96521477973aba8f036fe1";
  };
in
stdenv.mkDerivation {
  pname = "kinoklip";
  inherit version src;

  nativeBuildInputs = [
    cmake
    ninja
    pkg-config
    python3 # translations: scripts/ts_fallback.py
    qt6.wrapQtAppsHook
    qt6.qttools # lrelease
  ];

  buildInputs = [
    qt6.qtbase
    qt6.qtmultimedia
    qt6.qtsvg
    qt6.qtwayland
    qt6.qtimageformats
    kdePackages.kcolorscheme
    kdePackages.kiconthemes
    kdePackages.breeze
    kdePackages.breeze-icons
    ffmpeg
    libheif
    libraw
    lilv
    onnxruntime
    libva
    libGL
    libxkbcommon
    wayland
  ];

  # unpacked where CMakeLists.txt looks first
  postPatch = ''
    mkdir -p third_party/whisper.cpp
    tar xf ${whisper} -C third_party/whisper.cpp --strip-components=1
    mkdir -p third_party/draco
    tar xf ${draco} -C third_party/draco --strip-components=1
  '';

  cmakeFlags = [
    # libwhisper and libggml are installed by hand below: give everything its final RUNPATH at once
    (lib.cmakeBool "CMAKE_BUILD_WITH_INSTALL_RPATH" true)
    (lib.cmakeFeature "CMAKE_INSTALL_RPATH" "${placeholder "out"}/lib")
    (lib.cmakeBool "KK_USE_KF6" true)
    (lib.cmakeBool "KK_WITH_ONNXRUNTIME" true)
    (lib.cmakeBool "KK_WITH_LIBHEIF" true)
    (lib.cmakeBool "KK_WITH_LIBRAW" true)
    (lib.cmakeFeature "CMAKE_BUILD_TYPE" "Release")
    # no ccache in the sandbox
    (lib.cmakeFeature "CMAKE_CXX_COMPILER_LAUNCHER" "")
  ];

  # Only the application: every tests/test_*.cpp is an executable of its own and the tests
  # need a display, so they are not built here (the repo's CI and docs/building.md run them).
  ninjaFlags = [ "kinoklip" ];
  doCheck = false;

  installPhase = ''
    runHook preInstall
    install -Dm755 kinoklip $out/bin/kinoklip
    mkdir -p $out/lib/kinoklip-ggml
    # (wherever in the build tree they were linked; nullglob is on, so no plain patterns)
    find . -name 'libwhisper.so*' -exec cp -P -t $out/lib {} +
    find . -name 'libggml*.so*' -exec cp -P -t $out/lib {} +
    test -e $out/lib/libwhisper.so.1
    if [ -d kinoklip-ggml ]; then cp kinoklip-ggml/*.so $out/lib/kinoklip-ggml/; fi
    install -Dm644 $src/packaging/linux/org.kinoklip.Kinoklip.desktop \
      $out/share/applications/org.kinoklip.Kinoklip.desktop
    install -Dm644 $src/packaging/linux/org.kinoklip.Kinoklip.xml \
      $out/share/mime/packages/org.kinoklip.Kinoklip.xml
    sed -e "s/@VERSION@/${version}/" -e "s/@DATE@/$(date -u +%Y-%m-%d -d @$SOURCE_DATE_EPOCH)/" \
      $src/packaging/linux/org.kinoklip.Kinoklip.metainfo.xml \
      > org.kinoklip.Kinoklip.metainfo.xml
    install -Dm644 org.kinoklip.Kinoklip.metainfo.xml \
      $out/share/metainfo/org.kinoklip.Kinoklip.metainfo.xml
    for size in 16 24 32 48 64 128 256 512; do
      install -Dm644 $src/resources/icons/app/kinoklip-$size.png \
        $out/share/icons/hicolor/''${size}x''${size}/apps/org.kinoklip.Kinoklip.png
    done
    runHook postInstall
  '';

  # The translations and the colour schemes are compiled into the binary (Qt resources).
  # AI models are downloaded on first use into the user's data directory. The emoji font is
  # looked up in ../share/kinoklip/fonts, so it is linked in. VAAPI and OpenGL drivers come
  # from the host: /run/opengl-driver on NixOS (hardware.graphics.enable = true).
  postInstall = ''
    mkdir -p $out/share/kinoklip/fonts
    ln -s "$(find ${noto-fonts-color-emoji} -name NotoColorEmoji.ttf | head -n1)" \
      $out/share/kinoklip/fonts/NotoColorEmoji.ttf
  '';

  qtWrapperArgs = [
    "--set-default LIBVA_DRIVERS_PATH /run/opengl-driver/lib/dri"
    "--suffix LD_LIBRARY_PATH : /run/opengl-driver/lib"
  ];

  meta = {
    description = "Video editor with the layout and shortcuts of DaVinci Resolve";
    homepage = "https://github.com/SeniorMatt/kinoklip";
    license = lib.licenses.gpl3Plus;
    platforms = [ "x86_64-linux" "aarch64-linux" ];
    mainProgram = "kinoklip";
  };
}
