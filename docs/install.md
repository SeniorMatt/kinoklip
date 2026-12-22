# Installing Kinoklip

## AppImage (every distribution)

Download `Kinoklip-x86_64.AppImage` from the [latest release](https://github.com/SeniorMatt/kinoklip/releases/latest)
(on ARM64 computers: `Kinoklip-aarch64.AppImage`).

- **With [Gear Lever](https://flathub.org/apps/it.mijorus.gearlever):** open the file with it. Gear Lever adds
  Kinoklip to the app menu and updates it.
- **By hand:** right-click > Properties > "Is executable", then double-click it.

If double-clicking shows nothing, the computer probably has no FUSE (the AppImage mounts itself with it). Start
the file in a terminal to see why: the AppImage runtime then prints `Cannot mount AppImage, please check your
FUSE setup.` (and `No suitable fusermount binary found on the $PATH` when `fusermount` is missing). The runtime
cannot open a window, so from a file manager there is no message. Install `fuse3` (or `libfuse2` on older
distributions), or run the file with `--appimage-extract-and-run`, or start it with the environment variable
`APPIMAGE_EXTRACT_AND_RUN=1`; both unpack it to a temporary folder instead of mounting it.

## Flatpak

A signed Flatpak repository with a stable and a nightly branch, for x86_64 and ARM64
(<https://seniormatt.github.io/kinoklip-flatpak/>). Kinoklip is not on Flathub. Kinoklip needs the KDE
runtime, which comes from Flathub, so [set up Flathub](https://flathub.org/setup) first if you have not.

```sh
flatpak remote-add --user --if-not-exists kinoklip https://seniormatt.github.io/kinoklip-flatpak/kinoklip.flatpakrepo
flatpak install --user kinoklip org.kinoklip.Kinoklip
flatpak run org.kinoklip.Kinoklip
```

`flatpak update` brings later versions. In Discover or GNOME Software, open
[kinoklip.flatpakrepo](https://seniormatt.github.io/kinoklip-flatpak/kinoklip.flatpakrepo) and choose "Add Source".
The one-click file [org.kinoklip.Kinoklip.flatpakref](https://seniormatt.github.io/kinoklip-flatpak/org.kinoklip.Kinoklip.flatpakref)
adds the repository and installs Kinoklip in one go. How the repository is built: [Flatpak](../packaging/linux/readme.md#flatpak).

## Nightly builds (help with testing)

<p align="center"><img src="../resources/icons/app/kinoklip-nightly-128.png" width="96" alt="Kinoklip Nightly"></p>

<p align="center"><a href="https://github.com/SeniorMatt/kinoklip/releases/download/nightly/KinoklipNightly-x86_64.AppImage"><b>Download Kinoklip Nightly</b></a></p>

The next version, built every day from the newest code on `main` (only when something changed) and published
only after the full test group passed. It has the features that are not
released yet and may still have bugs, so keep backups of your projects. It installs next to the normal
Kinoklip as "Kinoklip Nightly" with this red icon, and the two share their settings. Open it with Gear
Lever to get each new nightly build in one click; its version ends
with the code of the build. The [nightly release page](https://github.com/SeniorMatt/kinoklip/releases/tag/nightly) lists
what is new. The same release has the Linux ARM64 AppImage and, for Windows, `KinoklipNightly-windows-x86_64.zip` and `-setup.exe`. Help > Check for Updates (off until you open it) finds new nightlies; on Windows it installs them.

**Nightly Flatpak:** the same newest code as a Flatpak branch, for x86_64 and ARM64. It is a separate
repository, so it sits next to the stable one:

```sh
flatpak remote-add --user --if-not-exists kinoklip-nightly https://seniormatt.github.io/kinoklip-flatpak/kinoklip-nightly.flatpakrepo
flatpak install --user kinoklip-nightly org.kinoklip.Kinoklip//nightly
```

(Repository file: [kinoklip-nightly.flatpakrepo](https://seniormatt.github.io/kinoklip-flatpak/kinoklip-nightly.flatpakrepo),
one-click file: [org.kinoklip.Kinoklip-nightly.flatpakref](https://seniormatt.github.io/kinoklip-flatpak/org.kinoklip.Kinoklip-nightly.flatpakref).)

Found a bug or something that works differently from Resolve? Please
[open an issue](https://github.com/SeniorMatt/kinoklip/issues/new/choose) and say which build you used.

## macOS (preview)

There is an early macOS preview. It is built and tested automatically, but it has had very little use on real Macs, so expect
problems and keep backups of your projects. It needs macOS 15 or newer. Until a release carries the file, take the
`KinoklipNightly-macos-arm64.dmg` from the [nightly release](https://github.com/SeniorMatt/kinoklip/releases/tag/nightly)
(Apple silicon).

The app is **not notarized** by Apple, so macOS blocks it the first time:

1. Open the dmg and drag Kinoklip to Applications.
2. Start it once. macOS says it cannot check the app; close that message.
3. Open System Settings > Privacy & Security, scroll to the message about Kinoklip and choose **Open Anyway**.

It does not update itself: download the newer dmg and replace the app.

## Nix / NixOS

The repository is a Nix flake (x86_64 and aarch64 Linux), built from source with nixpkgs libraries:

```sh
nix run github:SeniorMatt/kinoklip                  # try it
nix profile install github:SeniorMatt/kinoklip      # install it
nix run github:SeniorMatt/kinoklip#appimage         # the release AppImage instead
```

On NixOS, add it as a flake input and install it system-wide (`hardware.graphics.enable = true;`
gives it OpenGL and VAAPI):

```nix
{
  inputs.kinoklip.url = "github:SeniorMatt/kinoklip";
  # in the module list: ({ pkgs, ... }: {
  #   environment.systemPackages = [ inputs.kinoklip.packages.${pkgs.system}.default ];
  # })
}
```

## Arch Linux

An AUR package is on the way. Until then, use the AppImage, or build the package from
[packaging/aur/kinoklip-bin](../packaging/aur/kinoklip-bin) with `makepkg -si`.

## Raspberry Pi 5 and other ARM boards

Kinoklip uses OpenGL 3.3 core when the driver offers it and otherwise falls back to OpenGL ES 3.0 (Mesa V3D on the
Pi 5), so the GPU compositor and viewer work there too. Use a 64-bit OS with Mesa 23 or newer. `KK_GL_API=gles`
forces the ES path and `KK_GL_API=desktop` the desktop one. This path is tested on software EGL only; reports from
real boards are welcome (issue 11).

## Building from source

See [building.md](building.md).
