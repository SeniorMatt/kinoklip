// SPDX-License-Identifier: GPL-3.0-or-later
// SilenceCut — Edit > Ripple Delete Silence (issue 50): finds the silent parts of audio clips and
// cuts them out of the timeline, together with the clips linked to them.
//
// Three steps, so a dialog can analyse once and then change the settings with a live count:
//   1. analyse()      decodes the clip's source range into short level blocks (slow, worker thread);
//                     analyseMix() does the same for a compound clip's mixed-down audio
//   2. planClip()     turns the levels and the settings into cut ranges in timeline frames; the
//                     silences of a media clip's source are mapped through its speed / retime curve
//   3. apply()        removes the ranges (ripple), right to left, and puts the audio transition
//                     (or a fade) on every new cut
#pragma once

#include "core/TimelineData.h"
#include "render/RenderTypes.h"
#include "render/AudioNormalize.h"

#include <QByteArray>
#include <QString>
#include <QVector>

#include <QHash>

#include <atomic>
#include <functional>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

namespace kk::silencecut {

constexpr double kBlockSec = 0.01; ///< level resolution: one RMS value per 10 ms

/// What counts as silence and what is kept around the speech.
struct Params
{
    double thresholdDb = -40.0; ///< a block quieter than this (dBFS) is silent
    double minSilenceSec = 0.5; ///< shorter silent stretches are left alone
    double padBeforeSec = 0.1; ///< audio kept before speech (at the end of a silent stretch)
    double padAfterSec = 0.1; ///< audio kept after speech (at the start of a silent stretch)
    /// Length of the audio transition (or fade) at each new cut, in frames (0 = none).
    int fadeFrames = 0;
    /// Audio transition put on every cut inside a clip (an EffectRegistry id of category
    /// AudioTransition); empty = a plain fade out / in of fadeFrames on the two pieces.
    QString audioTransition;
    /// A retimed media clip (speed, reverse, retime curve): true measures the silences in the
    /// media's own time (normal clip speed) and maps them through the speed, so the minimum
    /// length and the padding are source time; false (the default) measures them in timeline
    /// time, so a 1 s silence at 200 % counts as 0.5 s. No effect on clips at normal speed.
    bool useSourceSpeed = false;
};

/// Levels of one clip's source range: RMS in dBFS of every 10 ms block (both channels), -200 for
/// digital silence.
struct Levels
{
    bool valid = false; ///< false: unreadable file, no audio, or cancelled
    /// True: the blocks follow the timeline (a compound clip's mix: its own speed is already in
    /// them, block 0 = the clip's first frame); false: they follow the media's source time.
    bool timelineTime = false;
    double blockSec = kBlockSec; ///< seconds per entry of db
    /// Source time (microseconds) of block 0 when the blocks follow the media's source time
    /// (analyse()); -1: the start of the clip's own source range. With it a plan stays right
    /// when the clip is cut, moved or retimed afterwards, as long as it shows analysed audio.
    int64_t originUs = -1;
    QString error;
    std::vector<float> db;
};

/// Measures the levels of @p source (decodes its range at 48 kHz stereo in blocks). The levels
/// are remembered by the file, stream and channel routing in source time (not by the settings):
/// only audio that was never measured is decoded. Runs on any
/// thread (one decoder per call); @p cancel is polled between blocks, @p progress gets the
/// fraction done.
[[nodiscard]] Levels analyse(const audionorm::Source& source,
    const std::atomic<bool>* cancel = nullptr, const std::function<void(double)>& progress = {});

/// The levels analyse() would return without decoding anything; empty when some of the range
/// was never measured.
[[nodiscard]] std::optional<Levels> cachedLevels(const audionorm::Source& source);

/// The levels of the mixed-down audio of clip @p clipId (a compound clip, a nested timeline) of
/// @p snapshot (a Timeline::snapshot(), so it knows the nested timelines): the real mixer plays
/// the clip alone over its timeline frames, in timeline time (Levels::timelineTime). The range is
/// split into pieces mixed in parallel (each with a short pre-roll), and the result is cached by
/// the content of the clip, its nested timelines and the media paths, never by the settings, so
/// the same clip is answered instantly the next time. A clip without fades, transitions, effects
/// or audio keyframes is cached in its source time: a split or trimmed piece needs no new mix,
/// and at another speed the levels are source time (timelineTime false, originUs set) and
/// planClip() maps the speed onto them as for media. Runs on any thread; @p cancel and
/// @p progress work as in analyse().
[[nodiscard]] Levels analyseMix(const TimelineData& snapshot, quint64 clipId,
    std::shared_ptr<const MediaPathMap> media, const std::atomic<bool>* cancel = nullptr,
    const std::function<void(double)>& progress = {});

/// True when analyseMix() of this clip would be answered from its cache (same nested content,
/// speed and media), i.e. opening the dialog again is instant.
[[nodiscard]] bool mixIsCached(const TimelineData& snapshot, quint64 clipId,
    const std::shared_ptr<const MediaPathMap>& media);
/// What analyseMix() of this clip depends on (a hash of the clip, its nested timelines and the
/// media paths; empty when the clip does not exist). Equal signatures: the same levels.
[[nodiscard]] QByteArray mixSignature(const TimelineData& snapshot, quint64 clipId,
    const std::shared_ptr<const MediaPathMap>& media);
/// Forgets all measured levels (tests).
void clearLevelCache();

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
/// sourceOf(), or analyseMix() for a nested clip). A media clip's silences are in source time:
/// they are mapped to timeline frames through its speed, reverse and retime curve, and a frame
/// is cut only when all the source audio it shows is silent.
[[nodiscard]] Plan planClip(
    const TimelineData& data, quint64 clipId, const Levels& levels, const Params& params);

/// The source range of a media audio clip for analyse() (empty path when the clip is unusable);
/// covers everything a retime curve shows of the clip.
[[nodiscard]] audionorm::Source sourceOf(
    const TimelineData& data, const QString& path, const ClipData& clip);

/// Removes the cuts of every plan and returns how many cuts were made. Plans are applied from
/// the right to the left, so every position stays valid; a plan's cuts go through its clip, the
/// clips linked to it and every other sync-locked track that no other plan's clips use, so
/// several selected clips never cut each other's tracks. A cut inside an audio clip gets the
/// audio transition of @p params (its length: fadeFrames); with no transition chosen, or where a
/// cut only trims a clip's edge, the audio clips next to the cut fade out / in over fadeFrames.
int apply(TimelineData& data, const std::vector<Plan>& plans, const Params& params);

/// The red areas the timeline shows for @p plans: for every plan's clip, and the clips linked to
/// it, the frame ranges that will be cut.
using Highlight = QHash<quint64, std::vector<std::pair<int64_t, int64_t>>>;
[[nodiscard]] Highlight highlightOf(const TimelineData& data, const std::vector<Plan>& plans);

/// Total length of all cuts of @p plans in seconds at @p fps.
[[nodiscard]] double seconds(const std::vector<Plan>& plans, Rational fps);
/// Number of cuts in @p plans.
[[nodiscard]] int count(const std::vector<Plan>& plans);

} // namespace kk::silencecut
