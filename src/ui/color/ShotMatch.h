// SPDX-License-Identifier: GPL-3.0-or-later
// ShotMatch — Color page clips strip > Shot Match to This Clip (spec 315): judges several
// frames of each clip (render/ColorMatch.h) and gives every chosen clip a "Shot Match"
// corrector node with ordinary wheel and saturation values, all clips in one undo step.
#pragma once

#include "render/ColorMatch.h"

#include <QImage>
#include <QVector>

#include <cstdint>
#include <functional>
#include <memory>

namespace kk {

class Project;
struct TimelineData;
struct ClipGrade;

namespace shotmatch {

/// The frame width the clips are judged at.
inline constexpr int kFrameWidth = 480;

/// Renders @p frame of @p timeline, kFrameWidth wide (null image: failed).
using RenderFn
    = std::function<QImage(std::shared_ptr<const TimelineData> timeline, int64_t frame)>;
/// Called before each frame with the frames done and in all; false cancels.
using ProgressFn = std::function<bool(int done, int total)>;

struct Result
{
    int matched = 0; ///< clips that got a new correction
    int skipped = 0; ///< no picture, locked, too little to judge or already matching
    bool cancelled = false; ///< nothing was changed
};

/// Adds to @p samples the pixels of several frames of clip @p clipId as it enters a new node,
/// without the node labelled @p label that an earlier match added. False: cancelled.
bool sampleClip(const TimelineData& data, quint64 clipId, const QString& label,
    const RenderFn& render, std::vector<colormatch::Rgb>& samples,
    const std::function<bool()>& frameDone = {});
/// Takes the node labelled @p label off the end of @p grade.
void removeLastNode(ClipGrade& grade, const QString& label);

/// Matches @p clipIds of timeline @p timelineUid to clip @p referenceId. A clip that was
/// matched before gets its "Shot Match" node replaced.
Result run(Project& project, quint64 timelineUid, quint64 referenceId,
    const QVector<quint64>& clipIds, const RenderFn& render, const ProgressFn& progress = {});

} // namespace shotmatch
} // namespace kk
