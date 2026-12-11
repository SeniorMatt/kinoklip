// SPDX-License-Identifier: GPL-3.0-or-later
// SilenceCut implementation, see SilenceCut.h.
#include "render/SilenceCut.h"

#include "core/EditOps.h"
#include "core/EffectRegistry.h"
#include "core/Retime.h"
#include "render/AudioMixer.h"
#include "media/AudioDecoder.h"

#include <algorithm>
#include <cmath>

namespace kk::silencecut {

namespace ops = editops;

namespace {

constexpr int kBlockSamples = int(media::AudioDecoder::kSampleRate * kBlockSec); // 480
constexpr int kBlocksPerRead = 50; ///< 0.5 s of audio per decoder call
constexpr float kFloorDb = -200.0f;

constexpr TrackType kTypes[] = {TrackType::Video, TrackType::Audio, TrackType::Subtitle};

bool sameRef(TrackRef a, TrackRef b)
{
    return a.type == b.type && a.index == b.index;
}

bool contains(const std::vector<TrackRef>& refs, TrackRef ref)
{
    return std::any_of(refs.begin(), refs.end(), [&](TrackRef r) { return sameRef(r, ref); });
}

/// Tracks of @p clipId and of every clip linked to it.
std::vector<TrackRef> groupTracks(const TimelineData& data, quint64 clipId)
{
    std::vector<TrackRef> out;
    QVector<quint64> ids = ops::linkedClips(data, clipId);
    ids.prepend(clipId);
    for (const quint64 id : std::as_const(ids)) {
        if (const auto loc = ops::findClip(data, id); loc && !contains(out, loc->track))
            out.push_back(loc->track);
    }
    return out;
}

/// Sets the fades next to a cut at @p frame on the audio tracks of the group: the clip ending
/// there fades out, the clip starting there fades in (only for the pieces of a clip that was cut
/// inside: @p leftOpen / @p rightOpen). With an audio transition chosen and both pieces there,
/// the cut gets that transition instead.
void fadeAt(TimelineData& data, const std::vector<TrackRef>& tracks, int64_t frame,
    const Params& params, bool leftOpen, bool rightOpen)
{
    const int fadeFrames = params.fadeFrames;
    if (fadeFrames <= 0)
        return;
    const EffectDescriptor* transition = !params.audioTransition.isEmpty() && leftOpen && rightOpen
        ? EffectRegistry::instance().find(params.audioTransition)
        : nullptr;
    if (transition && transition->category != EffectCategory::AudioTransition)
        transition = nullptr;
    for (const TrackRef ref : tracks) {
        if (ref.type != TrackType::Audio)
            continue;
        TrackData* track = data.track(ref);
        if (!track)
            continue;
        if (transition) {
            quint64 incoming = 0;
            for (const ClipData& c : track->clips) {
                if (c.start == frame)
                    incoming = c.id;
            }
            if (incoming) {
                const TransitionData made
                    = EffectRegistry::instance().createTransition(transition->id, fadeFrames);
                if (ops::placeTransition(data, incoming, true, made, true))
                    continue;
            }
        }
        track = data.track(ref);
        for (ClipData& c : track->clips) {
            if (leftOpen && c.end() == frame) {
                c.fadeOutFrames = std::max<int64_t>(
                    0, std::min<int64_t>(fadeFrames, c.duration - c.fadeInFrames));
            } else if (rightOpen && c.start == frame) {
                c.fadeInFrames = std::max<int64_t>(
                    0, std::min<int64_t>(fadeFrames, c.duration - c.fadeOutFrames));
            }
        }
    }
}

/// The source microseconds a clip shows, from the least to the greatest (a retime curve can
/// run back and forth, a reverse clip runs backwards).
std::pair<int64_t, int64_t> sourceRangeUs(const TimelineData& data, const ClipData& clip)
{
    // Local frames 0 .. duration (the end boundary too); between keys a curve is monotone.
    const retime::SourceRange shown = retime::shownSourceRange(clip, 0, clip.duration + 1, data.fps);
    const int64_t lo = shown.minUs;
    const int64_t hi = shown.maxUs;
    return {std::max<int64_t>(0, lo), std::max<int64_t>(0, hi)};
}

} // namespace

Levels analyse(const audionorm::Source& source, const std::atomic<bool>* cancel,
    const std::function<void(double)>& progress)
{
    Levels out;
    media::AudioDecoder decoder;
    if (source.path.isEmpty() || !decoder.open(source.path, &out.error, source.audioStream)) {
        if (out.error.isEmpty())
            out.error = QStringLiteral("no audio");
        return out;
    }
    decoder.setChannelMapping(source.attributes);
    const int64_t first = source.startUs * media::AudioDecoder::kSampleRate / 1'000'000;
    const int64_t last = source.endUs * media::AudioDecoder::kSampleRate / 1'000'000;
    const int64_t blocks = (std::max<int64_t>(0, last - first) + kBlockSamples - 1) / kBlockSamples;
    out.db.reserve(size_t(blocks));
    std::vector<float> buffer(size_t(kBlocksPerRead) * kBlockSamples * 2);
    for (int64_t b = 0; b < blocks; b += kBlocksPerRead) {
        if (cancel && cancel->load())
            return out;
        const int n = int(std::min<int64_t>(kBlocksPerRead, blocks - b));
        decoder.read(first + b * kBlockSamples, buffer.data(), n * kBlockSamples);
        for (int i = 0; i < n; ++i) {
            const float* p = buffer.data() + size_t(i) * kBlockSamples * 2;
            double sum = 0.0;
            for (int s = 0; s < kBlockSamples * 2; ++s)
                sum += double(p[s]) * double(p[s]);
            const double ms = sum / (kBlockSamples * 2);
            out.db.push_back(ms > 1e-20 ? float(10.0 * std::log10(ms)) : kFloorDb);
        }
        if (progress)
            progress(double(b + n) / double(std::max<int64_t>(1, blocks)));
    }
    out.valid = true;
    return out;
}

Levels analyseMix(const TimelineData& snapshot, quint64 clipId,
    std::shared_ptr<const MediaPathMap> media, const std::atomic<bool>* cancel,
    const std::function<void(double)>& progress)
{
    Levels out;
    out.timelineTime = true;
    const auto loc = ops::findClip(snapshot, clipId);
    if (!loc || !snapshot.fps.isValid()) {
        out.error = QStringLiteral("no audio");
        return out;
    }
    // A copy that holds the clip alone, on its own track, so only its mix is heard.
    TimelineData only = snapshot;
    const ClipData clip = snapshot.track(loc->track)->clips[size_t(loc->clipIndex)];
    only.videoTracks.clear();
    only.subtitleTracks.clear();
    TrackData track = *snapshot.track(loc->track);
    track.type = TrackType::Audio;
    track.muted = false;
    track.solo = false;
    track.clips = {clip};
    only.audioTracks = {track};
    const int64_t first = framesToSamples48k(clip.start, snapshot.fps);
    const int64_t last = framesToSamples48k(clip.end(), snapshot.fps);
    const int64_t total = std::max<int64_t>(0, last - first);
    constexpr int ch = AudioMixer::kChannels;
    AudioMixer mixer;
    mixer.setMediaPaths(std::move(media));
    std::vector<float> buffer(size_t(kBlocksPerRead) * kBlockSamples * ch);
    for (int64_t at = 0; at < total; at += kBlocksPerRead * kBlockSamples) {
        if (cancel && cancel->load())
            return out;
        const int frames = int(std::min<int64_t>(kBlocksPerRead * kBlockSamples, total - at));
        mixer.mix(only, first + at, frames, buffer.data());
        for (int i = 0; i < frames; i += kBlockSamples) {
            const int n = std::min(kBlockSamples, frames - i);
            const float* p = buffer.data() + size_t(i) * ch;
            double sum = 0.0;
            for (int s = 0; s < n * ch; ++s)
                sum += double(p[s]) * double(p[s]);
            const double ms = sum / (n * ch);
            out.db.push_back(ms > 1e-20 ? float(10.0 * std::log10(ms)) : kFloorDb);
        }
        if (progress)
            progress(double(at + frames) / double(std::max<int64_t>(1, total)));
    }
    out.valid = true;
    return out;
}

std::vector<std::pair<double, double>> findSilences(const Levels& levels, const Params& params)
{
    std::vector<std::pair<double, double>> out;
    if (!levels.valid)
        return out;
    const size_t n = levels.db.size();
    size_t i = 0;
    while (i < n) {
        if (levels.db[i] >= params.thresholdDb) {
            ++i;
            continue;
        }
        size_t j = i;
        while (j < n && levels.db[j] < params.thresholdDb)
            ++j;
        const double t0 = double(i) * kBlockSec;
        const double t1 = double(j) * kBlockSec;
        if (t1 - t0 + 1e-9 >= params.minSilenceSec) {
            const double a = t0 + (i > 0 ? params.padAfterSec : 0.0);
            const double b = t1 - (j < n ? params.padBeforeSec : 0.0);
            if (b > a)
                out.emplace_back(a, b);
        }
        i = j;
    }
    return out;
}

int64_t Plan::frames() const
{
    int64_t total = 0;
    for (const auto& cut : cuts)
        total += cut.second - cut.first;
    return total;
}

audionorm::Source sourceOf(const TimelineData& data, const QString& path, const ClipData& clip)
{
    audionorm::Source s;
    s.path = path;
    const auto [lo, hi] = sourceRangeUs(data, clip);
    s.startUs = lo;
    s.endUs = hi;
    s.attributes = clip.attributes;
    s.audioStream = clip.audioStream;
    return s;
}

Plan planClip(
    const TimelineData& data, quint64 clipId, const Levels& levels, const Params& params)
{
    Plan plan;
    plan.clip = clipId;
    const ClipData* clip = ops::clipById(data, clipId);
    if (!clip || (clip->kind != ClipKind::Media && clip->kind != ClipKind::Nested)) {
        plan.skipReason = QStringLiteral("not a media clip");
        return plan;
    }
    if (!levels.valid) {
        plan.skipReason = levels.error.isEmpty() ? QStringLiteral("no audio") : levels.error;
        return plan;
    }
    if (clip->kind == ClipKind::Nested && !levels.timelineTime) {
        plan.skipReason = QStringLiteral("no mix");
        return plan;
    }
    const double frameSec = 1.0 / data.fps.toDouble();
    const auto silences = findSilences(levels, params);
    if (levels.timelineTime) {
        // Blocks already follow the timeline: frames inside the silence only (round the start
        // up and the end down).
        for (const auto& [a, b] : silences) {
            const int64_t from = clip->start + int64_t(std::ceil(a / frameSec - 1e-6));
            const int64_t to
                = std::min(clip->end(), clip->start + int64_t(std::floor(b / frameSec + 1e-6)));
            if (to > from)
                plan.cuts.emplace_back(from, to);
        }
        return plan;
    }
    // Source time: a frame shows the source from sourceTimeUsAt(f) to sourceTimeUsAt(f + 1)
    // (several frames' worth when sped up, backwards when reversed); it is cut when all of that
    // lies inside one silence. At speed 1 this is the frames inside the silence.
    constexpr double kEps = 3e-6;
    const double baseUs = double(sourceRangeUs(data, *clip).first);
    int64_t runStart = -1;
    const auto flush = [&](int64_t endFrame) {
        if (runStart >= 0 && endFrame > runStart)
            plan.cuts.emplace_back(runStart, endFrame);
        runStart = -1;
    };
    int64_t previousUs = clip->sourceTimeUsAt(clip->start, data.fps);
    for (int64_t f = clip->start; f < clip->end(); ++f) {
        const int64_t nextUs = clip->sourceTimeUsAt(f + 1, data.fps);
        const double lo = (double(std::min(previousUs, nextUs)) - baseUs) / 1e6;
        const double hi = (double(std::max(previousUs, nextUs)) - baseUs) / 1e6;
        previousUs = nextUs;
        // The last silence that starts at or before lo.
        const auto it = std::upper_bound(silences.begin(), silences.end(), lo + kEps,
            [](double v, const std::pair<double, double>& s) { return v < s.first; });
        const bool silent = it != silences.begin() && hi <= std::prev(it)->second + kEps;
        if (silent) {
            if (runStart < 0)
                runStart = f;
        } else {
            flush(f);
        }
    }
    flush(clip->end());
    return plan;
}

int apply(TimelineData& data, const std::vector<Plan>& plans, const Params& params)
{
    struct Item
    {
        int64_t from, to;
        size_t plan;
        bool leftOpen, rightOpen; ///< the cut lies inside the clip at that side
    };
    std::vector<Item> items;
    std::vector<std::vector<TrackRef>> groups(plans.size());
    for (size_t p = 0; p < plans.size(); ++p) {
        const ClipData* clip = ops::clipById(data, plans[p].clip);
        if (!clip)
            continue;
        groups[p] = groupTracks(data, plans[p].clip);
        for (const auto& [a, b] : plans[p].cuts)
            items.push_back({a, b, p, a > clip->start, b < clip->end()});
    }
    // Right to left: a cut moves only what lies right of it, so the cuts still to come keep
    // their frames. The plans of one track are disjoint, so no cut touches another one's range.
    std::sort(items.begin(), items.end(),
        [](const Item& x, const Item& y) { return x.from != y.from ? x.from > y.from : x.to > y.to; });
    int made = 0;
    for (const Item& it : items) {
        // Tracks that belong to other plans' clips only are left alone.
        std::vector<TrackRef> others;
        for (size_t p = 0; p < groups.size(); ++p) {
            if (p == it.plan)
                continue;
            for (const TrackRef ref : groups[p]) {
                if (!contains(groups[it.plan], ref) && !contains(others, ref))
                    others.push_back(ref);
            }
        }
        const std::vector<TrackRef>& mine = groups[it.plan];
        const bool changed = ops::extractRange(data, it.from, it.to,
            [&](TrackRef ref, const TrackData& track) {
                if (contains(mine, ref))
                    return true;
                return track.syncLock && !contains(others, ref);
            });
        if (!changed)
            continue;
        ++made;
        fadeAt(data, mine, it.from, params, it.leftOpen, it.rightOpen);
    }
    return made;
}

Highlight highlightOf(const TimelineData& data, const std::vector<Plan>& plans)
{
    Highlight out;
    for (const Plan& plan : plans) {
        if (plan.cuts.empty())
            continue;
        QVector<quint64> ids = ops::linkedClips(data, plan.clip);
        if (!ids.contains(plan.clip))
            ids.prepend(plan.clip);
        for (const quint64 id : std::as_const(ids)) {
            auto& list = out[id];
            list.insert(list.end(), plan.cuts.begin(), plan.cuts.end());
        }
    }
    return out;
}

double seconds(const std::vector<Plan>& plans, Rational fps)
{
    int64_t frames = 0;
    for (const Plan& p : plans)
        frames += p.frames();
    return fps.isValid() ? double(frames) / fps.toDouble() : 0.0;
}

int count(const std::vector<Plan>& plans)
{
    int n = 0;
    for (const Plan& p : plans)
        n += int(p.cuts.size());
    return n;
}

} // namespace kk::silencecut
