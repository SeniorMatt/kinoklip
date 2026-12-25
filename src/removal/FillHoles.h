// SPDX-License-Identifier: GPL-3.0-or-later
// FillHoles — what Object Removal's generated fills (spec 354, 388) take out of each frame, as
// the effect's parameters say: its region or a Magic Mask's subject. Shared by the Edit page
// effect and the Compositing node.
#pragma once

#include "core/EffectInstance.h"

#include <QImage>
#include <QSize>

#include <functional>

namespace kk::removal {

/// The clip frame of the clean plate when the plate is to be moved with the camera (Clean Plate
/// with Plate Follows Camera: made like a fill, with Generate Fill), else -1.
[[nodiscard]] int followingPlate(const ParamSet& params);

/// The hole of frame @p frame at @p size (Grayscale8). The region's pixels are those of a
/// @p timeline sized picture that the source fits into; @p magic is the Magic Mask to use when
/// the parameters ask for its subject. Safe to call from the fill's worker thread.
[[nodiscard]] std::function<QImage(int frame, QSize size)> removalHoles(
    const ParamSet& params, quint64 magic, QSize timeline);

} // namespace kk::removal
