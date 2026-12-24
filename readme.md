# Kinoklip

<img src="docs/images/logo/kinoklip-icon.png" width="96" height="96" align="right" alt="Kinoklip icon">

Kinoklip is a free video editor for Linux, written in C++ with Qt 6 and FFmpeg. Its pages, menus and
shortcuts follow DaVinci Resolve, so most Resolve tutorials also work here. There is a preview for Windows.

It is a beta: save often and keep your original files.

[Website and guide](https://seniormatt.github.io/kinoklip/) |
[Download](https://github.com/SeniorMatt/kinoklip/releases/latest) |
[Discord](https://discord.gg/pCeHnvDn3x) |
[Support on Ko-fi](https://ko-fi.com/seniormatthew)

![The Edit page: media pool, two viewers, inspector and timeline](docs/images/readme/edit.png)

## Features

- Edit page with ripple, roll, slip and slide trimming, multicam, speed changes and keyframes
- Node-based compositing with 3D scenes, cameras, lights and extruded text
- Color page with wheels, curves, windows, tracking, scopes and LUTs
- Audio mixer with track effects, automation, voice-over recording and noise reduction
- H.264, H.265, AAC, ProRes and DNxHR, for import and export
- GPU decoding on Intel and AMD, and any graphics card with OpenGL 3.3
- Shortcut presets for Premiere Pro, Final Cut Pro, Vegas and others, and Vim keys

Surround sound and automatic subtitles are still missing. The [roadmap](docs/roadmap.md) has the rest.

## Themes

Kinoklip is a normal Qt application. It starts with a look close to Resolve's; turn that off in the
Settings menu and it uses your desktop's style and colours.

![The same project in the Resolve look, Breeze Dark and Adwaita Dark](docs/images/readme/themes.png)

## Install

| System | How |
|---|---|
| Linux, AppImage | Download the x86_64 or aarch64 file from the [latest release](https://github.com/SeniorMatt/kinoklip/releases/latest) and open it with [Gear Lever](https://flathub.org/apps/it.mijorus.gearlever), or make it executable |
| Linux, Flatpak | See the commands below |
| Nix | `nix run github:SeniorMatt/kinoklip` |
| Windows (preview) | Run `Kinoklip-windows-x86_64-setup.exe` from the [latest release](https://github.com/SeniorMatt/kinoklip/releases/latest). It is not signed, so SmartScreen may warn you |

```sh
flatpak remote-add --user --if-not-exists kinoklip https://seniormatt.github.io/kinoklip-flatpak/kinoklip.flatpakrepo
flatpak install --user kinoklip org.kinoklip.Kinoklip
```

[docs/install.md](docs/install.md) covers Arch, NixOS and the nightly builds. To compile it yourself, see
[docs/building.md](docs/building.md).

## Speed

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/images/readme/benchmark-dark.svg">
  <img src="docs/images/readme/benchmark-light.svg" width="100%" alt="Bar chart: Kinoklip vs DaVinci Resolve 21, seconds, lower is better. Start the app 1.5 vs 10.5, render a 60 s 1080p edit to ProRes HQ 17.3 vs 26, 30 s 4K ProRes edit to ProRes HQ 44.4 vs 72.7, 30 s 4K DNxHR edit to ProRes HQ 46.9 vs 106, 30 s 4K ProRes edit to DNxHR HQ 70.2 vs 103">
</picture>

Seconds to start the app and to export the same edits in both programs, on a laptop with a GTX 1650.
The [benchmarks](docs/benchmarks/readme.md) page has the files, the raw data and the method.

## Status

<!-- status:start -->
![Status: 88.49% of the roadmap items are done, 97.28% of the effects library works](docs/images/status.svg)

Green is done, grey is still to do. Details: [roadmap](docs/roadmap.md) and [effects library](docs/effects-library-status.md).
<!-- status:end -->

## Help and contributing

- Questions: [guide](https://seniormatt.github.io/kinoklip/guide/) or [Discord](https://discord.gg/pCeHnvDn3x)
- Bugs and requests: [issues](https://github.com/SeniorMatt/kinoklip/issues)
- Code: [contributing](docs/contributing.md), [how Kinoklip is made](docs/how-its-made.md), [all docs](docs/readme.md)
- Donations: [Ko-fi](https://ko-fi.com/seniormatthew)

## License

[GPL-3.0-or-later](license.md); the name and logo have [their own licence](logo-license.md). Kinoklip collects
no data ([privacy](docs/privacy.md)) and is not affiliated with Blackmagic Design ([legal notes](docs/legal.md)).
