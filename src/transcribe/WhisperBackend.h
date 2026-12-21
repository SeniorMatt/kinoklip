// SPDX-License-Identifier: GPL-3.0-or-later
// WhisperBackend — the real speech engine (whisper.cpp, MIT) behind transcribe::Backend. Without
// KK_HAVE_WHISPER it still exists and fails with the "not built in" reason.
#pragma once

#include "transcribe/TranscribeTypes.h"

namespace kk::transcribe {

[[nodiscard]] std::unique_ptr<Backend> makeWhisperBackend();

} // namespace kk::transcribe
