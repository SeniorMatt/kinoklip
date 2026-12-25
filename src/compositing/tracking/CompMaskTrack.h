// SPDX-License-Identifier: GPL-3.0-or-later
// CompMaskTrack — "Follow Subject" for the mask nodes of the Compositing page (spec section
// 388): the planar track of the picture under the mask, without setting up a tracker node.
// planCompMaskTrack() takes the mask's outline at the playhead as the region and the picture the
// mask is used on as what to track; storeCompMaskTrack() keys the node like Follow Track does.
// Pure maths and project types, no widgets.
#pragma once

#include "compositing/tracking/TrackFollow.h"
#include "compositing/tracking/TrackerRunner.h"
#include "core/Composition.h"

#include <QSize>
#include <QString>

#include <optional>
#include <vector>

namespace kk::tracking {

/// True for the mask nodes with a shape that can follow a subject.
[[nodiscard]] bool isShapeMaskNode(const CompNode& node);

/// The node whose picture mask node @p maskId is used on: the main input of the first node the
/// mask (through other mask nodes) is connected to, else the first MediaIn. 0 if there is none.
[[nodiscard]] quint64 maskSubjectSource(const Composition& comp, quint64 maskId);

struct CompMaskTrackPlan
{
    TrackJob job; ///< comp frames; `source` is left for the caller
    quint64 nodeId = 0;
    quint64 sourceNode = 0; ///< whose picture is tracked
    int64_t startFrame = 0; ///< the frame the mask keeps its place on
};

/// Plans following mask node @p maskId from comp frame @p playhead to the last (@p forward) or
/// the first frame. nullopt with a sentence in @p why when it cannot be done.
[[nodiscard]] std::optional<CompMaskTrackPlan> planCompMaskTrack(const Composition& comp,
    quint64 maskId, int64_t playhead, int64_t frameCount, QSize frameSize, bool forward,
    QString* why);

/// Keys mask node @p target from @p samples (one or both runs from @p startFrame): position,
/// size and angle, or shape keys with @p options.perspective; keepKeys as for Follow Track.
bool storeCompMaskTrack(CompNode& target, const std::vector<TrackSample>& samples,
    int64_t startFrame, QSize frameSize, const FollowOptions& options);

} // namespace kk::tracking
