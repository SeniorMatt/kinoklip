// SPDX-License-Identifier: GPL-3.0-or-later
// FrameModels — the two models of spec 383 (Speed Warp, Super Scale). They are matting::ModelInfo
// so that the consent dialog, the download and the checksum are the ones every AI model uses.
#pragma once

#include "aiframes/FrameBackend.h"
#include "matting/ModelCatalog.h"

namespace kk::aiframes {

[[nodiscard]] const matting::ModelInfo& frameModel(FrameModel model);

} // namespace kk::aiframes
