// SPDX-License-Identifier: GPL-3.0-or-later
// SubjectDetector — the optional AI part of Smart Reframe: YOLOX-Tiny (Megvii, Apache-2.0 code
// and weights, trained on COCO) run with ONNX Runtime on the CPU, finding people, animals and
// other things. Only used when the user downloaded the model (spec section 300).
#pragma once

#include "matting/ModelCatalog.h"
#include "reframe/SmartReframe.h"

#include <QImage>
#include <QString>

#include <memory>
#include <optional>

namespace kk::reframe {

/// The model file (downloaded with the same consent dialog as the other AI models).
[[nodiscard]] const matting::ModelInfo& detectorModel();

/// True if this build can run it.
[[nodiscard]] bool detectorAvailable();

class SubjectDetector
{
public:
    virtual ~SubjectDetector() = default;
    /// The main subject of @p picture, preferring what is near @p previous; nullopt when
    /// nothing is recognised.
    [[nodiscard]] virtual std::optional<Subject> detect(
        const QImage& picture, const std::optional<Subject>& previous)
        = 0;
};

/// nullptr with a sentence in @p why when the file cannot be loaded.
[[nodiscard]] std::shared_ptr<SubjectDetector> createDetector(
    const QString& modelPath, QString* why);

} // namespace kk::reframe
