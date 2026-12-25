// SPDX-License-Identifier: GPL-3.0-or-later
// RenderCacheKeys — chunk grid, edit hash per chunk, Smart / User selection, cache view.
#include "render/RenderCacheKeys.h"

#include "core/GradeGroups.h"
#include "core/CompOps.h"
#include "core/MediaItem.h"
#include "core/NodeRegistry.h"
#include "core/ParamKeys.h"
#include "aiframes/FrameService.h"
#include "core/Retime.h"
#include "core/Serialization.h"
#include "magicmask/MagicMaskStore.h"
#include "removal/FillStore.h"
#include "core/VideoEffectKeys.h"

#include "plugins/OfxRegistry.h"
#include "plugins/PluginRegistry.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSet>

#include <algorithm>
#include <cmath>
#include <unordered_map>

namespace kk {

namespace {

/// Nested timelines deeper than this are not followed (the renderer stops at 16 as well).
constexpr int kMaxNestingDepth = 16;

/// Clip JSON keys that cannot change the clip's pictures (left out of the hash so renaming
/// or recolouring a clip keeps its cache).
const char* const kIgnoredClipKeys[]
    = {"id", "name", "label", "markers", "audio", "linkGroup", "cacheOutput", "presetIds",
        "presetLinks"};

QByteArray canonicalJson(const QJsonObject& o)
{
    // QJsonObject keeps keys sorted, so the compact form is canonical.
    return QJsonDocument(o).toJson(QJsonDocument::Compact);
}

/// Longest transition on @p track (frames): how far a clip's data reaches beyond its edges.
int64_t transitionMargin(const TrackData& track)
{
    int64_t m = 0;
    for (const ClipData& c : track.clips) {
        if (c.transitionIn)
            m = std::max(m, c.transitionIn->duration);
        if (c.transitionOut)
            m = std::max(m, c.transitionOut->duration);
    }
    return m;
}

/// Reasons of @p clip that do not depend on the chunk; @p json = clipToJson(clip).
unsigned staticClipReasons(const ClipData& clip, const QJsonObject& json)
{
    unsigned r = 0;
    if (clip.kind == ClipKind::Nested)
        r |= CacheNested;
    if (retime::isRetimed(clip)) // speed change, reverse, freeze or a retime curve
        r |= CacheRetime;
    // Masks live in the clip JSON (masks branch); a non-empty "masks" value counts as an
    // effect. Looking at the JSON keeps this file independent of that field.
    const QJsonValue masks = json.value(QLatin1String("masks"));
    const bool hasMasks = masks.isArray() ? !masks.toArray().isEmpty() : !masks.isUndefined();
    if (hasMasks
        || std::any_of(clip.effects.begin(), clip.effects.end(),
            [](const EffectInstance& e) { return e.enabled; }))
        r |= CacheEffects;
    // A composition (Compositing page) costs like effects: Smart mode caches it.
    if (clip.composition && !compops::isPassThrough(*clip.composition))
        r |= CacheEffects;
    // So does a Color page grade.
    if (!clip.grade.isEmpty() || clip.group != 0)
        r |= CacheEffects;
    // And a stabilized clip (its keys include the camera path through the clip JSON).
    if (stabilize::isActive(clip.stabilization))
        r |= CacheEffects;
    // Lens Correction > Distortion is an effect too.
    const auto lensValue = clip.transform.values.constFind(keys::LensDistortion);
    if (lensValue != clip.transform.values.cend()
        && (lensValue->isAnimated() || clip.transform.value(keys::LensDistortion, 0) != 0.0))
        r |= CacheEffects;
    if (clip.attributes.superScale != 0) // an AI model enlarges it (spec 383)
        r |= CacheEffects;
    if (clip.cacheOutput)
        r |= CacheUserClip;
    return r;
}

/// CacheTransition if a transition of @p clip may be visible in [start, end).
unsigned transitionReason(const ClipData& clip, int64_t start, int64_t end)
{
    // A transition window lies within one duration of the cut on either side (whatever the
    // alignment), so this test is a superset of the exact window.
    auto near = [start, end](int64_t cut, int64_t d) { return cut - d < end && cut + d > start; };
    if ((clip.transitionIn && near(clip.start, clip.transitionIn->duration))
        || (clip.transitionOut && near(clip.end(), clip.transitionOut->duration)))
        return CacheTransition;
    return 0;
}

/// Adds the identity (path, size, modification time) of every LUT file of @p grade.
void addGradeLuts(QCryptographicHash& h, const ClipGrade& grade)
{
    for (const GradeNode& n : grade.nodes) {
        // A Magic Mask's pictures are not in the grade; the store's generation (bumped by every
        // new picture) stands for them, so frames cached before the mask was made are redrawn.
        if (n.magic.active())
            h.addData(QByteArrayLiteral("magic:") + QByteArray::number(n.magic.id) + ':'
                + QByteArray::number(magicmask::MagicMaskStore::instance().generation()));
        if (n.lutPath.isEmpty())
            continue;
        const QFileInfo info(n.lutPath);
        h.addData(QByteArrayLiteral("lut:") + n.lutPath.toUtf8() + ':'
            + QByteArray::number(info.size()) + ':'
            + QByteArray::number(info.lastModified().toMSecsSinceEpoch()));
    }
}

/// Adds the identity (path, size, modification time) of the input LUT of @p attributes.
void addInputLut(QCryptographicHash& h, const ClipAttributes& attributes)
{
    if (!attributes.inputColorSpace.isEmpty())
        h.addData(QByteArrayLiteral("inputspace:") + attributes.inputColorSpace.toUtf8());
    if (!attributes.hasInputLut())
        return;
    const QFileInfo info(attributes.inputLut);
    h.addData(QByteArrayLiteral("inputlut:") + attributes.inputLut.toUtf8() + ':'
        + QByteArray::number(info.size()) + ':'
        + QByteArray::number(info.lastModified().toMSecsSinceEpoch()));
}

/// True if every frame of @p clip looks the same whatever the clip's length is.
bool lengthDoesNotMatter(const ClipData& clip)
{
    return (clip.kind == ClipKind::Media || clip.kind == ClipKind::Solid) && !clip.transitionOut
        && clip.fadeOutFrames == 0 && !clip.composition && !retime::isRetimed(clip)
        && !stabilize::isActive(clip.stabilization) && clip.masks.isEmpty()
        && !clip.transform.staticValue(keys::DynamicZoom).toBool()
        && std::none_of(clip.effects.begin(), clip.effects.end(),
            [](const EffectInstance& e) { return e.enabled; });
}

/// Hash of the picture-relevant part of one clip (cached per clip within one computation).
class ClipHasher
{
public:
    ClipHasher(const TimelineData& root, const MediaKeyMap& mediaKeys)
        : m_root(root)
        , m_mediaKeys(mediaKeys)
    { }

    /// Picture-relevant hash of @p clip (20 bytes). @p lengthFree: see CacheKeyOptions.
    const QByteArray& hash(const ClipData& clip, bool lengthFree = false)
    {
        m_lengthFree = lengthFree; // fixed per clip within one computation
        return entry(clip).hash;
    }
    /// Reasons that do not depend on the chunk range (effects, masks, nested, retime, user).
    unsigned staticReasons(const ClipData& clip) { return entry(clip).reasons; }

private:
    struct Entry
    {
        QByteArray hash;
        unsigned reasons = 0;
    };

    const Entry& entry(const ClipData& clip)
    {
        auto it = m_clips.find(&clip);
        if (it != m_clips.end())
            return it->second;
        QCryptographicHash h(QCryptographicHash::Sha1);
        QJsonObject json = serialization::clipToJson(clip);
        Entry e;
        e.reasons = staticClipReasons(clip, json);
        for (const char* key : kIgnoredClipKeys)
            json.remove(QLatin1String(key));
        if (m_lengthFree && lengthDoesNotMatter(clip))
            json.remove(QLatin1String("duration"));
        if (clip.composition) {
            // Only what changes the picture: node names, positions, notes and the node
            // editor's view do not invalidate the cache. MediaIns reading other media pool
            // items add those items' keys.
            json[QLatin1String("composition")]
                = serialization::compositionToJson(*clip.composition, true);
            for (const CompNode& n : clip.composition->nodes) {
                // Magic Mask and Object Removal nodes draw pictures kept outside the project.
                if (n.type == nodetypes::MagicMask
                    || n.type == nodetypes::EffectPrefix + QLatin1String(fxid::ObjectRemoval))
                    h.addData(QByteArrayLiteral("comp-ai:")
                        + QByteArray::number(removal::FillStore::instance().generation()) + ':'
                        + QByteArray::number(
                            magicmask::MagicMaskStore::instance().generation()));
                if (!n.mediaId.isEmpty())
                    h.addData(m_mediaKeys.value(n.mediaId, QByteArrayLiteral("unknown-media")));
            }
        }
        // Loader nodes (spec 128) read files the project does not list: their size and time count.
        for (const std::optional<Composition>* comp :
            {&clip.composition, clip.transitionIn ? &clip.transitionIn->composition : nullptr,
                clip.transitionOut ? &clip.transitionOut->composition : nullptr}) {
            if (!comp || !*comp)
                continue;
            for (const CompNode& n : (*comp)->nodes) {
                if (n.type != nodetypes::Loader && n.type != nodetypes::Model3D)
                    continue;
                const QFileInfo info(n.params
                        .staticValue(n.type == nodetypes::Loader ? nodekeys::LoaderPath
                                                                 : nodekeys::ModelPath)
                        .toString());
                h.addData(QByteArrayLiteral("loader:"));
                h.addData(QByteArray::number(info.size()) + '@'
                    + QByteArray::number(info.lastModified().toMSecsSinceEpoch()));
            }
        }
        h.addData(canonicalJson(json));
        addGradeLuts(h, clip.grade); // the grade JSON names its LUTs; their content counts too
        // Object Removal's AI fill and the Magic Mask it removes are pictures kept outside the
        // project (spec 354).
        if (std::any_of(clip.effects.begin(), clip.effects.end(), [](const EffectInstance& e) {
                return e.type == QLatin1String(fxid::ObjectRemoval);
            }))
            h.addData(QByteArrayLiteral("fill:")
                + QByteArray::number(removal::FillStore::instance().generation()) + ':'
                + QByteArray::number(magicmask::MagicMaskStore::instance().generation()));
        ClipGrade joined;
        if (&gradegroups::renderGrade(m_root, clip, joined) == &joined) {
            h.addData(canonicalJson(serialization::gradeToJson(joined))); // the group's grades
            addGradeLuts(h, joined);
        }
        addInputLut(h, clip.attributes); // the same for the media's input LUT
        // A retimed clip looks different once the Speed Warp model is there (spec 383).
        if (retime::isRetimed(clip)
            && aiframes::FrameService::instance().available(aiframes::FrameModel::SpeedWarp))
            h.addData(QByteArrayLiteral("speedwarp-model"));
        if (clip.attributes.superScale != 0
            && aiframes::FrameService::instance().available(aiframes::FrameModel::SuperScale))
            h.addData(QByteArrayLiteral("superscale-model"));
        if (clip.kind == ClipKind::Media) {
            h.addData(m_mediaKeys.value(clip.mediaId, QByteArrayLiteral("unknown-media")));
        } else if (clip.kind == ClipKind::Nested) {
            QSet<quint64> seen;
            addNested(h, clip.nestedUid, 0, seen);
        }
        e.hash = h.result();
        return m_clips.emplace(&clip, std::move(e)).first->second;
    }

    /// Adds the JSON of nested timeline @p uid, its media keys and everything it reaches.
    void addNested(QCryptographicHash& h, quint64 uid, int depth, QSet<quint64>& seen)
    {
        h.addData(QByteArrayLiteral("nested:"));
        h.addData(QByteArray::number(qulonglong(uid)));
        const TimelineData* n = m_root.nested.find(uid);
        if (!n || depth >= kMaxNestingDepth || seen.contains(uid)) {
            h.addData(QByteArrayLiteral(":missing"));
            return;
        }
        seen.insert(uid);
        h.addData(canonicalJson(serialization::timelineToJson(*n)));
        for (const TrackData& t : n->videoTracks) {
            for (const ClipData& c : t.clips) {
                if (c.kind == ClipKind::Media)
                    h.addData(m_mediaKeys.value(c.mediaId, QByteArrayLiteral("unknown-media")));
                else if (c.kind == ClipKind::Nested)
                    addNested(h, c.nestedUid, depth + 1, seen);
            }
        }
    }

    const TimelineData& m_root;
    const MediaKeyMap& m_mediaKeys;
    std::unordered_map<const ClipData*, Entry> m_clips;
    bool m_lengthFree = false;
};

bool wantedIn(const CacheKeyOptions& o, unsigned reasons)
{
    switch (o.mode) {
    case RenderCacheMode::None:
        return false;
    case RenderCacheMode::Smart:
        return reasons != 0; // every heavy reason, and clips the user marked as well
    case RenderCacheMode::User:
        return (reasons & CacheUserClip) != 0
            || (o.userTransitions && (reasons & CacheTransition) != 0)
            || (o.userComposites && (reasons & CacheComposite) != 0);
    }
    return false;
}

} // namespace

MediaKeyMap makeMediaKeys(const MediaPoolState& pool)
{
    MediaKeyMap keys;
    keys.reserve(pool.items.size());
    for (const MediaItem& item : pool.items) {
        if (item.isTimeline())
            continue;
        const QString path = QFileInfo(item.path).absoluteFilePath();
        const SourceFingerprint f = SourceFingerprint::of(path);
        QByteArray k = f.isValid() ? QByteArrayLiteral("file:") : QByteArrayLiteral("offline:");
        k += path.toUtf8();
        if (f.isValid()) {
            k += ':' + QByteArray::number(f.size) + ':' + QByteArray::number(f.mtimeMs);
        }
        keys.insert(item.id, k);
    }
    return keys;
}

int cacheChunkFrames(Rational fps, const CacheKeyOptions& options)
{
    if (options.chunkFrames > 0)
        return options.chunkFrames;
    const double rate = fps.isValid() ? double(fps.num) / fps.den : 25.0;
    return std::max(1, int(std::lround(rate)));
}

std::vector<CacheChunk> renderCacheChunks(
    const TimelineData& timeline, const MediaKeyMap& mediaKeys, const CacheKeyOptions& options)
{
    std::vector<CacheChunk> chunks;
    int64_t endFrame = 0;
    for (const TrackData& t : timeline.videoTracks) {
        if (!t.clips.empty())
            endFrame = std::max(endFrame, t.clips.back().end());
    }
    if (endFrame <= 0)
        return chunks;
    const int64_t step = cacheChunkFrames(timeline.fps, options);

    // Everything every chunk shares.
    QCryptographicHash header(QCryptographicHash::Sha1);
    header.addData(QByteArrayLiteral("kinoklip-render-cache:"));
    header.addData(QByteArray::number(kRenderCacheVersion));
    header.addData(plugins::PluginRegistry::instance().contentKey()); // shader plugins in use
    header.addData(plugins::OfxRegistry::instance().contentKey()); // OpenFX plugins installed
    header.addData(QByteArrayLiteral(":" KK_APP_VERSION ":"));
    header.addData(options.format.toUtf8());
    header.addData(':' + QByteArray::number(timeline.width) + 'x'
        + QByteArray::number(timeline.height) + '@' + QByteArray::number(timeline.fps.num) + '/'
        + QByteArray::number(timeline.fps.den));
    // The starting timecode shows in timeline timecode burn-ins (absent at 0: older keys stay).
    if (timeline.startTimecode != 0)
        header.addData("+tc" + QByteArray::number(qint64(timeline.startTimecode)));
    // The timeline's default retime process (Frame Blend / Optical Flow) changes the pictures
    // of every retimed clip that follows the project default. The clips' own retime state
    // (speed, curve, process, pitch) is part of their JSON.
    header.addData(QByteArrayLiteral(":retime:") + QByteArray::number(int(timeline.retimeProcess)));
    // Colour management changes every picture (absent while unmanaged: older keys stay).
    if (const cm::ColorManagement& m = timeline.colorManagement; m.managed)
        header.addData(QByteArrayLiteral(":cm:") + m.timeline.toUtf8() + ':' + m.output.toUtf8()
            + ':' + QByteArray::number(int(m.toneMapping)));
    for (auto it = timeline.mediaColorSpaces.cbegin(); it != timeline.mediaColorSpaces.cend(); ++it)
        header.addData(it.key().toUtf8() + '=' + it.value().toUtf8() + ';');
    // The output tone mapping changes every picture (absent while off: older keys stay).
    if (timeline.toneMap.agx)
        header.addData(QByteArrayLiteral(":agx:") + QByteArray::number(int(timeline.toneMap.look)));
    // Output Blanking changes every picture (absent while Off: older keys stay).
    if (timeline.outputBlanking > 0.0)
        header.addData(":blank:" + QByteArray::number(timeline.outputBlanking, 'f', 4));
    // Output Sizing (Color page) moves every picture (absent while off: older keys stay).
    if (timeline.outputSizing != ParamSet {})
        header.addData(":osize:" + canonicalJson(serialization::paramSetToJson(timeline.outputSizing)));
    // The timeline grade (Color page) changes every picture.
    if (!timeline.grade.isEmpty()) {
        header.addData(QByteArrayLiteral(":grade:"));
        header.addData(canonicalJson(serialization::gradeToJson(timeline.grade)));
        addGradeLuts(header, timeline.grade);
    }
    const QByteArray headerHash = header.result();

    ClipHasher hasher(timeline, mediaKeys);
    std::vector<int64_t> margins;
    margins.reserve(timeline.videoTracks.size());
    for (const TrackData& t : timeline.videoTracks)
        margins.push_back(transitionMargin(t));

    chunks.reserve(size_t((endFrame + step - 1) / step));
    for (int64_t start = 0; start < endFrame; start += step) {
        const int64_t end = std::min(endFrame, start + step);
        QCryptographicHash h(QCryptographicHash::Sha1);
        h.addData(headerHash);
        h.addData(QByteArray::number(qlonglong(start)) + '-' + QByteArray::number(qlonglong(end)));
        unsigned reasons = 0;
        int tracksWithPictures = 0;
        for (size_t ti = 0; ti < timeline.videoTracks.size(); ++ti) {
            const TrackData& track = timeline.videoTracks[ti];
            h.addData(QByteArrayLiteral("|track:") + QByteArray::number(qulonglong(ti))
                + (track.enabled ? QByteArrayLiteral(":on") : QByteArrayLiteral(":off")));
            const int64_t m = margins[ti];
            // First clip whose influence range [start - m, end + m) can reach the chunk.
            auto it = std::lower_bound(track.clips.begin(), track.clips.end(), start - m,
                [](const ClipData& c, int64_t f) { return c.end() <= f; });
            bool pictures = false;
            for (; it != track.clips.end() && it->start - m < end; ++it) {
                h.addData(hasher.hash(*it, options.lengthFreeClips && m == 0));
                if (!track.enabled || !it->enabled)
                    continue;
                // A transition reaches into the chunk even when its clip starts after it
                // (centred dissolve: the incoming clip shows before its start).
                reasons |= transitionReason(*it, start, end);
                if (it->start >= end || it->end() <= start)
                    continue; // hashed (it may influence a neighbour), but not visible here
                pictures = true;
                reasons |= hasher.staticReasons(*it);
            }
            if (pictures)
                ++tracksWithPictures;
        }
        if (tracksWithPictures >= 2)
            reasons |= CacheComposite;
        CacheChunk c;
        c.start = start;
        c.end = end;
        c.key = h.result().toHex();
        c.reasons = reasons;
        c.wanted = wantedIn(options, reasons);
        chunks.push_back(std::move(c));
    }
    return chunks;
}

QString renderCacheFile(const QString& directory, const QByteArray& key)
{
    return directory + QLatin1Char('/') + QString::fromLatin1(key) + QStringLiteral(".mov");
}

std::shared_ptr<const RenderCacheView> makeRenderCacheView(
    std::shared_ptr<const TimelineData> snapshot, const std::vector<CacheChunk>& chunks,
    const QSet<QByteArray>& present, const QString& directory)
{
    auto view = std::make_shared<RenderCacheView>();
    if (!snapshot)
        return view;
    for (const CacheChunk& c : chunks) {
        if (!present.contains(c.key))
            continue;
        // A one-clip timeline showing the chunk file: same size and rate as the real one, the
        // clip covers [start, end) and starts at the file's first frame, default transform
        // (a timeline-sized picture fitted into the frame = identity).
        auto tl = std::make_shared<TimelineData>();
        tl->uid = snapshot->uid;
        tl->fps = snapshot->fps;
        tl->width = snapshot->width;
        tl->height = snapshot->height;
        TrackData track;
        track.id = tl->allocateId();
        track.type = TrackType::Video;
        ClipData clip;
        clip.id = tl->allocateId();
        clip.kind = ClipKind::Media;
        clip.mediaId = QStringLiteral("render-cache:") + QString::fromLatin1(c.key);
        clip.start = c.start;
        clip.duration = c.end - c.start;
        clip.sourceInUs = 0;
        clip.sourceDurationUs = framesToUs(clip.duration, snapshot->fps);
        track.clips.push_back(std::move(clip));
        tl->videoTracks.push_back(std::move(track));
        // Chunks are rendered without captions (ExportJob, subtitle export off); the viewer
        // still draws the timeline's subtitle tracks over the cached picture.
        tl->subtitleTracks = snapshot->subtitleTracks;
        auto media = std::make_shared<MediaPathMap>();
        media->insert(tl->videoTracks[0].clips[0].mediaId, renderCacheFile(directory, c.key));
        view->chunks.push_back({c.start, c.end, std::move(tl), std::move(media)});
    }
    view->snapshot = std::move(snapshot);
    return view;
}

} // namespace kk
