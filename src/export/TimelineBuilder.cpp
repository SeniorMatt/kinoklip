// SPDX-License-Identifier: GPL-3.0-or-later
// TimelineBuilder implementation.
#include "export/TimelineBuilder.h"

#include "core/EditOps.h"

#include <QCoreApplication>
#include <QDir>
#include <QHash>
#include <QUrl>

#include <algorithm>
#include <cmath>

namespace kk::timelinefile {

namespace {
namespace ops = editops;

QString said(const char* text)
{
    return QCoreApplication::translate("kk::TimelineFile", text);
}

/// Order of the tracks: video from the lowest lane up (V1 first); audio the main line first,
/// then the lanes below it, then the ones above.
int trackOrder(TrackType type, int lane)
{
    if (type != TrackType::Audio)
        return lane;
    return lane <= 0 ? -lane : 100000 + lane;
}
} // namespace

QString localMediaPath(const QString& url, const QString& baseDir)
{
    if (url.isEmpty())
        return {};
    QString path;
    const QUrl parsed(url);
    if (parsed.isLocalFile())
        path = parsed.toLocalFile();
    else if (parsed.scheme().isEmpty() || parsed.scheme().size() == 1) // plain / "C:" path
        path = url;
    else
        return {};
    path.replace(QLatin1Char('\\'), QLatin1Char('/'));
    if (QDir::isRelativePath(path) && !baseDir.isEmpty())
        path = QDir(baseDir).absoluteFilePath(path);
    return QDir::cleanPath(path);
}

QStringList reportLines(const QMap<QString, int>& skipped)
{
    QStringList lines;
    for (auto it = skipped.begin(); it != skipped.end(); ++it) {
        lines << (it.value() > 1 ? said("%1 (%2 times)").arg(it.key()).arg(it.value())
                                 : it.key());
    }
    return lines;
}

TimelineBuilder::TimelineBuilder(
    const otio::ImportOptions& options, otio::TimelineImport& result)
    : fps(options.defaultFps)
    , m_options(options)
    , m_result(result)
{ }

int64_t TimelineBuilder::frames(double seconds) const
{
    return int64_t(std::llround(seconds * fps.toDouble()));
}

void TimelineBuilder::skip(const QString& what)
{
    ++m_skipped[what];
}

void TimelineBuilder::addMedia(
    const QString& key, const otio::MediaRef& ref, TrackType usedOn, int64_t timecodeBaseUs)
{
    auto [it, added] = m_media.try_emplace(key);
    Media& m = it->second;
    if (added) {
        m.ref = ref;
        m.ref.hasVideo = false;
        m.ref.hasAudio = false;
    }
    (usedOn == TrackType::Audio ? m.ref.hasAudio : m.ref.hasVideo) = true;
    m.ref.durationUs = std::max(m.ref.durationUs, ref.durationUs);
    m.timecodeBaseUs = std::max(m.timecodeBaseUs, timecodeBaseUs);
}

void TimelineBuilder::addItem(PlacedItem item)
{
    if (item.clip.duration < 1) {
        skip(said("clip shorter than one frame"));
        return;
    }
    m_items.push_back(std::move(item));
}

void TimelineBuilder::addMarker(const Marker& marker)
{
    if (marker.frame < 0)
        skip(said("timeline marker before the start"));
    else
        m_markers.push_back(marker);
}

bool TimelineBuilder::finish(const QString& name, int width, int height, int64_t startTimecode)
{
    if (m_items.empty() && m_markers.empty()) {
        m_result.error = said("The file holds no clips that Kinoklip can read.");
        return false;
    }
    TimelineData& data = m_result.timeline;
    data = makeDefaultTimeline(name.isEmpty() ? m_options.fallbackName : name, fps,
        width > 0 ? width : m_options.width, height > 0 ? height : m_options.height, 0, 0);
    data.startTimecode = std::max<int64_t>(0, startTimecode);

    std::stable_sort(m_items.begin(), m_items.end(), [](const auto& a, const auto& b) {
        const int oa = trackOrder(a.type, a.lane), ob = trackOrder(b.type, b.lane);
        if (a.type != b.type)
            return a.type < b.type;
        return oa != ob ? oa < ob : a.clip.start < b.clip.start;
    });

    // Each lane becomes one track, or several where its clips lie over each other.
    struct Slot
    {
        TrackRef ref;
        int64_t end = 0;
    };
    std::vector<Slot> rows;
    int currentOrder = 0;
    TrackType currentType = TrackType::Video;
    QHash<quint64, quint64> linkIds;
    struct Placed
    {
        quint64 id;
        const PlacedItem* item;
    };
    std::vector<Placed> placed;
    bool first = true;
    for (const PlacedItem& item : m_items) {
        const int order = trackOrder(item.type, item.lane);
        if (first || order != currentOrder || item.type != currentType)
            rows.clear();
        first = false;
        currentOrder = order;
        currentType = item.type;
        auto slot = std::find_if(rows.begin(), rows.end(),
            [&](const Slot& s) { return s.end <= item.clip.start; });
        if (slot == rows.end()) {
            rows.push_back({TrackRef {item.type, ops::addTrack(data, item.type)}, 0});
            slot = rows.end() - 1;
        }
        slot->end = item.clip.end();
        ClipData clip = item.clip;
        if (item.link) {
            quint64& id = linkIds[item.link];
            if (!id)
                id = data.allocateId();
            clip.linkGroup = id;
        }
        if (const quint64 id = ops::overwriteClip(data, slot->ref, std::move(clip))) {
            placed.push_back({id, &item});
            ++m_result.clipCount;
        }
    }
    for (const Placed& p : placed) {
        if (p.item->in && !ops::placeTransition(data, p.id, true, *p.item->in))
            skip(said("transition that does not fit between its clips"));
        if (p.item->out && !ops::placeTransition(data, p.id, false, *p.item->out))
            skip(said("transition that does not fit between its clips"));
    }
    for (const TrackType type : {TrackType::Video, TrackType::Audio}) {
        if (data.tracks(type).empty()) // a list of markers only
            ops::addTrack(data, type);
    }
    std::sort(m_markers.begin(), m_markers.end(),
        [](const Marker& a, const Marker& b) { return a.frame < b.frame; });
    for (const Marker& m : m_markers)
        data.markers.push_back(m);

    // ---- Media ----
    QHash<QString, otio::ResolvedMedia> resolved;
    for (const auto& [key, media] : m_media) {
        if (m_options.resolveMedia)
            resolved.insert(key, m_options.resolveMedia(media.ref));
    }
    for (const TrackType type : {TrackType::Video, TrackType::Audio}) {
        for (TrackData& track : data.tracks(type)) {
            for (auto it = track.clips.begin(); it != track.clips.end();) {
                if (it->kind != ClipKind::Media) {
                    ++it;
                    continue;
                }
                const Media& media = m_media[it->mediaId];
                const otio::ResolvedMedia r = resolved.value(it->mediaId);
                if (r.mediaId.isEmpty()) {
                    it = track.clips.erase(it);
                    --m_result.clipCount;
                    skip(said("clip whose media could not be created"));
                    continue;
                }
                if (media.timecodeBaseUs >= 0) {
                    const int64_t start = r.startUs > 0 ? r.startUs : media.timecodeBaseUs;
                    it->sourceInUs = std::max<int64_t>(0, it->sourceInUs - start);
                }
                it->mediaId = r.mediaId;
                it->sourceDurationUs = r.durationUs;
                ++it;
            }
        }
    }
    m_result.skipped = reportLines(m_skipped);
    return true;
}

} // namespace kk::timelinefile
