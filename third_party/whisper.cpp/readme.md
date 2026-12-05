# whisper.cpp (vendored, pruned)

[ggml-org/whisper.cpp](https://github.com/ggml-org/whisper.cpp) tag v1.7.4. High-performance inference of OpenAI's
Whisper speech recognition models (Georgi Gerganov and the ggml authors). Licence: MIT, see LICENSE (GPL-compatible).
Only what the CPU build needs is copied: `src/`, `include/`, `cmake/`, `ggml/` without the GPU and other
backends (CUDA, HIP, Metal, MUSA, Kompute, SYCL, Vulkan, CANN, RPC, BLAS, AMX), and no examples, bindings,
models, samples or tests. Nothing is edited. Built by CMake (`KK_WITH_WHISPER`, on by default) as the library
`whisper`; used through `src/transcribe/`. The model files (OpenAI Whisper weights in ggml format, MIT) are not
part of Kinoklip: the user downloads them on request through the AI model manager.
