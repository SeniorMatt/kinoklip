// SPDX-License-Identifier: GPL-3.0-or-later
// MagicMaskModels — the files Magic Mask runs (MobileSAM, spec 226; SAM 2.1, spec 353): never
// bundled, downloaded only when the user asks, through the same model manager as Background Removal.
#pragma once

#include "matting/ModelCatalog.h"

#include <QVector>

namespace kk::magicmask {

/// MobileSAM image encoder (float32 ONNX, 28 MB).
[[nodiscard]] const matting::ModelInfo& encoderModel();
/// MobileSAM mask decoder, single-mask variant (float32 ONNX, 16 MB).
[[nodiscard]] const matting::ModelInfo& decoderModel();
/// True if both MobileSAM files are installed.
[[nodiscard]] bool mobileSamInstalled();
/// SAM 2.1 Hiera-Tiny video tracker (spec 353): five graphs and constants.json, in the order
/// createSam2Segmenter() takes them; 83 MB together.
[[nodiscard]] const QVector<matting::ModelInfo>& sam2Models();
[[nodiscard]] bool sam2Installed();
/// The six files as one thing to show and agree to: name, total size, licence, source.
[[nodiscard]] matting::ModelInfo sam2Summary();
/// True if Magic Mask can run: SAM 2.1 or MobileSAM is installed.
[[nodiscard]] bool modelsInstalled();

} // namespace kk::magicmask
