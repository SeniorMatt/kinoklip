# src/aiframes - Speed Warp and Super Scale (AI tools, spec 383)

Frames made by local models: the frame between two source frames (Retime Process > Speed Warp, RIFE) and a small
clip enlarged (Clip Attributes > Super Scale, Real-ESRGAN). Optional: needs ONNX Runtime; each model is
downloaded only when the user asks. Without them the ordinary picture is drawn.

| File | What |
|---|---|
| `FrameModels.h` | the two model files (size, SHA-256, pinned URL, licence), as `matting::ModelInfo` |
| `FrameBackend.h` | one model session; `OnnxFrameBackend.cpp` is the real one (compiled out without the runtime) |
| `FrameMath.h` | tiles with feathered overlaps, sharpening, alpha; runtime-free and tested |
| `FrameService.h` | the singleton the renderer asks: memory + disk cache with a size limit, a lowest-priority worker, waiting renders, cancel, progress |

The renderer part is `render/GlAiFrames.cpp`. The CPU renderer (no OpenGL) does not run the models.
Tests plug in a stand-in with `FrameService::setBackendFactory()`; never commit model files.
