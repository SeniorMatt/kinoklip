// SPDX-License-Identifier: GPL-3.0-or-later
// SilenceCut implementation, see SilenceCut.h.
#include "render/SilenceCut.h"

#include "core/EditOps.h"
#include "core/EffectRegistry.h"
#include "core/Retime.h"
#include "render/AudioMixer.h"
#include "core/Serialization.h"
#include "media/AudioDecoder.h"

#include <QCryptographicHash>
#include <QJsonDocument>
#include <QThread>

#include <algorithm>
#include <cmath>
#include <list>
#include <mutex>
#include <QDateTime>
#include <QFileInfo>

#include <map>
#include <optional>
#include <thread>
#include <tuple>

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

/// Measured levels by what they were measured from (settings independent), in blocks of source
/// time, so a clip that was moved, split, trimmed or retimed finds them again (issue 50).
class LevelCache
{
public:
    /// The blocks [first, end) of @p key: what is known is copied, what is missing comes from
    /// @p measure(from, to) and is kept. An empty result of @p measure (cancelled) gives an
    /// empty result.
    std::vector<float> get(const QByteArray& key, int64_t first, int64_t end,
        const std::function<std::vector<float>(int64_t, int64_t)>& measure)
    {
        std::vector<float> out(size_t(std::max<int64_t>(0, end - first)), kFloorDb);
        for (const auto& [from, to] : copy(key, first, end, &out)) {
            const std::vector<float> made = measure(from, to);
            if (int64_t(made.size()) != to - from)
                return {};
            std::copy(made.begin(), made.end(), out.begin() + (from - first));
            put(key, from, made);
        }
        return out;
    }
    /// The blocks [first, end) when all of them are known.
    std::optional<std::vector<float>> known(const QByteArray& key, int64_t first, int64_t end)
    {
        std::vector<float> out(size_t(std::max<int64_t>(0, end - first)), kFloorDb);
        if (!copy(key, first, end, &out).empty())
            return std::nullopt;
        return out;
    }
    void clear()
    {
        const std::lock_guard lock(m_mutex);
        m_entries.clear();
    }

private:
    struct Entry
    {
        QByteArray key;
        std::map<int64_t, std::vector<float>> parts; ///< first block -> levels; no overlaps
    };
    static constexpr size_t kMaxEntries = 48;

    /// Copies the known blocks into @p out and returns the gaps.
    std::vector<std::pair<int64_t, int64_t>> copy(
        const QByteArray& key, int64_t first, int64_t end, std::vector<float>* out)
    {
        std::vector<std::pair<int64_t, int64_t>> gaps;
        const std::lock_guard lock(m_mutex);
        int64_t at = first;
        for (auto it = m_entries.begin(); it != m_entries.end(); ++it) {
            if (it->key != key)
                continue;
            m_entries.splice(m_entries.begin(), m_entries, it);
            for (const auto& [from, levels] : m_entries.front().parts) {
                const int64_t a = std::max(at, from);
                const int64_t b = std::min(end, from + int64_t(levels.size()));
                if (b <= a)
                    continue;
                if (a > at)
                    gaps.emplace_back(at, a);
                std::copy(levels.begin() + (a - from), levels.begin() + (b - from),
                    out->begin() + (a - first));
                at = b;
            }
            break;
        }
        if (at < end)
            gaps.emplace_back(at, end);
        return gaps;
    }
    /// Adds a part that was missing, joining it with its neighbours.
    void put(const QByteArray& key, int64_t first, const std::vector<float>& levels)
    {
        const std::lock_guard lock(m_mutex);
        auto it = std::find_if(m_entries.begin(), m_entries.end(),
            [&](const Entry& e) { return e.key == key; });
        if (it == m_entries.end()) {
            m_entries.push_front({key, {}});
            if (m_entries.size() > kMaxEntries)
                m_entries.pop_back();
            it = m_entries.begin();
        }
        int64_t from = first;
        std::vector<float> merged = levels;
        auto& parts = it->parts;
        for (auto p = parts.begin(); p != parts.end();) {
            const int64_t a = p->first;
            const int64_t b = a + int64_t(p->second.size());
            const int64_t end = from + int64_t(merged.size());
            if (b < from || a > end) {
                ++p;
                continue;
            }
            if (a < from) {
                merged.insert(merged.begin(), p->second.begin(), p->second.begin() + (from - a));
                from = a;
            }
            if (b > end)
                merged.insert(merged.end(), p->second.end() - (b - end), p->second.end());
            p = parts.erase(p);
        }
        parts.emplace(from, std::move(merged));
    }

    std::mutex m_mutex;
    std::list<Entry> m_entries; ///< most recently used first
};
LevelCache& levelCache()
{
    static LevelCache cache;
    return cache;
}

/// The timeline that holds only compound clip @p clipId of @p snapshot, moved to frame 0, on one
/// audio track (so only its mix is heard and where it sits does not matter); empty when the
/// clip does not exist.
std::optional<TimelineData> soloTimeline(const TimelineData& snapshot, quint64 clipId)
{
    const auto loc = ops::findClip(snapshot, clipId);
    if (!loc || !snapshot.fps.isValid())
        return std::nullopt;
    TimelineData only = snapshot;
    ClipData clip = snapshot.track(loc->track)->clips[size_t(loc->clipIndex)];
    only.videoTracks.clear();
    only.subtitleTracks.clear();
    TrackData track = *snapshot.track(loc->track);
    track.type = TrackType::Audio;
    track.muted = false;
    track.solo = false;
    track.mix.vca = 0; // a muted or lowered VCA group must not hide the clip's own sound
    clip.start = 0;
    clip.id = 1;
    clip.linkGroup = 0;
    track.clips = {clip};
    only.audioTracks = {track};
    return only;
}

/// What the levels of the solo timeline depend on: the timeline itself, every nested timeline
/// of the snapshot and the media paths.
QByteArray mixKey(const TimelineData& only, const std::shared_ptr<const MediaPathMap>& media)
{
    QCryptographicHash hash(QCryptographicHash::Sha1);
    hash.addData(QJsonDocument(serialization::timelineToJson(only)).toJson(QJsonDocument::Compact));
    if (only.nested.map) {
        QList<quint64> uids = only.nested.map->keys();
        std::sort(uids.begin(), uids.end());
        for (const quint64 uid : std::as_const(uids)) {
            hash.addData(QByteArray::number(uid));
            if (const auto& tl = only.nested.map->value(uid))
                hash.addData(QJsonDocument(serialization::timelineToJson(*tl)).toJson(QJsonDocument::Compact));
        }
    }
    if (media) {
        QStringList keys = media->keys();
        keys.sort();
        for (const QString& k : std::as_const(keys))
            hash.addData((k + QLatin1Char('=') + media->value(k) + QLatin1Char(';')).toUtf8());
    }
    return hash.result();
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

constexpr double kBlockUs = kBlockSec * 1e6;

/// The blocks of the source [first, end) that cover [startUs, endUs).
std::pair<int64_t, int64_t> blocksOf(int64_t startUs, int64_t endUs)
{
    const auto first = int64_t(std::floor(double(startUs) / kBlockUs + 1e-6));
    return {first, std::max(first, int64_t(std::ceil(double(endUs) / kBlockUs - 1e-6)))};
}

/// The file (as it is now), stream and channel routing the levels of a media clip come from.
QByteArray mediaKey(const audionorm::Source& source)
{
    const QFileInfo file(source.path);
    return QStringLiteral("media|%1|%2|%3|%4|")
               .arg(source.path)
               .arg(file.size())
               .arg(file.lastModified().toMSecsSinceEpoch())
               .arg(source.audioStream)
               .toUtf8()
        + QJsonDocument(serialization::attributesToJson(source.attributes))
              .toJson(QJsonDocument::Compact);
}

/// What to mix for a compound clip and where its levels are kept. A clip without fades,
/// transitions, effects or audio keyframes is mixed at normal speed, in its own source time,
/// so a piece of it (split, trimmed) or a change of speed needs nothing new.
struct MixPlan
{
    TimelineData timeline; ///< the clip alone, at frame 0
    QByteArray key;
    bool sourceTime = false; ///< the blocks are the clip's source time
    bool retimed = false; ///< ... and its speed is mapped onto them by planClip()
    int64_t first = 0, end = 0; ///< the blocks the clip shows
};

std::optional<MixPlan> mixPlan(const TimelineData& snapshot, quint64 clipId,
    const std::shared_ptr<const MediaPathMap>& media)
{
    auto only = soloTimeline(snapshot, clipId);
    if (!only)
        return std::nullopt;
    MixPlan plan;
    ClipData& clip = only->audioTracks[0].clips[0];
    plan.sourceTime = !clip.audio.isAnimated() && clip.effects.isEmpty() && !clip.transitionIn && !clip.transitionOut
        && clip.fadeInFrames == 0 && clip.fadeOutFrames == 0 && !clip.audioMapping && !clip.loop;
    if (plan.sourceTime) {
        plan.retimed = retime::isRetimed(clip);
        const auto [lo, hi] = sourceRangeUs(snapshot, clip);
        if (plan.retimed) {
            std::tie(plan.first, plan.end) = blocksOf(lo, hi);
        } else {
            plan.first = std::llround(double(clip.sourceInUs) / kBlockUs);
            plan.end = plan.first
                + (framesToSamples48k(clip.duration, snapshot.fps) + kBlockSamples - 1) / kBlockSamples;
        }
        // The same content however the clip is placed, cut and retimed.
        clip.sourceInUs = 0;
        clip.duration = 1;
        clip.speed = 1.0;
        clip.retime = {};
        clip.pitchCorrection = true;
        clip.markers.clear();
        clip.name.clear();
        clip.label = {};
        clip.presetIds.clear();
        clip.presetLinks = {};
    } else {
        plan.end = (framesToSamples48k(clip.end(), snapshot.fps) + kBlockSamples - 1) / kBlockSamples;
    }
    plan.key = (plan.sourceTime ? "nested|" : "clip|") + mixKey(*only, media);
    plan.timeline = std::move(*only);
    return plan;
}

/// Mixes the blocks [first, end) of the solo timeline, in pieces of 30 s on several threads;
/// empty when cancelled.
std::vector<float> mixBlocks(TimelineData only, int64_t first, int64_t end,
    const std::shared_ptr<const MediaPathMap>& media, const std::atomic<bool>* cancel,
    const std::function<void(double)>& progress)
{
    constexpr int ch = AudioMixer::kChannels;
    constexpr int64_t kChunk = 60 * 48000 / 2; // 30 s, a whole number of blocks
    constexpr int64_t kPreRoll = 48000 / 2; // the filters and decoders settle before a piece
    static_assert(kChunk % kBlockSamples == 0 && kPreRoll % kBlockSamples == 0);
    const int64_t start = first * kBlockSamples;
    const int64_t total = end * kBlockSamples;
    ClipData& clip = only.audioTracks[0].clips[0];
    // Long enough for the last block asked for.
    clip.duration = std::max<int64_t>(clip.duration,
        int64_t(std::ceil(double(total) / 48000.0 * only.fps.toDouble())));
    const int64_t clipEnd = framesToSamples48k(clip.end(), only.fps);
    std::vector<float> db(size_t(std::max<int64_t>(0, end - first)), kFloorDb);
    const int64_t chunks = (total - start + kChunk - 1) / kChunk;
    std::atomic<int64_t> nextChunk {0};
    std::atomic<int64_t> done {0};
    const auto worker = [&] {
        AudioMixer mixer;
        mixer.setMediaPaths(media);
        std::vector<float> buffer(size_t(kBlocksPerRead) * kBlockSamples * ch);
        for (;;) {
            const int64_t c = nextChunk.fetch_add(1);
            if (c >= chunks)
                return;
            const int64_t from = start + c * kChunk;
            const int64_t to = std::min({total, clipEnd, from + kChunk});
            const int64_t pre = std::min(from, kPreRoll);
            for (int64_t at = from - pre; at < to; at += kBlocksPerRead * kBlockSamples) {
                if (cancel && cancel->load())
                    return;
                const int frames = int(std::min<int64_t>(kBlocksPerRead * kBlockSamples, to - at));
                mixer.mix(only, at, frames, buffer.data());
                if (at < from) {
                    continue; // pre-roll: heard, not measured
                }
                for (int i = 0; i < frames; i += kBlockSamples) {
                    const int n = std::min(kBlockSamples, frames - i);
                    const float* p = buffer.data() + size_t(i) * ch;
                    double sum = 0.0;
                    for (int s = 0; s < n * ch; ++s)
                        sum += double(p[s]) * double(p[s]);
                    const double ms = sum / (n * ch);
                    db[size_t((at + i - start) / kBlockSamples)]
                        = ms > 1e-20 ? float(10.0 * std::log10(ms)) : kFloorDb;
                }
                const int64_t d = done.fetch_add(frames) + frames;
                if (progress)
                    progress(double(d) / double(std::max<int64_t>(1, total - start)));
            }
        }
    };
    const int threads = int(std::min<int64_t>(chunks, std::clamp(QThread::idealThreadCount(), 1, 6)));
    if (threads <= 1) {
        worker();
    } else {
        std::vector<std::thread> pool;
        for (int t = 1; t < threads; ++t)
            pool.emplace_back(worker);
        worker();
        for (std::thread& t : pool)
            t.join();
    }
    if (cancel && cancel->load())
        return {};
    return db;
}

Levels mixLevels(const MixPlan& plan, std::vector<float> db)
{
    Levels out;
    out.timelineTime = !plan.retimed;
    if (plan.retimed)
        out.originUs = int64_t(double(plan.first) * kBlockUs);
    out.db = std::move(db);
    out.valid = true;
    return out;
}

} // namespace

Levels analyse(const audionorm::Source& source, const std::atomic<bool>* cancel,
    const std::function<void(double)>& progress)
{
    if (std::optional<Levels> cached = cachedLevels(source)) {
        if (progress)
            progress(1.0);
        return *cached;
    }
    Levels out;
    media::AudioDecoder decoder;
    if (source.path.isEmpty() || !decoder.open(source.path, &out.error, source.audioStream)) {
        if (out.error.isEmpty())
            out.error = QStringLiteral("no audio");
        return out;
    }
    decoder.setChannelMapping(source.attributes);
    const auto [firstBlock, endBlock] = blocksOf(source.startUs, source.endUs);
    std::vector<float> buffer(size_t(kBlocksPerRead) * kBlockSamples * 2);
    int64_t done = 0;
    const auto measure = [&](int64_t from, int64_t to) {
        std::vector<float> db;
        db.reserve(size_t(to - from));
        for (int64_t b = from; b < to; b += kBlocksPerRead) {
            if (cancel && cancel->load())
                return std::vector<float>();
            const int n = int(std::min<int64_t>(kBlocksPerRead, to - b));
            decoder.read(b * kBlockSamples, buffer.data(), n * kBlockSamples);
            for (int i = 0; i < n; ++i) {
                const float* p = buffer.data() + size_t(i) * kBlockSamples * 2;
                double sum = 0.0;
                for (int s = 0; s < kBlockSamples * 2; ++s)
                    sum += double(p[s]) * double(p[s]);
                const double ms = sum / (kBlockSamples * 2);
                db.push_back(ms > 1e-20 ? float(10.0 * std::log10(ms)) : kFloorDb);
            }
            done += n;
            if (progress)
                progress(double(done) / double(std::max<int64_t>(1, endBlock - firstBlock)));
        }
        return db;
    };
    out.db = levelCache().get(mediaKey(source), firstBlock, endBlock, measure);
    if (cancel && cancel->load())
        return out;
    out.originUs = int64_t(double(firstBlock) * kBlockUs);
    out.valid = true;
    return out;
}

std::optional<Levels> cachedLevels(const audionorm::Source& source)
{
    if (source.path.isEmpty())
        return std::nullopt;
    const auto [first, end] = blocksOf(source.startUs, source.endUs);
    std::optional<std::vector<float>> db = levelCache().known(mediaKey(source), first, end);
    if (!db)
        return std::nullopt;
    Levels out;
    out.originUs = int64_t(double(first) * kBlockUs);
    out.db = std::move(*db);
    out.valid = true;
    return out;
}

QByteArray mixSignature(const TimelineData& snapshot, quint64 clipId,
    const std::shared_ptr<const MediaPathMap>& media)
{
    const auto plan = mixPlan(snapshot, clipId, media);
    if (!plan)
        return QByteArray();
    // The clip as it is now: what a running analysis was started for.
    const auto only = soloTimeline(snapshot, clipId);
    return plan->key + mixKey(*only, media);
}

bool mixIsCached(const TimelineData& snapshot, quint64 clipId,
    const std::shared_ptr<const MediaPathMap>& media)
{
    const auto plan = mixPlan(snapshot, clipId, media);
    return plan && levelCache().known(plan->key, plan->first, plan->end).has_value();
}

void clearLevelCache()
{
    levelCache().clear();
}

Levels analyseMix(const TimelineData& snapshot, quint64 clipId,
    std::shared_ptr<const MediaPathMap> media, const std::atomic<bool>* cancel,
    const std::function<void(double)>& progress)
{
    Levels out;
    out.timelineTime = true;
    const auto plan = mixPlan(snapshot, clipId, media);
    if (!plan) {
        out.error = QStringLiteral("no audio");
        return out;
    }
    bool mixed = false;
    std::vector<float> db = levelCache().get(
        plan->key, plan->first, plan->end, [&](int64_t from, int64_t to) {
            mixed = true;
            return mixBlocks(plan->timeline, from, to, media, cancel, progress);
        });
    if (cancel && cancel->load())
        return out;
    if (!mixed && progress)
        progress(1.0);
    return mixLevels(*plan, std::move(db));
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
        const double t0 = double(i) * levels.blockSec;
        const double t1 = double(j) * levels.blockSec;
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
    if (clip->kind == ClipKind::Nested && !levels.timelineTime && levels.originUs < 0) {
        plan.skipReason = QStringLiteral("no mix");
        return plan;
    }
    if (!levels.timelineTime && levels.originUs >= 0) {
        // The levels may cover more than the clip shows now (it was cut or retimed after the
        // analysis): plan from the part it shows, as a fresh analysis would.
        const auto [lo, hi] = sourceRangeUs(data, *clip);
        const auto [from, to] = blocksOf(lo, hi);
        const auto total = int64_t(levels.db.size());
        const int64_t first = std::clamp<int64_t>(
            from - int64_t(std::llround(double(levels.originUs) / kBlockUs)), 0, total);
        const int64_t count = std::clamp<int64_t>(to - from, 0, total - first);
        if (first > 0 || count < total) {
            Levels part = levels;
            part.originUs = int64_t(double(from) * kBlockUs);
            part.db.assign(levels.db.begin() + first, levels.db.begin() + first + count);
            return planClip(data, clipId, part, params);
        }
    }
    const double frameSec = 1.0 / data.fps.toDouble();
    const bool retimed = !levels.timelineTime && retime::isRetimed(*clip);
    if (retimed && !params.useSourceSpeed) {
        // Timeline time: one level per timeline frame, the loudest block of the source audio
        // the frame shows; the minimum length and the padding then count timeline seconds.
        Levels perFrame;
        perFrame.valid = true;
        perFrame.timelineTime = true;
        perFrame.blockSec = frameSec;
        perFrame.db.reserve(size_t(clip->duration));
        const double baseUs = levels.originUs >= 0 ? double(levels.originUs)
                                              : double(sourceRangeUs(data, *clip).first);
        const int64_t blocks = int64_t(levels.db.size());
        int64_t previousUs = clip->sourceTimeUsAt(clip->start, data.fps);
        for (int64_t f = clip->start; f < clip->end(); ++f) {
            const int64_t nextUs = clip->sourceTimeUsAt(f + 1, data.fps);
            const double lo = (double(std::min(previousUs, nextUs)) - baseUs) / 1e6 / kBlockSec;
            const double hi = (double(std::max(previousUs, nextUs)) - baseUs) / 1e6 / kBlockSec;
            previousUs = nextUs;
            const int64_t first = std::clamp<int64_t>(int64_t(std::floor(lo + 1e-6)), 0, blocks - 1);
            const int64_t last
                = std::clamp<int64_t>(int64_t(std::ceil(hi - 1e-6)) - 1, first, blocks - 1);
            float loudest = kFloorDb;
            for (int64_t b = first; b <= last && blocks > 0; ++b)
                loudest = std::max(loudest, levels.db[size_t(b)]);
            perFrame.db.push_back(loudest);
        }
        return planClip(data, clipId, perFrame, params);
    }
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
    const double baseUs = levels.originUs >= 0 ? double(levels.originUs)
                                              : double(sourceRangeUs(data, *clip).first);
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
