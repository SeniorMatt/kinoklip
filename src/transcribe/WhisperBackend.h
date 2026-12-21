// SPDX-License-Identifier: GPL-3.0-or-later
// WhisperBackend — the real speech engine (whisper.cpp, MIT) behind transcribe::Backend. Without
// KK_HAVE_WHISPER it still exists and fails with the "not built in" reason.
#pragma once

#include "transcribe/TranscribeTypes.h"

#include <QString>

namespace kk::transcribe {

[[nodiscard]] std::unique_ptr<Backend> makeWhisperBackend();

/// Threads for a run on a CPU with @p logicalCpus hardware threads. x86 CPUs usually have two threads per
/// core and the matrix code gains nothing from the second one, so half is used from 4 threads up; at most 8.
[[nodiscard]] int defaultWhisperThreads(int logicalCpus);

/// Loads the speech engine's CPU code once (the fastest variant this CPU supports, from the folder
/// kinoklip-ggml of the package; never from the working directory) and returns one line saying which
/// variant runs and with which CPU features, e.g. "CPU variant ggml-cpu-haswell: AVX2=1 FMA=1 ...".
/// Empty without speech support. Env KK_WHISPER_CPU_VARIANT=<tag> (for example x64) picks one variant
/// by name instead: used by the tests and the speed measurement in CI.
[[nodiscard]] QString speechEngineInfo();

} // namespace kk::transcribe
