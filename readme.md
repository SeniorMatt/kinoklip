<p align="center"><img src="docs/images/logo/kinoklip-icon.png" width="128" height="128" alt="Kinoklip icon"></p>
<p align="center"><img src="docs/images/logo/kinoklip-text-horizontal.png" width="480" height="104" alt="Kino Klip"></p>

<p align="center">A free, open-source video editor for Linux that works like DaVinci Resolve.</p>

<p align="center">
<a href="https://github.com/SeniorMatt/kinoklip/releases/latest">Download</a> ·
<a href="docs/guide/readme.md">Guide</a> ·
<a href="https://seniormatt.github.io/kinoklip/">Website</a> ·
<a href="https://discord.gg/pCeHnvDn3x">Discord</a> ·
<a href="https://ko-fi.com/seniormatthew">Support</a>
</p>

<p align="center"><img src="docs/images/readme/pages.gif" width="100%" alt="The pages of Kinoklip one after another: Media, Cut, Edit, Compositing, Color, Audio and Deliver"></p>

Kinoklip is a video editor written in C++ with Qt 6 and FFmpeg. The pages, the layout and the
shortcuts follow DaVinci Resolve, so if you know Resolve you already know how to use it. You can
switch the Resolve look off and use KDE Breeze, Adwaita or any other Qt style instead.

<p align="center"><img src="docs/images/readme/themes.gif" width="100%" alt="The Edit page of Kinoklip in the Resolve look, Breeze Dark and Adwaita Dark"></p>

## Why Kinoklip?

Kinoklip runs on Linux and Windows. There is no macOS version planned: Mac users already have
plenty of good editors, from Resolve and Final Cut Pro to iMovie, so the work goes where it helps more.
If Resolve already runs well for you, it is the more complete editor, made by people paid to work on
it full time. Its free version is excellent, and buying Studio supports the people who made the
workflow Kinoklip copies.

On Linux, Resolve runs, but only on a few distributions, mostly on NVIDIA, and its free version
has no H.264 or H.265. Kinoklip:

- plays smoothly on modest hardware, with GPU decoding on Intel and AMD
- imports and exports H.264, H.265 and AAC
- runs on any GPU with OpenGL 3.3, integrated graphics included
- records from your microphone through PipeWire or PulseAudio
- comes with Resolve shortcuts, plus presets for Premiere Pro, Final Cut Pro, Vegas and others
- keeps a whole project, media included, in one `.kinoklip` file you can move anywhere.
  Media Offline? Not going to happen.

## Install

Download `Kinoklip-x86_64.AppImage` (or `Kinoklip-aarch64.AppImage` on ARM64) from the
[latest release](https://github.com/SeniorMatt/kinoklip/releases/latest), then open it with
[Gear Lever](https://flathub.org/apps/it.mijorus.gearlever) or make it executable and run it.

Flatpak:

```sh
flatpak remote-add --user --if-not-exists kinoklip https://seniormatt.github.io/kinoklip-flatpak/kinoklip.flatpakrepo
flatpak install --user kinoklip org.kinoklip.Kinoklip
```

Windows (preview): download `Kinoklip-windows-x86_64-setup.exe` from the
[latest release](https://github.com/SeniorMatt/kinoklip/releases/latest) and run it. It installs
for your user only, with no administrator rights. The installer is not signed yet, so Windows
SmartScreen may warn about it: choose **More info**, then **Run anyway**. Prefer no installer?
Unpack `Kinoklip-windows-x86_64.zip` anywhere and start `bin\kinoklip.exe`.

Nix: `nix run github:SeniorMatt/kinoklip`. Arch, NixOS, building from source and the
[dev build](docs/install.md#dev-builds-help-with-testing) for testing the next version:
[docs/install.md](docs/install.md).

## Screenshots

<details>
<summary>All pages</summary>

<table>
<tr>
<td width="50%" valign="top"><a href="docs/images/readme/media.png"><img src="docs/images/readme/media.png" width="100%" alt="The Media page of Kinoklip"></a><br><b>Media</b></td>
<td width="50%" valign="top"><a href="docs/images/readme/cut.png"><img src="docs/images/readme/cut.png" width="100%" alt="The Cut page of Kinoklip"></a><br><b>Cut</b></td>
</tr>
<tr>
<td width="50%" valign="top"><a href="docs/images/readme/edit.png"><img src="docs/images/readme/edit.png" width="100%" alt="The Edit page of Kinoklip"></a><br><b>Edit</b></td>
<td width="50%" valign="top"><a href="docs/images/readme/compositing.png"><img src="docs/images/readme/compositing.png" width="100%" alt="The Compositing page of Kinoklip"></a><br><b>Compositing</b></td>
</tr>
<tr>
<td width="50%" valign="top"><a href="docs/images/readme/color.png"><img src="docs/images/readme/color.png" width="100%" alt="The Color page of Kinoklip"></a><br><b>Color</b></td>
<td width="50%" valign="top"><a href="docs/images/readme/audio.png"><img src="docs/images/readme/audio.png" width="100%" alt="The Audio page of Kinoklip"></a><br><b>Audio</b></td>
</tr>
<tr>
<td width="50%" valign="top"><a href="docs/images/readme/deliver.png"><img src="docs/images/readme/deliver.png" width="100%" alt="The Deliver page of Kinoklip"></a><br><b>Deliver</b></td>
<td width="50%" valign="top"><a href="docs/images/readme/project-manager.png"><img src="docs/images/readme/project-manager.png" width="100%" alt="The Project Manager window of Kinoklip"></a><br><b>Project Manager</b></td>
</tr>
</table>

</details>

## Performance

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/images/readme/benchmark-dark.svg">
  <img src="docs/images/readme/benchmark-light.svg" width="100%" alt="Bar chart: Kinoklip vs DaVinci Resolve 21, seconds, lower is better. Start the app 1.5 vs 10.5, render a 60 s 1080p edit to ProRes HQ 17.3 vs 26, 30 s 4K ProRes edit to ProRes HQ 44.4 vs 72.7, 30 s 4K DNxHR edit to ProRes HQ 46.9 vs 106, 30 s 4K ProRes edit to DNxHR HQ 70.2 vs 103">
</picture>

Each bar is the time to render (export) an edit with cuts, dissolves and text titles to a finished file, plus the time to start the app. Measured on a GTX 1650 laptop with the same files and edits in both apps. Kinoklip also opens phone and camera H.264/HEVC files and exports MP4, which the free Resolve on Linux cannot. Raw data and method: [docs/benchmarks](docs/benchmarks/readme.md).

## Status

<!-- status:start -->
![Status: 83.91% of the roadmap items are done, 97.28% of the effects library works](docs/images/status.svg)

Green is done, grey is still to do. Details: [roadmap](docs/roadmap.md) and [effects library](docs/effects-library-status.md).
<!-- status:end -->

## Links

- [Guide](docs/guide/readme.md), [shortcuts](docs/keymap-resolve-windows.md), [menu reference](docs/menu-reference.md), [release notes](docs/releases/)
- Questions and ideas: [Discord](https://discord.gg/pCeHnvDn3x). Bugs: [issues](https://github.com/SeniorMatt/kinoklip/issues)
- Contributing: [building](docs/building.md), [contributing](docs/contributing.md), [all docs](docs/readme.md)
- [Privacy](docs/privacy.md): Kinoklip collects and sends nothing

## License

[GPL-3.0-or-later](license.md). The name and logo are not under the GPL ([logo licence](logo-license.md)).
Kinoklip is not affiliated with Blackmagic Design; see the [legal notes](docs/legal.md).
