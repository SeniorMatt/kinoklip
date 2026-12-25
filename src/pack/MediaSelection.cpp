// SPDX-License-Identifier: GPL-3.0-or-later
#include "pack/MediaSelection.h"

#include "core/Serialization.h"
#include "core/TimelineData.h"
#include "media/MediaInfo.h"
#include "media/StreamTrim.h"
#include "pack/EmbeddedMedia.h"
#include "pack/ProjectPackage.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>

#include <algorithm>
#include <cmath>

namespace kk::pack {

namespace {

QString tr(const char* text)
{
    return QCoreApplication::translate("MediaSelection", text);
}

bool isFileItem(const QJsonObject& item)
{
    return item.value(QLatin1String("kind")).toString().isEmpty();
}

QJsonArray poolItems(const QJsonObject& root)
{
    return root.value(QLatin1String("mediaPool")).toObject().value(QLatin1String("items")).toArray();
}

struct Walker
{
    Selection& selection;
    const SelectionOptions& options;
    QHash<QString, QJsonObject> items; ///< file items by id
    QHash<quint64, TimelineData> timelines;
    QSet<quint64> walked;

    void whole(const QString& id, const QString& why)
    {
        if (!items.contains(id))
            return;
        ItemUse& use = selection.uses[id];
        use.used = true;
        if (use.wholeReason.isEmpty())
            use.wholeReason = why;
    }

    void composition(const std::optional<Composition>& comp)
    {
        if (!comp)
            return;
        for (const CompNode& n : comp->nodes) {
            if (!n.mediaId.isEmpty())
                whole(n.mediaId, tr("a composition reads it"));
        }
    }

    void clip(const ClipData& c, Rational fps)
    {
        composition(c.composition);
        for (const auto* t : {&c.transitionIn, &c.transitionOut}) {
            if (*t)
                composition((*t)->composition);
        }
        if (c.kind == ClipKind::Nested) {
            walk(c.nestedUid);
            return;
        }
        if (c.kind != ClipKind::Media || !items.contains(c.mediaId) || !fps.isValid())
            return;
        const QJsonObject item = items.value(c.mediaId);
        if (c.loop)
            whole(c.mediaId, tr("a looped clip uses it"));
        if (c.stabilization.data)
            whole(c.mediaId, tr("a stabilized clip uses it"));
        ItemUse& use = selection.uses[c.mediaId];
        // Transitions show media beyond the clip's edges.
        int64_t before = 0;
        int64_t after = 0;
        if (c.transitionIn)
            before = c.transitionIn->duration;
        if (c.transitionOut)
            after = c.transitionOut->duration;
        const double frameUs = 1e6 / fps.toDouble();
        const Rational source = serialization::mediaInfoFromJson(
            item.value(QLatin1String("info")).toObject()).frameRate;
        // Two frames of the timeline or the file: frame blending reads the neighbours.
        const double padUs
            = 2.0 * std::max(frameUs, source.isValid() ? 1e6 / source.toDouble() : 0.0)
            + std::max(0, options.handleFrames) * frameUs;
        int64_t lo = c.sourceTimeUsAt(c.start - before, fps);
        int64_t hi = lo;
        int64_t previous = lo;
        for (int64_t f = c.start - before + 1; f <= c.end() + after; ++f) {
            const int64_t t = c.sourceTimeUsAt(f, fps);
            lo = std::min(lo, std::min(t, previous));
            hi = std::max(hi, std::max(t, previous));
            previous = t;
        }
        const int64_t from = std::max<int64_t>(0, lo - std::llround(padUs));
        const int64_t to = std::max<int64_t>(from, hi + std::llround(padUs));
        if (!use.used) {
            use.fromUs = from;
            use.toUs = to;
        } else {
            use.fromUs = std::min(use.fromUs, from);
            use.toUs = std::max(use.toUs, to);
        }
        use.used = true;
    }

    void walk(quint64 uid)
    {
        if (walked.contains(uid))
            return;
        walked.insert(uid);
        const auto it = timelines.constFind(uid);
        if (it == timelines.constEnd())
            return;
        const TimelineData data = it.value();
        for (const auto* tracks : {&data.videoTracks, &data.audioTracks}) {
            for (const TrackData& track : *tracks) {
                for (const ClipData& c : track.clips)
                    clip(c, data.fps);
            }
        }
        composition(data.fusionComposition);
    }
};

/// The file behind an item: its path, else the one relative to the project.
QString sourceOf(const QJsonObject& item, const QDir& baseDir)
{
    const auto usable = [](const QString& p) {
        return !p.isEmpty()
            && (QFileInfo(p).isFile()
                || (mayBeEmbeddedPath(p) && splitEmbeddedPath(p, nullptr, nullptr))
                || !sequenceFiles(p).isEmpty());
    };
    const QString path = item.value(QLatin1String("path")).toString();
    if (usable(path))
        return path;
    const QString relative = item.value(QLatin1String("relativePath")).toString();
    if (!relative.isEmpty()) {
        const QString candidate = QDir::cleanPath(baseDir.absoluteFilePath(relative));
        if (usable(candidate))
            return candidate;
    }
    return {};
}

qint64 sizeOf(const QString& source)
{
    RangeFile in;
    return in.openPath(source, nullptr) ? in.size() : 0;
}

} // namespace

void applyCuts(QJsonObject& root, const QHash<QString, MediaCut>& cuts)
{
    if (!cuts.isEmpty()) {
        QJsonArray timelines = root.value(QLatin1String("timelines")).toArray();
        for (qsizetype i = 0; i < timelines.size(); ++i) {
            QJsonObject timeline = timelines.at(i).toObject();
            for (const char* key : {"videoTracks", "audioTracks"}) {
                QJsonArray tracks = timeline.value(QLatin1String(key)).toArray();
                for (qsizetype t = 0; t < tracks.size(); ++t) {
                    QJsonObject track = tracks.at(t).toObject();
                    QJsonArray clips = track.value(QLatin1String("clips")).toArray();
                    for (qsizetype c = 0; c < clips.size(); ++c) {
                        QJsonObject clip = clips.at(c).toObject();
                        const auto cut
                            = cuts.constFind(clip.value(QLatin1String("mediaId")).toString());
                        if (cut == cuts.constEnd() || clip.contains(QLatin1String("nestedUid")))
                            continue;
                        clip[QLatin1String("sourceInUs")] = qint64(
                            clip.value(QLatin1String("sourceInUs")).toInteger() - cut->offsetUs);
                        // The upper bound: the end of the cut file, or a subclip's limit.
                        const qint64 bound
                            = clip.value(QLatin1String("sourceDurationUs")).toInteger();
                        if (bound > 0)
                            clip[QLatin1String("sourceDurationUs")] = std::min<qint64>(
                                cut->durationUs, bound - cut->offsetUs);
                        if (clip.contains(QLatin1String("sourceStartUs")))
                            clip[QLatin1String("sourceStartUs")] = qint64(std::max<qint64>(0,
                                clip.value(QLatin1String("sourceStartUs")).toInteger()
                                    - cut->offsetUs));
                        clips.replace(c, clip);
                    }
                    track[QLatin1String("clips")] = clips;
                    tracks.replace(t, track);
                }
                timeline[QLatin1String(key)] = tracks;
            }
            timelines.replace(i, timeline);
        }
        root[QLatin1String("timelines")] = timelines;

        // Subclips of a cut file: their limits move with it.
        QJsonObject pool = root.value(QLatin1String("mediaPool")).toObject();
        QJsonArray items = pool.value(QLatin1String("items")).toArray();
        for (qsizetype i = 0; i < items.size(); ++i) {
            QJsonObject item = items.at(i).toObject();
            const auto cut = cuts.constFind(item.value(QLatin1String("id")).toString());
            if (cut == cuts.constEnd() || !item.contains(QLatin1String("subOutUs")))
                continue;
            for (const char* key : {"subInUs", "subOutUs"})
                item[QLatin1String(key)] = qint64(std::clamp<qint64>(
                    item.value(QLatin1String(key)).toInteger() - cut->offsetUs, 0,
                    cut->durationUs));
            items.replace(i, item);
        }
        pool[QLatin1String("items")] = items;
        root[QLatin1String("mediaPool")] = pool;
    }
}

Selection analyzeSelection(const QJsonObject& root, const SelectionOptions& options)
{
    Selection selection;
    Walker walker {selection, options, {}, {}, {}};
    QHash<QString, quint64> timelineItems;
    for (const QJsonValue& v : poolItems(root)) {
        const QJsonObject item = v.toObject();
        const QString id = item.value(QLatin1String("id")).toString();
        if (isFileItem(item))
            walker.items.insert(id, item);
        else if (item.contains(QLatin1String("timelineUid")))
            timelineItems.insert(id, quint64(item.value(QLatin1String("timelineUid")).toInteger()));
    }
    QVector<quint64> all;
    for (const QJsonValue& v : root.value(QLatin1String("timelines")).toArray()) {
        TimelineData data;
        QString error;
        if (!serialization::timelineFromJson(v.toObject(), data, &error))
            continue;
        all.append(data.uid);
        walker.timelines.insert(data.uid, std::move(data));
    }

    QVector<quint64> roots = options.timelines;
    if (!options.items.isEmpty()) {
        for (const QString& id : options.items) {
            if (timelineItems.contains(id))
                roots.append(timelineItems.value(id));
        }
    } else if (roots.isEmpty()) {
        roots = all;
    }
    for (const quint64 uid : std::as_const(roots))
        walker.walk(uid);
    QSet<QString> reached; // what the chosen roots use
    for (auto it = selection.uses.cbegin(); it != selection.uses.cend(); ++it)
        reached.insert(it.key());
    // Chosen clips are trimmed to what any timeline uses of them.
    if (options.rangesFromAll || !options.items.isEmpty()) {
        for (const quint64 uid : std::as_const(all))
            walker.walk(uid);
    }

    // What the choice is about.
    if (!options.items.isEmpty()) {
        for (const QString& id : options.items) {
            if (walker.items.contains(id))
                selection.inScope.insert(id);
        }
        selection.inScope.unite(reached);
    } else if (!options.timelines.isEmpty()) {
        selection.inScope = reached;
    } else {
        for (auto it = walker.items.cbegin(); it != walker.items.cend(); ++it)
            selection.inScope.insert(it.key());
    }

    // What makes an item's own times matter beyond its clips.
    for (auto it = selection.uses.begin(); it != selection.uses.end(); ++it) {
        const QJsonObject item = walker.items.value(it.key());
        const media::MediaInfo info
            = serialization::mediaInfoFromJson(item.value(QLatin1String("info")).toObject());
        QString why;
        if (info.isStillImage)
            why = tr("a still picture");
        else if (item.value(QLatin1String("path")).toString().contains(QLatin1Char('%')))
            why = tr("an image sequence");
        else if (!item.value(QLatin1String("transcripts")).toArray().isEmpty())
            why = tr("it has a transcript");
        else if (item.contains(QLatin1String("attributes"))) {
            const ClipAttributes a = serialization::attributesFromJson(
                item.value(QLatin1String("attributes")).toObject());
            if (a.frameRate.isValid() || a.overrideTimecode)
                why = tr("its frame rate or timecode is set in Clip Attributes");
        }
        if (!why.isEmpty() && it->wholeReason.isEmpty())
            it->wholeReason = why;
    }
    return selection;
}

PreparedMedia prepareMedia(const QByteArray& projectJson, const QString& baseDirPath,
    const SelectionOptions& options, const QString& stagingDir, const Progress& progress)
{
    PreparedMedia result;
    const QJsonDocument parsed = QJsonDocument::fromJson(projectJson);
    if (!parsed.isObject()) {
        result.error = QStringLiteral("The project document is not valid JSON");
        return result;
    }
    QJsonObject root = parsed.object();
    if (options.changesNothing()) {
        result.json = projectJson;
        result.status = Status::Ok;
        return result;
    }
    const QDir baseDir(baseDirPath);
    const Selection selection = analyzeSelection(root, options);
    const bool scoped = !options.timelines.isEmpty() || !options.items.isEmpty();

    QJsonObject pool = root.value(QLatin1String("mediaPool")).toObject();
    const QJsonArray items = pool.value(QLatin1String("items")).toArray();

    // What is read, for the progress.
    qint64 total = 0;
    qint64 done = 0;
    const auto trimmable = [&](const QJsonObject& item) {
        const QString id = item.value(QLatin1String("id")).toString();
        return options.trim && isFileItem(item) && selection.uses.value(id).used;
    };
    for (const QJsonValue& v : items) {
        if (trimmable(v.toObject()))
            total += sizeOf(sourceOf(v.toObject(), baseDir));
    }

    QHash<QString, MediaCut> cuts;
    QSet<QString> removed;
    QJsonArray kept;
    int number = 0;
    for (const QJsonValue& v : items) {
        QJsonObject item = v.toObject();
        const QString id = item.value(QLatin1String("id")).toString();
        const QString name = item.value(QLatin1String("name")).toString();
        const ItemUse use = selection.uses.value(id);
        if (isFileItem(item)) {
            // Outside the chosen timelines / items, or unused and only used media are wanted.
            if ((scoped && !selection.inScope.contains(id)) || (options.usedOnly && !use.used)) {
                removed.insert(id);
                continue;
            }
        }
        const QString source = trimmable(item) ? sourceOf(item, baseDir) : QString();
        if (!source.isEmpty()) {
            const qint64 size = sizeOf(source);
            QString why = use.wholeReason;
            if (why.isEmpty()) {
                const QString folder = stagingDir + QLatin1Char('/') + QString::number(++number);
                QDir().mkpath(folder);
                const QString target = folder + QLatin1Char('/') + QFileInfo(source).fileName();
                bool cancelled = false;
                const media::TrimResult trim = media::trimFile(
                    source, target, use.fromUs, use.toUs, [&](double part) {
                        cancelled = progress && !progress(done + qint64(part * double(size)), total);
                        return !cancelled;
                    });
                if (trim.status == media::TrimResult::Status::Cancelled) {
                    result.status = Status::Cancelled;
                    result.error = QStringLiteral("Cancelled");
                    return result;
                }
                if (trim.status == media::TrimResult::Status::Failed) {
                    result.error = trim.reason;
                    return result;
                }
                if (trim.status == media::TrimResult::Status::Trimmed) {
                    const media::MediaInfo info = media::probe(target);
                    if (info.valid && info.durationUs > 0) {
                        cuts.insert(id, {trim.offsetUs, info.durationUs});
                        item[QLatin1String("path")] = target;
                        item.remove(QLatin1String("relativePath"));
                        item.remove(QLatin1String("embedded"));
                        item[QLatin1String("info")] = serialization::mediaInfoToJson(info);
                        ++result.trimmed;
                    } else {
                        why = tr("the cut file cannot be read");
                        QFile::remove(target);
                    }
                } else {
                    why = trim.reason;
                }
            }
            if (!why.isEmpty())
                result.notes.append(tr("%1: copied whole (%2)").arg(name, why));
            done += size;
            if (progress && !progress(done, total)) {
                result.status = Status::Cancelled;
                result.error = QStringLiteral("Cancelled");
                return result;
            }
        }
        kept.append(item);
    }
    result.removed = int(removed.size());
    pool[QLatin1String("items")] = kept;
    root[QLatin1String("mediaPool")] = pool;

    applyCuts(root, cuts);

    // Proxy and optimized media of what is gone or cut do not fit any more.
    if (root.contains(QLatin1String("mediaLinks"))) {
        QJsonArray links;
        for (const QJsonValue& v : root.value(QLatin1String("mediaLinks")).toArray()) {
            const QString id = v.toObject().value(QLatin1String("mediaId")).toString();
            if (!removed.contains(id) && !cuts.contains(id))
                links.append(v);
        }
        root[QLatin1String("mediaLinks")] = links;
    }
    // A linked folder would import what was left out again: those bins become ordinary ones.
    if (options.unlinkBins && !removed.isEmpty()) {
        QJsonArray bins = pool.value(QLatin1String("bins")).toArray();
        for (qsizetype i = 0; i < bins.size(); ++i) {
            QJsonObject bin = bins.at(i).toObject();
            const QString folder = bin.value(QLatin1String("folder")).toString();
            if (folder.isEmpty())
                continue;
            bool missing = false;
            for (const QJsonValue& v : items) {
                const QJsonObject item = v.toObject();
                if (removed.contains(item.value(QLatin1String("id")).toString())
                    && item.value(QLatin1String("path")).toString().startsWith(
                        folder + QLatin1Char('/')))
                    missing = true;
            }
            if (missing) {
                for (const char* key : {"folder", "folderRelative", "linkId", "excluded"})
                    bin.remove(QLatin1String(key));
                bins.replace(i, bin);
            }
        }
        pool[QLatin1String("bins")] = bins;
        root[QLatin1String("mediaPool")] = pool;
    }
    result.json = QJsonDocument(root).toJson(QJsonDocument::Indented);
    result.status = Status::Ok;
    return result;
}

} // namespace kk::pack
