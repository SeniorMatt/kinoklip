# Perf push for 2.0.0 (owner 2026-12-14): budget at most 10 % of a weekly limit, less is better

- No subagent fan-out, no critique agents. Manager works alone; `oc` (free) for mechanical edits, `ask` for log/profile triage.
- Effort medium (high only for one hard profiling step). Short turns, trimmed output.
- Tools already here: `kinoklip --render proj out --preset id`, `--render-frame`, `build/test_playbackperf`
  (KK_PERF_MEDIA from scripts/make_perf_media.sh), tests/tools/kk_makeproject.cpp for test projects.
1. Baseline (one script, 3 runs each, quiet PC): render H.264/HEVC/ProRes, playback fps+drops, reverse, 2x/0.5x speed,
   text, one color node chain, one Fusion comp, audio FX. Floor = ffmpeg alone (decode/NVENC) on the same files.
2. perf-profile the 3 biggest gaps vs floor; fix the top 3-5 hotspots total.
3. One self-critique round: re-measure, check output frames identical, quick test suite + leak check. Fix, repeat once if needed.
4. Release 2.0.0 with a per-area table: measured vs floor; "limit proven" only where within ~10 % of the floor.
Areas not reached inside the budget are listed as "not measured", never claimed.

## Intel iGPU too (owner, 2026-12-14)
Every measurement and fix also runs on the Intel UHD iGPU (native Mesa iris via DRI_PRIME=pci-0000_00_02_0),
because the owner's ThinkPad T14 Gen 2 has an Intel iGPU. A fix that helps NVIDIA but slows Intel is not taken.
Script: scripts/bench_perf.sh nv|intel [runs].

## Paused 2026-12-15 (owner: "stop the performance thing for now")
Where it stands, so a later session can pick it up:
- Bench: scripts/bench_perf.sh nv|intel; projects from scripts/make_bench_projects.py (build-perf/bench, 10 s each),
  plus fx_blur/fx_sharpen/fx_glow (one effect each). Build the kinoklip-hwenc-probe target too, or Auto falls back
  to libx264 (that was a bench artifact, not a product bug). Per-frame stage averages: KINOKLIP_EXPORT_TRACE=1.
- Run renders with QT_QPA_PLATFORM=wayland: offscreen has no EGL zero-copy and gives misleading numbers.
- NVIDIA: all projects play at full fps; plain 1080p render 5.0 s (h264_nvenc), H.265 4.7 s (hevc_nvenc);
  ffmpeg floor 2.6 s. ProRes already beats the prores_ks floor.
- 2026-12-15: GlOutput keeps 2 PBO readbacks in flight: Intel plain 1080p 8.8 -> 6.6 s, NVIDIA 5.1 -> 4.7 s. NVIDIA H.265 bench now ~10-11 s with or without it (was 4.7 s): check encoder choice.
- Intel (Wayland): plain 1080p render 8.8 s (h264_vaapi), floor 4.9 s. Bottleneck: GL "out" stage 10 ms/frame
  (readback/YUV fence); decode 0.2, wait 0.3. Next idea: async PBO readback or VAAPI surface export from GL.
- Intel offscreen: hw decode + download (8 ms) is slower than software decode; only matters without EGL.
- Intel effects project drops frames in playback (41-44 fps of 60, ~30 ms/frame GPU). Ideas: Glow threshold +
  downsample in one half-res pass; let gaussianBlur return the low-res result so combine passes skip the
  full-res upsample. Measure fx_* first; keep NVIDIA unchanged.
- Not started: reverse/color/fusion on Intel, hevc4k, critique rounds, 2.0.0 release.
- Fix 1 (2026-12-15): sharpen fused vertical blur+combine (2 passes not 3), glow bright pass fused with half-res downsample (no full-res intermediate). Intel 600 frames: sharpen 10.2 -> 9.2 s, glow 11.4 -> 10.2 s, effects 17.9 -> 15.4 s; NVIDIA unchanged (~2.8 s, noise). Frames: glow identical, sharpen 73 dB PSNR. Plain gaussian_blur unchanged (sigma 4 stays full-res to stay exact).
- Fix 2 (2026-12-15): gaussianBlur halves the resolution above sigma 2.5 (was 6; exact 2x2 prefilter, as in mpv/Blender-style pyramid blurs). Intel 600 frames: fx_blur 8.6 -> 7.0 s, fusion 10.1 -> 8.6 s, effects 14.0 -> 11.5 s; NVIDIA 2.1-2.6 -> 2.07-2.26 s. PSNR vs before 57-64 dB.
- Fix 3 (2026-12-15): colour grading: plain corrector nodes use a shader specialised by active-feature bitmask (cached), and runs of up to 4 plain consecutive corrector nodes (read once, no key/blur/HDR) are fused into one pass (as mpv/libplacebo chain colour ops in one shader). Intel color render 12.1 -> 8.5 s, NVIDIA 2.56 -> 2.47 s. Frames vs before: 72.9 dB PSNR (ProRes export). CI quick tests: only test_uifonts (InspectorPanel) and test_compfilters (softGlow) fail, same as before this change, neither touches GlGrade.
- Fix 4 (2026-12-15): reverse export decodes the next GOP on the helper decoder thread while the current one is rendered (the playback decode-ahead, now also for exports, exact frames: a request waits for the stretch; the helper inherits export decode). Intel reverse render 9.7 -> 7.5 s, NVIDIA 4.27 -> 3.55 s. Output frames identical (PSNR inf, both GPUs). CI quick tests: only test_uifonts and test_compfilters fail, as before.

## Round 1 done 2026-12-15 (commits bfc83d20..651885e5, local, not pushed)
Kept: readback depth, effects fusion, blur threshold (effects only; comp blur back to sigma 6 for CPU parity), colour shader variants + fused chains, reverse GOP prefetch. Builds/tests only via scripts/ci_build.sh (owner: never build locally).
Open for round 2: re-bench Fusion after 651885e5 (comp blur revert may undo some of 10.1->8.6 s); leaks CI run (~5.5 h) not done; no-GPU path; first-use shader compile hitch; per-variant grade test; reverse frame pool (sys time ~3 s Intel); glow/sharpen/bloom passes; Intel effects playback fps; hwenc probe cache key ignores environment (Auto falls back to x264/x265).
Then: 2.0 issue queue in docs/notes/2.0-issues.md.

## Round 2 verification (2026-12-16)
- Leaks CI run of HEAD (70365878, same sources as 79eaab5c): https://github.com/SeniorMatt/kinoklip/actions/runs/49615782514 (branch perf-leaks, ~5.5 h; result not yet read).
- scripts/ci_build.sh: KK_CI_BRANCH=<name> (parallel builds on separate branches), KK_CI_BASE=<commit> (old sources, HEAD's workflow).
- hwenc probe cache (round 2 fix 1): key now includes env (DRI_PRIME, LIBVA_*, CUDA/NVIDIA_VISIBLE_DEVICES...), /dev/nvidia*, libnvidia-encode/libcuda stats; negative results expire (6 h, crash/hang 1 h, old format at once); same idea as Chromium's re-check on driver change; probing stays lazy in the export/Deliver worker thread. CI quick suite green.
- Round 2 fix 2 (2026-12-16): Bloom thresholds + downsamples once (one half-res bright pass, as Glow/Blender glare/MLT) and blurs its 3 octaves from that level; Glow, Bloom and Sharpen (sigma > 6) keep the blurred low-res level and the combine samples it by uv (no full-res upsample pass). Intel 600-frame render: fx_bloom 12.4 -> 8.1 s, fx_glow 7.75 -> 7.08 s, effects 11.2 -> 10.4 s, fx_sharpen unchanged (7.4 s, already fused); NVIDIA unchanged (2.5 s). Playback was already 60 fps / 0 dropped for effects, fx_glow, fx_sharpen, fx_bloom on Intel. Frames vs before (ProRes): bloom 77.9 dB, glow 84.8 dB, sharpen identical. CI quick suite 322/322.
- Round 2, reverse frame pool (2026-12-16): REVERTED. The download already recycles buffers (VideoFrameFactory av_buffer_pool); a shared pool for the dma-buf download closure gave no gain (Intel reverse export 8.0-8.2 s base vs 8.3-8.5 s new, sys 3.4-3.7 s vs 3.9-4.1 s, 4 runs alternating), so the sys time is not frame-download allocation.
