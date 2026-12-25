// SPDX-License-Identifier: GPL-3.0-or-later
// RegionFollow — makes the region of Object Removal (Center X / Y, Width, Height) follow an
// object (spec section 388): from a mask of the clip, from a Match Move track, or from a track
// of the region itself (run as a mask track of a mask of the region's size). The result is plain
// keyframes. Pure maths on project types.
#pragma once

#include "core/EffectInstance.h"
#include "core/Mask.h"
#include "core/Rational.h"
#include "core/TimelineData.h"

#include <QSizeF>

namespace kk::tracking {

/// The effect's region at clip-local @p frame as a rectangle or ellipse mask with id @p id.
[[nodiscard]] MaskData regionMask(const EffectInstance& fx, int64_t frame, quint64 id);

/// Keys Center X / Y, Width and Height of @p fx with the bounds of @p mask at every frame of a
/// clip @p duration frames long. False when the mask has no shape on any frame.
bool regionFromMask(EffectInstance& fx, const MaskData& mask, int64_t duration);

/// The region moves (and grows) as Match Move @p track of @p clip did, keeping its place at
/// clip-local @p offsetFrame. False when the effect has no usable track.
bool regionFromTrack(EffectInstance& fx, const ClipData& clip, const EffectInstance& track,
    int64_t offsetFrame, QSizeF frameSize, Rational fps);

} // namespace kk::tracking
