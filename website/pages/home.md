# Kinoklip

<aside class="info" aria-label="Kinoklip at a glance">
<img src="{{root}}static/kinoklip-icon.png" alt="Kinoklip icon" width="112" height="112">
<table>
<tr><th>Version</th><td>{{version}} (<a href="{{root}}releases/">changes</a>)</td></tr>
<tr><th>State</th><td>Beta</td></tr>
<tr><th>Linux</th><td><a href="{{root}}download/#appimage">AppImage</a>, <a href="{{root}}download/#flatpak">Flatpak</a>; x86_64 and ARM64</td></tr>
<tr><th>Windows</th><td><a href="{{root}}download/#windows">Preview</a>, x86_64</td></tr>
<tr><th>Written in</th><td>C++, Qt 6, FFmpeg, OpenGL</td></tr>
<tr><th>License</th><td>GPL-3.0-or-later</td></tr>
<tr><th>Source</th><td><a href="https://github.com/SeniorMatt/kinoklip">GitHub</a></td></tr>
<tr><th>Chat</th><td><a href="https://discord.gg/pCeHnvDn3x">Discord</a></td></tr>
</table>
</aside>

Kinoklip is a free video editor for Linux. Its pages, menus and shortcuts follow DaVinci Resolve, so most Resolve tutorials also work here. H.264, H.265 and AAC are included, and any graphics card with OpenGL 3.3 will do, integrated ones too.

It is a beta. People finish real videos with it, but it still has bugs: save often and keep your original files.

New here? [Install it](../download/) and read [Getting started](../guide/getting-started/).

<figure>
<a href="{{root}}static/shots/edit.png"><img src="{{root}}static/shots/edit.png" alt="The Edit page: media pool, two viewers, inspector and a timeline" width="1600" height="900"></a>
<figcaption>The Edit page.</figcaption>
</figure>

## The pages

The buttons at the bottom of the window switch between seven pages. You can finish a simple video without leaving the Edit page.

| Page | What you do there | Read |
|---|---|---|
| Media | Find files and sort them into bins | [Import your clips](../guide/import-your-clips/) |
| Cut | Make a fast first version | [Getting started](../guide/getting-started/) |
| Edit | Cut, trim, add titles, transitions and keyframes | [Cut and arrange clips](../guide/cut-and-arrange-clips/) |
| Compositing | Combine pictures, 3D scenes, text and effects with nodes | [The Compositing page](../guide/compositing-page/) |
| Color | Correct and grade with wheels, curves, windows and LUTs | [Colour correct a clip](../guide/colour-correct-a-clip/) |
| Audio | Mix, record a voice-over, clean up sound | [Record a voice-over](../guide/record-a-voice-over/) |
| Deliver | Export the finished video | [Export for YouTube](../guide/export-for-youtube/) |

## Kinoklip and DaVinci Resolve

Resolve is the more complete editor, and if it runs well on your computer it is probably the better choice. Kinoklip is for the Linux computers where it does not.

| | Kinoklip | Resolve, free version on Linux |
|---|---|---|
| H.264, H.265 and AAC | Import and export | Not included |
| Graphics | Any card with OpenGL 3.3 | Mainly NVIDIA; integrated graphics not officially supported |
| Microphone | PipeWire and PulseAudio | ALSA only |
| Start-up time on our test laptop | 1.5 s | 10.5 s |
| Maturity | Beta | Used in film and television for years |

The [benchmarks](https://github.com/SeniorMatt/kinoklip/blob/main/docs/benchmarks/readme.md) page has the render times, the test files and the method.

## What is missing

- Surround sound. All audio is stereo.
- Automatic subtitles. You can type them or [import an .srt file](../guide/add-subtitles/).
- A text animator like the one in After Effects. [Write On](../guide/type-text-on-with-write-on/) and the Follower values of the Text node cover part of it.
- Working on one project with several people at once.
- A macOS version. None is planned.

The [roadmap](https://github.com/SeniorMatt/kinoklip/blob/main/docs/roadmap.md) has the rest, and the [open issues](https://github.com/SeniorMatt/kinoklip/issues) list the known bugs.

## Getting help

Search the [guide](../guide/) first. Press <kbd>F1</kbd> in Kinoklip to open the article about the panel you are using. For anything else, ask on [Discord](https://discord.gg/pCeHnvDn3x) or [report a bug](../report-a-bug/).
