// SPDX-License-Identifier: GPL-3.0-or-later
// RemixOps — the clips of a remixed song (spec 386): pure edits of a timeline.
#pragma once

#include "core/MusicRemix.h"
#include "core/TimelineData.h"

#include <cstdint>

namespace kk::remix {

/// True if clip @p clipId can be remixed: a plain sound clip of a media file on an unlocked
/// audio track, at normal speed, not linked to a picture.
[[nodiscard]] bool canRemix(const TimelineData& data, quint64 clipId);

/// Remembers @p analysis of the source range of clip @p clipId on it (nothing audible changes).
/// The analysis' sample 0 is the clip's first source sample.
bool startRemix(TimelineData& data, quint64 clipId, const Analysis& analysis);

// The functions below take any piece of a remix; the remix is that piece and the pieces of the
// same group touching it on its track (a copy of a piece elsewhere is left alone).

/// The pieces in timeline order (empty if @p clipId is no remix piece).
[[nodiscard]] QVector<quint64> remixClips(const TimelineData& data, quint64 clipId);

/// Makes the remix last about @p length timeline frames (whole bars; it cannot run into the next
/// clip), version @p variant. Returns whether anything changed.
bool arrangeRemix(TimelineData& data, quint64 clipId, int64_t length, int variant);
/// Another version at the same length.
bool nextVersion(TimelineData& data, quint64 clipId);
/// Back to the single clip with the song as it was.
bool restoreRemix(TimelineData& data, quint64 clipId);

} // namespace kk::remix
