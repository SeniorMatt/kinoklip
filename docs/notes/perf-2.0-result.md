# Kinoklip 2.0 performance: result (2026-12-16)

Bench: 10 s 1080p60 clip (600 frames) unless named, median of 3, back to back; Intel UHD (VAAPI) and GTX 1650 (NVENC). Floors = ffmpeg alone, same codec and hardware.

| case | Intel before -> after (floor) | NVIDIA before -> after (floor) |
|---|---|---|
| plain | 6.3-8.8 -> 5.0 (3.75) | 5.1 -> 2.5 (2.21) |
| effects | 17.9 -> 10.5 | 3.1 -> 2.5 |
| color | 12.1 -> 8.6 | 2.75 -> 2.6 |
| fusion | 10.1 -> 8.35 | 2.67 -> 2.58 |
| bloom | 12.4 -> 8.1 | 2.56 -> 2.50 |
| reverse | 9.7 -> 7.5 | 4.27 -> 3.6 |
| 4K HEVC | 9.4 (7.89) | 4.5 (4.04) |
| ProRes | 4.5 (sw prores_ks 27-30) | 4.9 |
Playback: every case 60 fps, 0 dropped, both GPUs (4K 30 = source rate); Intel effects was 27 fps with ~185 drops.

Round 1: 2 PBO readbacks in flight; sharpen/glow fused passes; effect blur halves above sigma 2.5; colour shader variants + fused corrector chains; reverse export GOP prefetch on helper thread. Critic: Soft Glow GPU/CPU parity broke (comp blur back to sigma 6), grade chain programs leaked on destroy, pre-existing font test; all fixed (651885e5).
Round 2: hwenc probe cache keyed on environment/NVIDIA libs, stale negatives expire (Auto no longer stuck on x264/x265); bloom single half-res bright pass, glow/bloom/sharpen skip full-res upsample. Tried and dropped: reverse frame pool (no gain). Critic: no problems; full suite 375/375, leaks clean (round-1 sources), software paths ok.

Limit, honestly:
- At the limit (evidence): ProRes (beats floor), 4K HEVC (+11-19 %, decode-bound), NVIDIA every case (+14 % or less, startup/pipeline fill), audio (0.3 s startup), playback (all at source rate).
- Not proven at the limit: Intel plain +33 % (needs zero-copy GL->encoder, gain unknown); Intel color/fusion/effects +120-180 % (GPU pass/bandwidth bound on iGPU, est. 1-2 s each from more fusion and 8-bit earlier); reverse +63-100 % (3.5 s sys time unprofiled; profile first).
- Not yet verified: leaks/soak on round-2 sources (run dispatched, branch perf-leaks2); no-GPU frame compare of round-2 shaders.
