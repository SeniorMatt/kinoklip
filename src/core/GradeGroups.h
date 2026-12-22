// SPDX-License-Identifier: GPL-3.0-or-later
// GradeGroups — the Color page's groups of clips and Remote versions (spec 315). A group has a
// Pre-Clip and a Post-Clip grade; a grouped clip renders Pre-Clip > Clip > Post-Clip (the
// timeline grade comes later, over the composite). The three graphs are joined into one, so the
// GPU pass and the CPU renderer need no extra stage.
#pragma once

#include "core/TimelineData.h"

namespace kk::gradegroups {

/// The group @p id of @p timeline, or nullptr.
[[nodiscard]] const GradeGroup* find(const TimelineData& timeline, quint64 id);

/// @p pre, then @p clip, then @p post as one node graph (a stage without a connected output
/// changes nothing and is left out).
[[nodiscard]] ClipGrade chain(const ClipGrade& pre, const ClipGrade& clip, const ClipGrade& post);

/// The grade clip @p clip of @p timeline is rendered with: its own, or, in a group with a
/// Pre-Clip or Post-Clip grade, the three joined (kept in @p storage).
[[nodiscard]] const ClipGrade& renderGrade(
    const TimelineData& timeline, const ClipData& clip, ClipGrade& storage);

/// Makes @p clip use the remote grade @p remote (@p on) or its local one again, keeping the
/// other in ClipData::gradeStash. False when nothing changes.
bool setRemote(ClipData& clip, bool on, const ClipGrade& remote);

} // namespace kk::gradegroups
