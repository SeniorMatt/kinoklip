// SPDX-License-Identifier: GPL-3.0-or-later
// WhisperModels — the speech models Create Subtitles from Audio runs. Never bundled: each is
// downloaded only when the user asks, through the same model manager as Background Removal.
#pragma once

#include "matting/ModelCatalog.h"

#include <QString>
#include <QStringList>
#include <QVector>

namespace kk::transcribe {

/// All speech models, smallest first (Tiny, Base, Small, Medium; quantised ggml files).
[[nodiscard]] const QVector<matting::ModelInfo>& whisperModels();
/// The model the dialog selects first (Base).
[[nodiscard]] const matting::ModelInfo& defaultWhisperModel();
/// The model with this id, or nullptr.
[[nodiscard]] const matting::ModelInfo* whisperModelById(const QString& id);

/// The speech detector (Silero VAD, MIT) that goes with every speech model: it finds where somebody
/// speaks, so Whisper does not invent lines over silence or music. Downloaded together with the speech
/// model, under the same consent.
[[nodiscard]] const matting::ModelInfo& whisperVadModel();

/// One spoken language the model knows: Whisper code ("de") and its display name in the
/// user's language ("German"). Index 0 is "Auto" with an empty code.
struct LanguageChoice {
    QString code;
    QString name;
};
[[nodiscard]] QVector<LanguageChoice> whisperLanguages();

/// True when this build contains the speech engine (CMake option KK_WITH_WHISPER).
[[nodiscard]] bool whisperAvailable();
/// Why the action is disabled when whisperAvailable() is false.
[[nodiscard]] QString whisperUnavailableReason();

} // namespace kk::transcribe
