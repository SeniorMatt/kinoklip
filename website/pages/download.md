# Download

The current version is {{version}}. The [release notes](releases.md) say what changed.

| System | File |
|---|---|
| Linux, most computers | [Kinoklip-x86_64.AppImage]({{dl}}/Kinoklip-x86_64.AppImage) |
| Linux, ARM64 (Raspberry Pi 5, Arm laptops) | [Kinoklip-aarch64.AppImage]({{dl}}/Kinoklip-aarch64.AppImage) |
| Linux, Flatpak | [See below](#flatpak) |
| Windows, installer (preview) | [Kinoklip-windows-x86_64-setup.exe]({{dl}}/Kinoklip-windows-x86_64-setup.exe) |
| Windows, no installer (preview) | [Kinoklip-windows-x86_64.zip]({{dl}}/Kinoklip-windows-x86_64.zip) |
| Mac with Apple silicon (preview) | [Kinoklip-macos-arm64.dmg]({{dl}}/Kinoklip-macos-arm64.dmg) |

Kinoklip is free, with no account and no ads. If it is useful to you, you can [support it on Ko-fi](https://ko-fi.com/seniormatthew).

## AppImage

An AppImage is one file that holds the whole program.

1. Download the file from the table above.
2. Open it with [Gear Lever](https://flathub.org/apps/it.mijorus.gearlever), which adds Kinoklip to your application menu and can update it. Without Gear Lever, make the file executable yourself:

   ```
   chmod +x Kinoklip-x86_64.AppImage
   ```

3. Start Kinoklip. The Project Manager opens first; [Getting started](guide/getting-started.md) continues from there.

If nothing happens, your system may be missing FUSE. Install the `fuse3` package, or start the file like this:

```
./Kinoklip-x86_64.AppImage --appimage-extract-and-run
```

## Flatpak

Kinoklip has its own Flatpak repository. It is not on Flathub, but it needs the KDE runtime from there, so [set up Flathub](https://flathub.org/setup) first if you have not.

```
flatpak remote-add --user --if-not-exists kinoklip https://seniormatt.github.io/kinoklip-flatpak/kinoklip.flatpakrepo
flatpak install --user kinoklip org.kinoklip.Kinoklip
```

`flatpak update` installs later versions. If you prefer a software centre, open the [one-click install file](https://seniormatt.github.io/kinoklip-flatpak/org.kinoklip.Kinoklip.flatpakref).

## Windows

The Windows version is a preview and gets less testing than the Linux one. The installer is not signed, so SmartScreen may warn you: choose **More info**, then **Run anyway**. It installs for your user only and needs no administrator rights.

## macOS (preview)

The macOS version is an early preview for Macs with Apple silicon and macOS 15 or newer. It has had very little use on real
Macs, so keep backups of your projects. Newer builds are often in the
[nightly builds](https://github.com/SeniorMatt/kinoklip/releases/tag/nightly) as `KinoklipNightly-macos-arm64.dmg`.

The app is not notarized by Apple, so macOS blocks it the first time. Drag Kinoklip to Applications, start it once, then
open System Settings > Privacy & Security and choose **Open Anyway** next to the message about Kinoklip. It does not update
itself.

## What your computer needs

- Linux on x86_64 or ARM64, with Wayland or X11; Windows on x86_64; or, as a preview, macOS on Apple silicon.
- A graphics card with OpenGL 3.3. Almost every computer from the last ten years has one.
- Optional: VA-API on Intel and AMD, which lets the graphics card decode video.

## Nightly builds

Nightly builds are made every day from the newest code and published after the tests pass, but they have had no hands-on testing. They install next to the normal version, under the name Kinoklip Nightly, and share its settings. Keep backups of your projects.

- [KinoklipNightly-x86_64.AppImage](https://github.com/SeniorMatt/kinoklip/releases/download/nightly/KinoklipNightly-x86_64.AppImage)
- Flatpak, for x86_64 and ARM64:

  ```
  flatpak remote-add --user --if-not-exists kinoklip-nightly https://seniormatt.github.io/kinoklip-flatpak/kinoklip-nightly.flatpakrepo
  flatpak install --user kinoklip-nightly org.kinoklip.Kinoklip//nightly
  ```

## Updates and checksums

Kinoklip never checks for updates and never contacts a server by itself. Gear Lever or Flatpak updates it.

To check a download, put `SHA256SUMS.txt` from the [release page](https://github.com/SeniorMatt/kinoklip/releases/latest) next to it and run:

```
sha256sum -c --ignore-missing SHA256SUMS.txt
```

Nix and other ways to install are in the [install notes](https://github.com/SeniorMatt/kinoklip/blob/main/docs/install.md). To compile it yourself, see [building](https://github.com/SeniorMatt/kinoklip/blob/main/docs/building.md).
