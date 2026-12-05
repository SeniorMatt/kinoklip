// SPDX-License-Identifier: GPL-3.0-or-later
// SpeechModels — the Whisper model files Create Subtitles from Audio can use (spec 227): OpenAI
// Whisper weights (MIT) in whisper.cpp's ggml format, multilingual. Never bundled; downloaded
// only when the user asks, through the same model manager as the other AI tools.
#pragma once

#include "matting/ModelCatalog.h"

#include <QVector>

namespace kk::transcribe {

/// Tiny, Base and Small, in that order (Base is the default).
[[nodiscard]] const QVector<const matting::ModelInfo*>& speechModels();
/// The model with @p id ("whisper-base", ...), or the default (Base) for an unknown id.
[[nodiscard]] const matting::ModelInfo& speechModel(const QString& id);
/// The id of the model used when the user has not chosen.
[[nodiscard]] QString defaultSpeechModelId();

} // namespace kk::transcribe
