// SPDX-License-Identifier: GPL-3.0-or-later
// RemixOps — turning an arrangement of bars into clips.
#include "core/RemixOps.h"

#include "core/AudioTransitions.h"
#include "core/EditOps.h"
#include "core/Retime.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace kk::remix {

namespace {

constexpr double kRate = 48000.0;
constexpr double kFadeSeconds = 0.06; ///< crossfade at a jump (at least two frames)
constexpr qint64 kCutLead = 1440; ///< samples a cut lies before the bar's first attack (30 ms)

/// The remix as it is now: the track, which clips, the piece that carries the song, its place.
struct Found
{
    TrackData* track = nullptr;
    size_t from = 0, to = 0; ///< its clips on the track, [from, to)
    ClipData song; ///< a copy of the carrying piece
    int64_t start = 0, end = 0;
    int64_t limit = std::numeric_limits<int64_t>::max(); ///< where the next clip starts
};

bool find(TimelineData& data, quint64 clipId, Found& f)
{
    const auto loc = editops::findClip(data, clipId);
    if (!loc || loc->track.type != TrackType::Audio)
        return false;
    f.track = data.track(loc->track);
    const std::vector<ClipData>& clips = f.track->clips;
    size_t i = size_t(loc->clipIndex);
    if (f.track->locked || !clips[i].remix)
        return false;
    const quint64 group = clips[i].remix->group;
    auto joined = [&](size_t a) { // clip a + 1 belongs to the same remix and follows clip a
        return clips[a].remix && clips[a + 1].remix && clips[a].remix->group == group
            && clips[a + 1].remix->group == group
            && clips[a].start + clips[a].duration == clips[a + 1].start;
    };
    f.from = i;
    while (f.from > 0 && joined(f.from - 1))
        --f.from;
    f.to = i + 1;
    while (f.to < clips.size() && joined(f.to - 1))
        ++f.to;
    f.start = clips[f.from].start;
    f.end = clips[f.to - 1].start + clips[f.to - 1].duration;
    if (f.to < clips.size())
        f.limit = clips[f.to].start;
    for (size_t k = f.from; k < f.to; ++k) {
        if (!clips[k].remix->barsUs.isEmpty()) {
            f.song = clips[k];
            return true;
        }
    }
    return false;
}

/// Puts @p pieces in the remix's place; @p f then describes them.
void replace(Found& f, std::vector<ClipData> pieces)
{
    std::vector<ClipData>& clips = f.track->clips;
    const size_t n = pieces.size();
    clips.erase(clips.begin() + std::ptrdiff_t(f.from), clips.begin() + std::ptrdiff_t(f.to));
    clips.insert(clips.begin() + std::ptrdiff_t(f.from), std::make_move_iterator(pieces.begin()),
        std::make_move_iterator(pieces.end()));
    f.to = f.from + n;
}

} // namespace

bool canRemix(const TimelineData& data, quint64 clipId)
{
    const auto loc = editops::findClip(data, clipId);
    if (!loc || loc->track.type != TrackType::Audio)
        return false;
    const TrackData* t = data.track(loc->track);
    const ClipData& c = t->clips[size_t(loc->clipIndex)];
    return !t->locked && c.kind == ClipKind::Media && c.linkGroup == 0 && !c.loop
        && !retime::isRetimed(c) && c.duration > 0;
}

bool startRemix(TimelineData& data, quint64 clipId, const Analysis& analysis)
{
    if (!canRemix(data, clipId) || !analysis.valid() || !data.fps.isValid())
        return false;
    ClipData* clip = editops::clipById(data, clipId);
    RemixPart p;
    p.group = data.allocateId();
    p.barCount = analysis.bars();
    p.unsure = analysis.unsure();
    p.bpm = analysis.bpm;
    p.features = analysis.features;
    for (qint64 s : analysis.barStarts)
        p.barsUs.append(clip->sourceInUs
            + std::llround(double(std::max<qint64>(0, s - kCutLead)) * 1e6 / kRate));
    p.sourceInUs = clip->sourceInUs;
    p.sourceEndUs = clip->sourceInUs
        + std::llround(double(clip->duration) * retime::frameUs(data.fps));
    clip->remix = p;
    return true;
}

QVector<quint64> remixClips(const TimelineData& data, quint64 clipId)
{
    QVector<quint64> ids;
    Found f;
    if (find(const_cast<TimelineData&>(data), clipId, f)) {
        for (size_t k = f.from; k < f.to; ++k)
            ids.append(f.track->clips[k].id);
    }
    return ids;
}

bool arrangeRemix(TimelineData& data, quint64 clipId, int64_t length, int variant)
{
    Found f;
    if (!find(data, clipId, f) || !data.fps.isValid())
        return false;
    const RemixPart song = *f.song.remix;
    const int bars = int(song.barsUs.size()) - 1;
    if (bars < 2)
        return false;
    const double frameUs = retime::frameUs(data.fps);
    // Before the first bar line and after the last one the song plays as it is.
    const double head = double(song.barsUs.front() - song.sourceInUs);
    const double tail = std::max(0.0, double(song.sourceEndUs - song.barsUs.back()));
    const double bar = double(song.barsUs.back() - song.barsUs.front()) / bars;
    const double room = f.limit == std::numeric_limits<int64_t>::max()
        ? std::numeric_limits<double>::max()
        : double(f.limit - f.start) * frameUs;
    int count = int(std::llround((double(length) * frameUs - head - tail) / bar));
    count = std::clamp(count, 2, 4 * bars);
    while (count > 2 && head + tail + count * bar > room + frameUs)
        --count;
    const std::vector<int> order = arrange(song.features, bars, count, variant);
    if (order.empty())
        return false;

    // Runs of bars that follow each other in the source become one piece.
    struct Run
    {
        int first, count;
    };
    std::vector<Run> runs;
    for (int b : order) {
        if (!runs.empty() && runs.back().first + runs.back().count == b)
            ++runs.back().count;
        else
            runs.push_back({b, 1});
    }
    const int64_t fade = std::max<int64_t>(2, std::llround(kFadeSeconds * 1e6 / frameUs));
    std::vector<ClipData> pieces;
    double at = 0.0; // exact µs from the remix's start
    int64_t frame = 0;
    for (size_t i = 0; i < runs.size(); ++i) {
        const Run& r = runs[i];
        double sourceUs = double(song.barsUs[r.first]);
        double span = double(song.barsUs[r.first + r.count]) - sourceUs;
        if (i == 0) {
            sourceUs -= head;
            span += head;
        }
        if (i + 1 == runs.size())
            span += tail;
        const int64_t endFrame = std::llround((at + span) / frameUs);
        ClipData c = f.song;
        // The pieces keep their ids from one arrangement to the next (the song's piece first).
        if (i > 0) {
            c.id = f.from + i < f.to ? f.track->clips[f.from + i].id : 0;
            if (c.id == 0 || c.id == f.song.id)
                c.id = data.allocateId();
        }
        c.start = f.start + frame;
        c.duration = std::max<int64_t>(1, endFrame - frame);
        // The cut is on a frame, the sound stays on the musical grid: the source starts as
        // much later (or earlier) as the frame does.
        c.sourceInUs = std::llround(sourceUs + (double(frame) * frameUs - at));
        c.sourceInUs = std::max<int64_t>(0, c.sourceInUs);
        RemixPart p;
        if (i == 0)
            p = song;
        p.group = song.group;
        p.unsure = song.unsure;
        p.variant = variant;
        p.firstBar = r.first;
        p.barCount = r.count;
        c.remix = p;
        // The song's own fades stay at its two ends.
        const ClipData& oldFirst = f.track->clips[f.from];
        const ClipData& oldLast = f.track->clips[f.to - 1];
        c.fadeInFrames = oldFirst.fadeInFrames;
        c.fadeInCurve = oldFirst.fadeInCurve;
        c.transitionIn = oldFirst.transitionIn;
        c.fadeOutFrames = oldLast.fadeOutFrames;
        c.fadeOutCurve = oldLast.fadeOutCurve;
        c.transitionOut = oldLast.transitionOut;
        if (i > 0) {
            c.fadeInFrames = 0;
            TransitionData t;
            t.type = QString::fromLatin1(audiotransitions::kCrossFadePlus3dB);
            t.duration = fade;
            c.transitionIn = t;
        }
        if (i + 1 < runs.size()) {
            c.fadeOutFrames = 0;
            c.transitionOut.reset();
        }
        pieces.push_back(std::move(c));
        frame = endFrame;
        at += span;
    }
    const std::vector<ClipData> before = f.track->clips;
    replace(f, std::move(pieces));
    return !(before == f.track->clips);
}

bool nextVersion(TimelineData& data, quint64 clipId)
{
    Found f;
    if (!find(data, clipId, f))
        return false;
    const quint64 song = f.song.id;
    // What it plays now, to find a version that sounds different (short songs may have none).
    auto sound = [&] {
        QVector<std::pair<int64_t, int64_t>> parts;
        for (quint64 id : remixClips(data, song)) {
            const ClipData* c = editops::clipById(data, id);
            parts.append({c->start, c->sourceInUs});
        }
        return parts;
    };
    const auto before = sound();
    for (int i = 1; i <= 8; ++i) {
        const int variant = (f.song.remix->variant + i) % 8;
        if (arrangeRemix(data, song, f.end - f.start, variant) && sound() != before)
            return true;
    }
    return false;
}

bool restoreRemix(TimelineData& data, quint64 clipId)
{
    Found f;
    if (!find(data, clipId, f) || !data.fps.isValid())
        return false;
    ClipData c = f.song;
    const ClipData& first = f.track->clips[f.from];
    const ClipData& last = f.track->clips[f.to - 1];
    c.fadeInFrames = first.fadeInFrames;
    c.fadeInCurve = first.fadeInCurve;
    c.transitionIn = first.transitionIn;
    c.fadeOutFrames = last.fadeOutFrames;
    c.fadeOutCurve = last.fadeOutCurve;
    c.transitionOut = last.transitionOut;
    c.start = f.start;
    c.sourceInUs = c.remix->sourceInUs;
    c.duration = std::llround(
        double(c.remix->sourceEndUs - c.remix->sourceInUs) / retime::frameUs(data.fps));
    c.duration = std::min(c.duration, f.limit - f.start);
    c.remix.reset();
    replace(f, {c});
    return true;
}

} // namespace kk::remix
