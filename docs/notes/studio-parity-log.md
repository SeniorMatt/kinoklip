# Studio parity log

Running log of the studio-parity branch (newest last).

- 2026-12-05: milestone 1 done: docs/studio-parity.md (49 Studio-only rows: 13 done, 10 partial, 26 missing) and the roadmap section "Studio parity".
- 2026-12-05: milestone 2 started: Magic Mask engine (src/magicmask: prompts, MobileSAM ONNX segmenter checked against the real files' tensor names and shapes, mask propagation both ways, model catalogue), spec 226, test_magicmask. UI palette and node still open. Mobile SAM files hashed locally; no model is committed.
- 2026-12-05: Magic Mask on the Color page: store, GPU and CPU key, palette, AI Models rows, drift retry, guide article, spec 226.4 to 226.9. Real MobileSAM check on a band-studio excerpt (frames in ~/cutwise-shots/magicmask): a box plus point follows a person over 24 frames; a single point on a thin part drifts (the retry and the box advice follow from that).
- 2026-12-05: Magic Mask palette green on CI (run 47544625657, 287 of 288; only check_status, left for the merge). Screenshots in ~/cutwise-shots/magicmask. Next: auto subtitles (whisper.cpp).
- 2026-12-05: Create Subtitles from Audio written (whisper.cpp vendored, src/transcribe, dialog, Timeline menu action, spec 227, guide, translations); CI only until the export benchmark ends.
- 2026-12-05: Create Subtitles from Audio green on CI (run 47552624605: 289 of 290, only check_status). Motion Effects palette + Temporal Noise Reduction + Better spatial mode written (spec 228), CI next.
- 2026-12-06: stopped on the owner's request. Create Subtitles from Audio is green on CI. Motion Effects palette, Temporal Noise Reduction and Better spatial mode (spec 228) are pushed; CI run 47556634096 had not been checked. Screenshots in all three looks (rule 9) for the subtitles dialog and the Motion Effects palette are still to take, and the real Whisper run on a clip. Next: check that run, then those, then Speed Warp / Super Scale / Scene Cut Detection.
- 2026-12-06: CI run 47556634096 result: only 2 real failures besides check_status. test_uifonts: ColorMotionEffects.cpp:69 sets a bold font itself (use uifonts roles instead of QFont setBold). test_mediapool effectCatalogueIsComplete (tests/core/test_mediapool.cpp:137): the video effect count changed by one with Temporal Noise Reduction; update the expected count. Not fixed yet (stopped).
