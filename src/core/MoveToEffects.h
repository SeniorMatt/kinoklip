// SPDX-License-Identifier: GPL-3.0-or-later
// MoveToEffects — "Move to Effects" of the Inspector's Transform, Cropping and Masks sections
// (GitHub issue 48, docs/behavior-spec.md section 243): the fixed section's values, keyframes
// included, become the matching effect of the clip's stack, and the section is reset. Resolve
// keeps the fixed sections and offers ResolveFX Transform and crop effects for ordered use; this
// is the bridge between the two.
//
// The fixed sections are applied in a fixed order: crop on the source picture, then the effects,
// then the masks, then the transform. The new effect goes where the section was, so the picture
// does not change: the crop becomes the first effect of the stack, the transform and the masks
// the last ones. The caller makes the change one undo step (InspectorPanel::editClip).
#pragma once

#include "core/TimelineData.h"

#include <QSizeF>
#include <QVector>

namespace kk::movetoeffects {

enum class Section {
    Transform, ///< Position, Zoom, Rotation, Anchor, Flips -> the Transform effect (last)
    Cropping, ///< Crop Left / Right / Top / Bottom -> the Feathered Crop effect (first), feather 0
    Masks ///< every mask -> one Mask effect each (last), in list order
};

/// True if the section of @p clip holds something other than its defaults (a value, a flip or
/// a keyframe; for Masks: at least one mask).
[[nodiscard]] bool hasContent(const ClipData& clip, Section section);

/// Moves @p section of @p clip into new effects (ids from @p ids.allocateId()) and resets the
/// section. @p sourcePx is the clip's source picture in pixels, the unit of the crop values
/// (Cropping only). Returns the ids of the new effects, empty when there was nothing to move.
QVector<quint64> move(ClipData& clip, Section section, TimelineData& ids, QSizeF sourcePx);

/// Moves the one mask @p maskId of @p clip into a Mask effect (last in the stack). Returns the
/// effect id, 0 if the clip has no such mask.
quint64 moveMask(ClipData& clip, quint64 maskId, TimelineData& ids);

} // namespace kk::movetoeffects
