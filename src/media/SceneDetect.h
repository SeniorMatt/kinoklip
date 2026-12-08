// SPDX-License-Identifier: GPL-3.0-or-later
// Scene cut detection: finds the shots of a flattened clip (roadmap: Cut / Edit page Scene Cut
// Detection).
#pragma once

#include <QImage>
#include <QString>
#include <QVector>

#include <functional>

namespace kk::media::scenedetect {

/// Default sensitivity: a cut is where the score reaches it (0..1; lower finds more cuts).
inline constexpr double kDefaultThreshold = 0.3;

/// Mean absolute difference (0..255) of two gray pictures of the same size.
[[nodiscard]] double meanAbsDiff(const QImage& a, const QImage& b);

/// The score of a frame, the way FFmpeg's select=scene computes it: the smaller of the mean
/// absolute difference to the previous frame (@p mafd) and its change from the previous
/// difference (@p previousMafd), divided by 100 and limited to 0..1. A flash or a fast pan
/// raises the difference for several frames in a row and so scores low; a hard cut jumps.
[[nodiscard]] double sceneScore(double mafd, double previousMafd);

/// The cuts, as indexes into @p scores: frames that reach @p threshold, at least
/// @p minGapFrames after the last cut (the first of a run of high scores wins).
[[nodiscard]] QVector<int> cutsFromScores(
    const QVector<double>& scores, double threshold, int minGapFrames = 6);

/// The start times (µs, media time) of the first frames of the shots after the first one, in
/// [@p startUs, @p endUs). Frames are decoded small (64 px wide), one per frame period. @p stop
/// is polled between frames (return true to give up: the cuts found so far are returned);
/// @p progress gets 0..1. Empty for a file that does not open or has no video.
[[nodiscard]] QVector<int64_t> detectCuts(const QString& path, int64_t startUs, int64_t endUs,
    double threshold = kDefaultThreshold, const std::function<bool()>& stop = {},
    const std::function<void(double)>& progress = {});

} // namespace kk::media::scenedetect
