# Benchmarks

Raw data: [2026-12-07.csv](2026-12-07.csv). The readme chart is drawn from it by `scripts/bench_chart.py`.

1.16 release charts: [2026-12-08.csv](2026-12-08.csv), Kinoklip 1.15.0 against 1.16 (`v115_s`, `new_s`, average of 2 runs on the same laptop and files) and the Resolve times from 2026-12-07. Drawn by `scripts/release_charts.py` into `docs/images/release/1.16/`.

## How it was measured (2026-12-07)

- **PC:** Acer Nitro laptop, Intel i5-10300H (4 cores, 8 threads), NVIDIA GTX 1650 4 GB, Ubuntu, NVIDIA driver.
- **Apps:** Kinoklip dev builds of 2026-12-07 (the build is in each row; later builds are only faster) and DaVinci Resolve 21.2.1 free. Resolve used CUDA on the same GTX 1650.
- **Same work in both apps:** the same source files and the same edits (cuts, dissolves, text titles), with the cuts imported into Resolve through FCPXML.
- **Timing:** wall-clock seconds from start to a finished file, waiting for the PC to be quiet (load under 2) where possible. For Resolve, the render queue's own "Completed in" time.
- **DNxHR in Resolve:** "Bypass re-encode when possible" turned off, so it really encodes.
- **Lowest time:** each app's lowest time is the one charted.

## What the free Resolve on Linux cannot do

- **Phone and camera files:** it cannot open H.264 or HEVC, so it has no numbers for those sources.
- **MP4:** it cannot export H.264/AAC MP4. Kinoklip does it with NVENC, for example the 60 s edit in 16 s and a 30 s 4K HEVC edit to 4K MP4 in 13 s.
- **ProRes 4444:** it did not import the ProRes 4444 test timeline.

## Caveats

- **File size:** Kinoklip's ProRes uses a fixed quality per profile, so its files are smaller than Resolve's on easy footage (4K ProRes HQ: 1.2 GB vs 2.5 GB for 30 s). DNxHR sizes are identical.
- **Load:** some runs had other work on the PC. The rows in the CSV note the load where it was high.
