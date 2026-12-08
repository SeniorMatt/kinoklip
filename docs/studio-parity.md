# Studio parity: what the paid DaVinci Resolve Studio has over the free Resolve

Goal (owner request, 2026-12-05): everything that Resolve Studio adds over the free Resolve is in
Kinoklip, free. Sources: Blackmagic's public free-versus-Studio comparison, the public Resolve 21
reference manual text and public tutorials, only used to know which features exist (clean-room,
see [clean-room.md](clean-room.md)). Nothing is copied. Everything that needs a trained model is
"Optional AI": local, downloaded on demand through the AI model manager, never required.

Status words: done (works, with the spec or file), partial (something exists, the gap is named),
missing (nothing in the code or specs; checked with grep on 2026-12-05).
Effort: S under a day, M a few days, L a week or more. Priority: P1 asked for by users or the owner,
P2 high value, P3 later.

## Studio-only features

| Feature | Page | What it does | Kinoklip status | Open-source basis | Licence | Effort | Priority |
|---|---|---|---|---|---|---|---|
| Magic Mask (person) | Color | Click or stroke on a person, a matte follows them through the clip, usable as window or qualifier | missing; Background Removal (spec 78, `src/matting`) is a whole-frame matte without prompts | SAM 2 / EfficientSAM / MobileSAM with ONNX Runtime | Apache-2.0 code and weights (SAM 2, MobileSAM) | L | P1 (user request) |
| Magic Mask (object) | Color | Same for any object, with add / remove strokes, track forward / backward, edge refinement | missing | as above | Apache-2.0 | L (shares the person work) | P1 (user request) |
| Magic Mask in Fusion (AI mask node) | Compositing | The same matte as a node output usable as a mask | missing (color-audio-gaps F29) | as above | Apache-2.0 | M after Color | P1 |
| Object Removal | Color / Edit | Fills a removed object with the background | partial: Revival Object Removal, a temporal median for steady shots (spec 186); moving camera and mask input open (roadmap) | LaMa (inpainting), OpenCV inpaint, FFmpeg | Apache-2.0 (LaMa) | L | P2 |
| Super Scale | Edit / Color | AI upscale 2x, 3x, 4x with sharpness and noise reduction | missing (only plain scaling filters) | Real-ESRGAN / ESRGAN ncnn or ONNX | BSD-3-Clause | L | P2 |
| Speed Warp | Edit | AI frame interpolation for slow motion | partial: Optical Flow retime (GPU block matching, spec 29.12); no model | RIFE (ONNX / ncnn) | MIT | L | P2 |
| Smart Reframe | Edit | Re-crops a clip to another aspect ratio, following the subject | missing | saliency or person detection (MobileSAM, YOLO-class, OpenCV) | Apache-2.0 / BSD | M | P3 |
| Face Refinement | Color | Skin smoothing, eye and lip tone on detected faces | missing (planned, effects-library-status); Beauty effect exists (non-AI) | MediaPipe Face Mesh / BlazeFace | Apache-2.0 | M | P3 |
| Relight | Color | Adds a virtual light using surface normals | missing | Depth Anything V2 Small depth to normals | Apache-2.0 (Small) | M | P3 |
| Depth Map | Color / Compositing | Grey depth image for grading by distance | missing (color-audio-gaps F41) | Depth Anything V2 Small, MiDaS | Apache-2.0 / MIT | M | P2 |
| Sky Replacement | Color | Replaces a sky with a picture | missing | segmentation (SAM-class or sky-seg ONNX) plus a replacement picture | Apache-2.0 | M | P3 |
| Surface Tracker | Color / Compositing | Tracks a deforming surface | done (roadmap, effect Surface Tracker; planar tracker 1.2) | OpenCV-style | | | |
| UltraNR (temporal + spatial noise reduction) | Color | Motion Effects palette, Better / Faster | partial: spatial Noise Reduction effect on the Edit page; no Color page palette, no temporal (roadmap, color-audio-gaps C24) | FFmpeg `hqdn3d`, `nlmeans`, `atadenoise`, `bm3d`; own GL shader | GPL-2.0+ filters used through our own code; GL shader is ours | M | P1 |
| Motion Blur (Motion Estimation) | Color | Synthesises blur from motion vectors | partial: Motion Blur effect, Merge and Transform blur (spec 94); no vector motion blur | OpenCV flow, our GL flow | | M | P3 |
| Film Grain | Color / Edit | Grain with presets | done (Film Grain, Texture group, spec 40) | | | | |
| Film Look Creator | Color / Edit | Film emulation: halation, grain, colour | partial: Film Look, Halation, Film Grain exist as separate effects | | | S | P3 |
| Lens Blur | Edit | Bokeh disc blur | done (spec 40.24) | | | | |
| Deflicker | Edit | Removes flicker | done (roadmap, Deflicker effect) | | | | |
| Dead Pixel Fixer | Edit | Repairs hot or dead pixels | done (Dead Pixel Fixer, spec 40) | | | | |
| Dust Buster | Edit | Removes dust and scratches | done | | | | |
| Patch Replacer | Edit | Replaces a patch from another area | done | | | | |
| Automatic Dirt Removal | Edit | Temporal dirt removal | done | | | | |
| ResolveFX-style effects on Color nodes | Color | Effects library entries applied to a node so windows and qualifiers limit them | done (Effects palette, spec 233; asked on Discord) | our own EffectRegistry | | M | P1 (user request) |
| OpenFX on Color nodes | Color | Third-party OpenFX in the Color page | done: OpenFX host (spec 161) and the Effects palette puts them on Color nodes (spec 233) | OpenFX API (BSD-3) | BSD-3-Clause | M (with the row above) | P1 |
| HDR grading and palettes | Color | HDR palette, HDR scopes, PQ / HLG | partial: HDR palette done (spec 147), HDR export tags done; HDR scope scales and a half-float render path open (roadmap) | | | M | P2 |
| 10-bit, 4:2:2, H.265 decode | Media | Decode of professional formats | done (FFmpeg decode, VAAPI 10-bit work in roadmap) | FFmpeg | LGPL / GPL | | |
| 10-bit, 4:2:2, H.265 encode | Deliver | Export HEVC 10-bit and 4:2:2, ProRes, AV1 | done (libx265, nvenc, vaapi, prores_ks; spec Deliver rows, roadmap HDR export) | FFmpeg, x265 | GPL-2.0+ | | |
| Multi-GPU | Playback | Uses more than one GPU | missing; single OpenGL context | | | L | P3 |
| 8K, 120 fps timelines | Project | Timelines above UHD and 60 fps | partial: resolution presets and frame rates in settings (v1.1.0); speed on 8K untested | | | S to test | P3 |
| Stereoscopic 3D | Media / Edit | Two-eye clips, 3D viewer, convergence | missing (roadmap, stereo 3D line) | | | L | P3 |
| Collaboration (multi-user project) | Project | Several people edit one project | missing; plan: file-based project merge through OpenTimelineIO, not a server | | | L | P3 |
| Remote rendering | Deliver | Render on another computer | missing | FFmpeg plus our CLI over SSH | | M | P3 |
| Voice Isolation | Audio | Separates dialogue from noise | done (spec 141, RNNoise, Optional AI) | RNNoise | BSD-3-Clause | | |
| Dialogue Leveler | Audio | Evens the dialogue level | done (spec 136) | | | | |
| Audio Transcription | Edit / Cut | Speech to text of clips | missing | whisper.cpp | MIT (code and weights) | M | P1 (user request) |
| Text-based editing | Edit | Cut the timeline by editing the transcript | missing | on top of transcription | | M | P2 |
| Auto subtitles from audio | Edit | Creates a subtitle track from speech, language choice | missing (roadmap "automatic subtitles"; subtitle tracks exist, spec 28) | whisper.cpp | MIT | M | P1 (user request; a user used the external autosubs tool) |
| Animated subtitles | Edit | Word by word highlighted captions | missing | needs word timestamps from whisper.cpp | MIT | S after subtitles | P2 |
| Music Remixer | Audio | Fits a music track to a duration by rearranging it | missing | beat tracking (aubio, GPL-3), loop search with own code | GPL-3.0 | M | P3 |
| Scene Cut Detection | Cut / Edit | Splits a flattened clip into shots | missing | FFmpeg `scdet` / `select=gt(scene,..)`, PySceneDetect idea | LGPL / BSD-3 | S | P1 (cheap, common request) |
| IntelliScript | Edit | Builds a timeline from a script text and clips | missing | on top of transcription, matching by text | | L | P3 |
| IntelliTrack | Color / Audio | Tracker that drives audio pan | partial: point and planar trackers exist; no audio pan link | | | S | P3 |
| UltraSharpen | Color | Detail enhancement | partial: Sharpen (Blur palette, spec 106), Unsharp Mask | | | S | P3 |
| CineFocus | Edit | Rack focus using a depth map | missing; needs Depth Map | Depth Anything V2 | Apache-2.0 | M | P3 |
| Motion Deblur | Edit | Removes motion blur | missing | NAFNet / deconvolution | MIT | M | P3 |
| Face recognition for the Media Pool | Media | Groups clips by person | missing | MediaPipe, dlib / face_recognition | Apache-2.0 / Boost | M | P3 |
| Multi-language UI | Interface | | done (translations ru, de, uk, es, 1.8) | | | | |
| Pop-out panels for several monitors | Interface | Panels as separate windows | missing (user request on Discord) | Qt | | M | P1 (user request) |
| MultiMerge node | Compositing | One node stacking many layers | missing (roadmap, user request) | | | M | P1 (user request) |

## Free-version features we still lack (found while checking)

| Feature | Status | Where |
|---|---|---|
| Versions of a grade (Local / Remote), Groups with Pre / Post-Clip | missing | roadmap, color-audio-gaps C34 |
| Color Match palette (Shot Match, colour chart) | missing | roadmap |
| Color Management (YRGB Color Managed, Input Color Space) | missing | roadmap |
| 5.1, 7.1 and adaptive track formats, surround panner | missing | color-audio-gaps A26, A32 |
| Elastic Wave audio editing | partial | color-audio-gaps A42 |
| Text+ title | planned | effects-library-status |
| Tutorials for newcomers | few; the in-app guide has the how-to pages in docs/guide | roadmap (new line) |

## Counts (the table above, 49 rows, counted by script on 2026-12-05)

done 13, partial 10, missing 26. Rows marked done that are not Studio-only (multi-language UI) are
kept so the list reads as one picture.

## Plan

1. Magic Mask (Color palette and Compositing node), on the ONNX Runtime base of Background Removal.
2. Auto subtitles and transcription with whisper.cpp.
3. Temporal and Spatial Noise Reduction palette (FFmpeg-style filters, own GL).
4. Effects on Color nodes.
5. Speed Warp (RIFE), Super Scale (Real-ESRGAN), Scene Cut Detection, then Depth Map and the rest.

Progress log: [notes/studio-parity-log.md](notes/studio-parity-log.md).
