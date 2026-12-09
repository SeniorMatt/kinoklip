// SPDX-License-Identifier: GPL-3.0-or-later
// SilenceCut — Edit > Ripple Delete Silence (issue 50): finds the silent parts of audio clips and
// cuts them out of the timeline, together with the clips linked to them.
//
// Three steps, so a dialog can analyse once and then change the settings with a live count:
//   1. analyse()      decodes the clip's source range into short level blocks (slow, worker thread)
//   2. planClip()     turns the levels and the settings into cut ranges in timeline frames
//   3. apply()        removes the ranges (ripple), right to left, and sets the fades
#pragma once

#include "core/TimelineData.h"
#include "render/AudioNormalize.h"

#include <QString>
#include <QVector>

#include <atomic>
#include <functional>
#include <utility>
#include <vector>

namespace kk::silencecut {

/// What counts as silence and what is kept around the speech.
struct Params
{
    double thresholdDb = -40.0; ///< a block quieter than this (dBFS) is silent
    double minSilenceSec = 0.5; ///< shorter silent stretches are left alone
    double padBeforeSec = 0.1; ///< audio kept before speech (at the end of a silent stretch)
    double padAfterSec = 0.1; ///< audio kept after speech (at the start of a silent stretch)
    int fadeFrames = 0; ///< audio fade out / in at each new cut, in frames (0 = none)
};

constexpr double kBlockSec = 0.01; ///< level resolution: one RMS value per 10 ms

/// Levels of one clip's source range: RMS in dBFS of every 10 ms block (both channels), -200 for
/// digital silence.
struct Levels
{
    bool valid = false; ///< false: unreadable file, no audio, or cancelled
    QString error;
    std::vector<float> db;
};

/// Measures the levels of @p source (decodes its range at 48 kHz stereo in blocks). Runs on any
/// thread (one decoder per call); @p cancel is polled between blocks, @p progress gets the
/// fraction done.
[[nodiscard]] Levels analyse(const audionorm::Source& source,
    const std::atomic<bool>* cancel = nullptr, const std::function<void(double)>& progress = {});

/// The silent stretches of @p levels that the cuts remove, as [start, end) seconds from the start
/// of the analysed range: stretches at least minSilenceSec long, shortened by the padding on
/// every side that borders speech (the clip's own edges get no padding).
[[nodiscard]] std::vector<std::pair<double, double>> findSilences(
    const Levels& levels, const Params& params);

/// The cuts of one audio clip, in the timeline frames the clip has now.
struct Plan
{
    quint64 clip = 0; ///< the analysed audio clip
    QString skipReason; ///< not empty: the clip cannot be cut (speed change, no audio, ...)
    std::vector<std::pair<int64_t, int64_t>> cuts; ///< [start, end) frames, ascending, disjoint
    [[nodiscard]] int64_t frames() const;
};

/// Cut ranges of clip @p clipId for @p levels (analysed from audionorm::Source of the clip, see
/// sourceOf()). Clips with a speed change or a retime curve are skipped: their silences would
/// not line up with the frames.
[[nodiscard]] Plan planClip(
    const TimelineData& data, quint64 clipId, const Levels& levels, const Params& params);

/// The source range of a media audio clip for analyse() (empty path when the clip is unusable).
[[nodiscard]] audionorm::Source sourceOf(
    const TimelineData& data, const QString& path, const ClipData& clip);

/// Removes the cuts of every plan and returns how many cuts were made. Plans are applied from
/// the right to the left, so every position stays valid; a plan's cuts go through its clip, the
/// clips linked to it and every other sync-locked track that no other plan's clips use, so
/// several selected clips never cut each other's tracks. Audio clips next to a new cut get
/// fadeFrames of fade out / in.
int apply(TimelineData& data, const std::vector<Plan>& plans, const Params& params);

/// Total length of all cuts of @p plans in seconds at @p fps.
[[nodiscard]] double seconds(const std::vector<Plan>& plans, Rational fps);
/// Number of cuts in @p plans.
[[nodiscard]] int count(const std::vector<Plan>& plans);

} // namespace kk::silencecut
