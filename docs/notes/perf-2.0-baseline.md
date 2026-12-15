# Perf 2.0 baseline (2026-12-15, quiet PC, median of 3 runs, 10 s projects)

Bench: `scripts/bench_perf.sh intel|nv` (projects from `scripts/make_bench_projects.py`, now incl. a ProRes clip).
Seconds are whole-project renders; floor = ffmpeg alone on the same source with the same encoder family
(VAAPI on Intel, NVENC on NVIDIA; ProRes floor = software prores_ks). Gap = (case - floor) / floor.

## Render (seconds)
| case (preset) | intel | floor | gap | nv | floor | gap |
|---|---|---|---|---|---|---|
| plain 1080p60 (youtube_1080p) | 6.33 | 3.75 | +69 % | 4.07 | 2.21 | +84 % |
| plain (h265_mp4) | 9.04 | 6.10 | +48 % | 2.42 | 1.94 | +25 % |
| plain (master_prores_hq) | 6.42 | 29.6 | beats | 4.94 | 27.4 | beats |
| prores clip (master_prores_hq) | 8.21 | 27.4 | beats | 5.38 | 25.4 | beats |
| prores clip (youtube_1080p) | 8.24 | 4.53 | +82 % | 3.17 | n/a | - |
| reverse | 12.01 | 3.75 | +220 % | 4.53 | 2.21 | +105 % |
| speed 2x | 6.46 | 3.75 | +72 % | 3.01 | 2.21 | +36 % |
| speed 0.5x | 6.14 | 3.75 | +64 % | 2.61 | 2.21 | +18 % |
| titles | 6.13 | 3.75 | +63 % | 2.63 | 2.21 | +19 % |
| color nodes | 13.07 | 3.75 | +249 % | 2.92 | 2.21 | +32 % |
| fusion comp | 11.53 | 3.75 | +207 % | 2.85 | 2.21 | +29 % |
| effects | 17.72 | 3.75 | +372 % | 3.34 | 2.21 | +51 % |
| audio, 2 tracks + EQ/comp (audio_wav) | 0.63 | 0.27 | +133 % (0.4 s) | 0.48 | 0.28 | +71 % |
| 4K HEVC (youtube_4k) | 11.88 | 7.89 | +51 % | 4.66 | 4.04 | +15 % |
| 4K HEVC (h265_mp4) | 17.08 | 11.87 | +44 % | 3.92 | 3.42 | +15 % |

n/a: the ffmpeg floor for NVENC from 10-bit 4:2:2 ProRes fails without a pixel-format step (not added).

## Playback 1920x1080 viewer, full quality, 6 s (fps, 0 dropped unless noted)
All 60 fps (4K clip 30 fps) on both GPUs for plain, prores, reverse, speed 2x/0.5x, titles, color, fusion,
audio, hevc4k, except **Intel effects: 22.5 fps (~60 % dropped)**. NVIDIA effects: 60 fps.
Floors: ffmpeg decode of 10 s 1080p60 takes 1.1 s software, 1.3 s NVDEC, 2.6 s VAAPI; 4K HEVC 2.7 s sw, 1.4 s NVDEC, 5.1 s VAAPI.
Playback CPU (user+sys, 6 s run, audio device off): plain 1.2 s, audio project (2 tracks + FX) 1.2 s: track FX cost is not visible there.

## Findings
- Worst gaps: Intel effects (+372 %, and drops frames in playback), Intel color (+249 %), reverse (+220 % intel, +105 % nv), Intel fusion (+207 %), NV plain 1080p (+84 %).
- Every Intel render that is slow with an extra stage (color/fusion/effects/reverse) is far above the plain +69 %, so the GPU stages are the hotspot there; on NVIDIA they cost 0.4-1 s.
- **NVIDIA "plain h265_mp4 10-11 s": bench artifact, not a product bug.** Two causes: (1) `~/.cache/kinoklip/Kinoklip/hwenc-probe.json` is shared by every run and its key ignores the environment; a probe made without the NVIDIA libs cached "nvenc unavailable", so Auto silently used libx265 (16 s) / libx264 (13 s); (2) on the Wayland platform Qt renders on the compositor GPU (the Intel iGPU), so "nv" on Wayland was Intel GL plus NVENC with a CPU readback (~10 s, GPU util 20 %); with the offscreen platform (NVIDIA EGL device) the same render takes 2.4 s (hevc_nvenc). The bench now uses a separate cache dir per GPU and offscreen for nv, Wayland for intel. Intel also needs `scripts/bench_intel_env.sh` (host iHD driver + libigdgmm) or VAAPI is "unavailable" and exports fall back to libx264 (that gave the earlier 9-18 s Intel numbers).
- Possible product follow-up (not done): include the visible GPU/driver environment (LIBVA_DRIVERS_PATH, EGL vendor, DRI_PRIME) in the probe cache key, or re-probe when a cached encoder is "unavailable" and the user chose it.

## After round 1 (2026-12-16, median of 3, back to back, CI builds: base 09e15747 vs HEAD 70365878 = 79eaab5c sources)
Load was 0.5-10 during the runs (another user logged in, Sunshine ffmpeg): treat differences under ~0.4 s as noise. Floors as above.
| case (seconds) | intel base | intel HEAD | nv base | nv HEAD |
|---|---|---|---|---|
| plain 1080p (youtube_1080p) | 5.17 | 6.04 (5.4-5.6 in 4 back-to-back reruns: noise) | 2.65 | 2.56 |
| plain h265_mp4 | 8.19 | 8.05 | 2.41 | 2.49 |
| plain prores | 4.90 | 5.13 | 5.31 | 4.55 |
| prores clip prores / youtube | 6.02 / 6.64 | 6.36 / 6.44 | 5.80 / 3.07 | 4.99 / 2.85 |
| reverse | 9.97 | 7.69 | 4.64 | 3.64 |
| speed 2x / 0.5x | 5.24 / 5.13 | 5.14 / 5.05 | 3.22 / 2.63 | 2.89 / 2.57 |
| titles | 5.10 | 5.07 | 2.56 | 2.58 |
| color nodes | 12.15 | 8.62 | 2.75 | 2.60 |
| fusion comp | 10.09 | 8.33 | 2.67 | 2.58 |
| effects | 15.60 | 11.28 | 3.12 | 2.68 |
| audio | 0.66 | 0.56 | 0.61 | 0.69 |
| 4K youtube_4k / h265_mp4 | 9.87 / 15.73 | 9.49 / 15.47 | 4.59 / 3.86 | 4.64 / 3.83 |

Fusion: 651885e5 did NOT undo the gain on Intel (10.09 -> 8.33 s; round-1 peak was 8.6 before the revert, so the revert costs nothing measurable). No regression anywhere.
Playback 1080p (2 runs): all cases 60 fps, 0 dropped (4K 30 fps) on both GPUs for both builds, except **Intel effects: base 26.8-28.3 fps (~185 dropped) -> HEAD 60 fps, 0 dropped**.

### No-GPU / software paths (export, youtube_1080p, same encoder libx264, PSNR base vs HEAD)
| path | plain/titles/reverse | color | fusion | effects | time base -> HEAD (s) color/fusion/effects |
|---|---|---|---|---|---|
| QT_QPA_PLATFORM=offscreen (zink on Intel here) | identical | 64.8 dB | 60.7 dB | 58.2 dB | 14.2->9.9 / 14.9->10.5 / 23.0->14.3 |
| offscreen + LIBGL_ALWAYS_SOFTWARE=1 (llvmpipe) | identical | 65.9 dB | 60.6 dB | 59.5 dB | 77->59 / 100->53 / 158->86 |
No crash, all exports rc=0. Differences are rounding (fused chains, half-res blur), far above visible (>58 dB).

### First-use shader compile (colour project, cold process, Mesa shader disk cache off, Intel, 4 runs, export trace)
First frame render: base 77-89 ms, HEAD 112-176 ms (median ~117): about +35 ms once at frame 0 for the new colour variant programs; frames 1-29 normal. Steady frame: 19.6 -> 13.7 ms. Playback worst frame was not measured separately (test_projectperf has no max-frame stat; it resets stats after 700 ms).
