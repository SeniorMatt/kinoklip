// SPDX-License-Identifier: GPL-3.0-or-later
// ExportEstimate — the "time left" of a render (Deliver page, render queue, command line).
//
// Frames per second alone is a poor guide when parts of the timeline are heavy (a green screen key,
// many effects, several layers): the first minute may be a plain clip and the rest a stack of
// keyed layers. The estimate here weighs the frames still to render:
//   1. frameCosts() gives every frame a relative cost from what is on it: layers, effects (keys
//      and AI effects count more), masks, grades, compositions and transitions.
//   2. The timeline is cut into segments; the speed (seconds per cost unit) comes from the last
//      few seconds of rendering (a moving average) and is refined for each class of segments by
//      the segments already rendered, so a kind of segment that proved slower than its cost says
//      is expected to stay slower.
//   3. The shown value is smoothed: it counts down with the clock and moves only part of the way
//      to each new raw estimate, so it does not jump around.
#pragma once

#include "core/TimelineData.h"

#include <cstdint>
#include <deque>
#include <map>
#include <vector>

namespace kk::exportestimate {

/// Relative cost of every frame of [@p first, @p first + @p count) of @p timeline (1 = one plain
/// video clip). Always at least kMinFrameCost. Only video tracks count; an audio-only range
/// costs the minimum everywhere.
[[nodiscard]] std::vector<double> frameCosts(const TimelineData& timeline, int64_t first, int64_t count);

/// The weights frameCosts() uses (exposed for tests and tuning).
struct Weights
{
    double frame = 0.2; ///< every frame: composite, readback, encode
    double layer = 1.0; ///< a media clip on a video track: decode, upload, draw
    double generated = 0.4; ///< title, solid, generator
    double nested = 3.0; ///< a nested or compound clip
    double effect = 0.6; ///< each enabled effect
    double keyEffect = 2.5; ///< a keying effect (the Key group)
    double heavyEffect = 5.0; ///< background removal and other AI effects
    double mask = 0.4; ///< each mask
    double grade = 0.5; ///< a clip with a Color page grade
    double composition = 3.0; ///< a clip with a Fusion composition
    double transition = 1.0; ///< the transition itself, on top of its two clips
};
constexpr double kMinFrameCost = 0.05;

/// Moving-average, segment-weighted estimator of the remaining time.
class Estimator
{
public:
    /// @p frameCosts: cost of each frame still to render, from the first one (see frameCosts()).
    explicit Estimator(std::vector<double> frameCosts);

    /// Reports progress: @p framesDone frames are finished after @p elapsedSeconds of rendering.
    /// Call it as often as it is known (every frame is fine); calls must not go back in time.
    void update(int64_t framesDone, double elapsedSeconds);

    /// Smoothed seconds left; -1 while there is not enough data yet.
    [[nodiscard]] double etaSeconds() const { return m_shown; }
    /// The unsmoothed estimate of the last update (-1 while unknown).
    [[nodiscard]] double rawEtaSeconds() const { return m_raw; }
    /// Seconds per cost unit over the recent window (0 while unknown).
    [[nodiscard]] double recentRate() const { return m_recentRate; }

    [[nodiscard]] int64_t totalFrames() const { return int64_t(m_cost.size()); }

private:
    struct Sample
    {
        double seconds;
        int64_t frames;
    };
    struct ClassStats
    {
        double rate = 0.0; ///< seconds per cost unit of the latest segments of this class
        int count = 0; ///< finished segments of this class
    };
    [[nodiscard]] double costBetween(int64_t from, int64_t to) const; ///< frames [from, to)
    [[nodiscard]] static int classOf(double perFrameCost);
    void closeSegments(int64_t framesDone, double elapsedSeconds);
    [[nodiscard]] double computeRaw(int64_t framesDone) const;
    [[nodiscard]] double timeAt(int64_t frames) const; ///< elapsed time at a frame count, interpolated

    std::vector<double> m_cost;
    std::vector<double> m_prefix; ///< m_prefix[i] = cost of frames [0, i)
    int64_t m_segmentFrames = 1;
    std::deque<Sample> m_window; ///< recent samples (about kWindowSeconds)
    std::vector<Sample> m_history; ///< one sample per update with progress, for segment times
    int64_t m_nextSegment = 0; ///< segments [0, m_nextSegment) are finished and measured
    std::map<int, ClassStats> m_classes;
    double m_allSeconds = 0.0; ///< every finished segment
    double m_allCost = 0.0;
    double m_recentRate = 0.0;
    double m_raw = -1.0;
    double m_shown = -1.0;
    double m_lastElapsed = 0.0;
    int64_t m_lastFrames = 0;
};

} // namespace kk::exportestimate
