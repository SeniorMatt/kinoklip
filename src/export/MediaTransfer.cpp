// SPDX-License-Identifier: GPL-3.0-or-later
#include "export/MediaTransfer.h"

#include "core/EditOps.h"
#include "core/Serialization.h"
#include "core/TimelineData.h"
#include "export/ExportJob.h"
#include "export/ProxyMedia.h"
#include "media/RawDevelop.h"
#include "media/MediaInfo.h"
#include "media/StreamTrim.h"
#include "render/Compositor.h"
#include "pack/Container.h"
#include "pack/EmbeddedMedia.h"
#include "pack/ProjectPackage.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSet>
#include <QStorageInfo>

#include <algorithm>
#include <cmath>
#include <vector>

namespace kk::transfer {

namespace {

using pack::Status;
constexpr qint64 kChunk = 4LL * 1024 * 1024;

QString tr(const char* text)
{
    return QCoreApplication::translate("MediaTransfer", text);
}

qint64 sizeOf(const QString& file)
{
    pack::RangeFile in;
    return in.openPath(file, nullptr) ? in.size() : 0;
}

/// One media pool item to transfer.
struct Entry
{
    QString id;
    QString name;
    QString path; ///< the item's path as stored
    QString source; ///< the file, or the sequence path; empty = offline
    QString pattern; ///< sequences: the pattern without "#fps"
    QStringList files;
    qint64 bytes = 0;
    media::MediaInfo info;
    pack::ItemUse use;
};

QVector<Entry> entries(const QJsonObject& root, const QDir& baseDir, const Options& options)
{
    pack::SelectionOptions selection = options.selection;
    selection.rangesFromAll = options.relink;
    const pack::Selection chosen = pack::analyzeSelection(root, selection);
    QVector<Entry> out;
    for (const QJsonValue& v :
        root.value(QLatin1String("mediaPool")).toObject().value(QLatin1String("items")).toArray()) {
        const QJsonObject item = v.toObject();
        const QString kind = item.value(QLatin1String("kind")).toString();
        if (!kind.isEmpty() && kind != QLatin1String("subtitle"))
            continue;
        Entry e;
        e.id = item.value(QLatin1String("id")).toString();
        e.name = item.value(QLatin1String("name")).toString();
        e.path = item.value(QLatin1String("path")).toString();
        e.use = chosen.uses.value(e.id);
        const bool subtitle = kind == QLatin1String("subtitle");
        const bool everything
            = selection.items.isEmpty() && selection.timelines.isEmpty();
        // Subtitle files are read when imported: they go along with the entire project.
        if (subtitle ? !(everything || selection.items.contains(e.id))
                     : !chosen.inScope.contains(e.id) || (selection.usedOnly && !e.use.used))
            continue;
        e.info = serialization::mediaInfoFromJson(item.value(QLatin1String("info")).toObject());
        const QString relative = item.value(QLatin1String("relativePath")).toString();
        for (const QString& candidate : {e.path,
                 relative.isEmpty() ? QString() : QDir::cleanPath(baseDir.absoluteFilePath(relative))}) {
            if (candidate.isEmpty())
                continue;
            if (QFileInfo(candidate).isFile()
                || (pack::mayBeEmbeddedPath(candidate)
                    && pack::splitEmbeddedPath(candidate, nullptr, nullptr))) {
                e.files = {candidate};
            } else {
                e.files = pack::sequenceFiles(candidate, &e.pattern);
            }
            if (!e.files.isEmpty()) {
                e.source = candidate;
                break;
            }
        }
        // The sound recorded with a DNG sequence is one of its files: copied, verified and (by a
        // move) removed with the frames.
        if (!e.pattern.isEmpty()) {
            if (const QString wav = media::sidecarAudio(e.source); !wav.isEmpty())
                e.files.append(wav);
        }
        for (const QString& f : std::as_const(e.files))
            e.bytes += sizeOf(f);
        out.append(e);
    }
    return out;
}

bool isSequence(const Entry& e)
{
    return !e.pattern.isEmpty();
}

bool transcodable(const Entry& e)
{
    return e.info.hasVideo && !e.info.isStillImage && !isSequence(e) && e.info.durationUs > 0
        && e.info.frameRate.isValid() && e.info.audioTrackCount() <= 1 && e.info.width > 0
        && e.info.height > 0;
}

/// The part of the file that is kept, as a fraction (1 = all of it).
double keptPart(const Entry& e, const Options& options)
{
    if (!options.selection.trim || options.action == Action::Move || !e.use.used
        || !e.use.wholeReason.isEmpty() || e.info.durationUs <= 0)
        return 1.0;
    return std::clamp(double(std::min(e.use.toUs, e.info.durationUs) - e.use.fromUs)
            / double(e.info.durationUs),
        0.0, 1.0);
}

/// Rough size of a transcode: the usual data rate of the format, scaled to size and rate.
qint64 transcodeEstimate(const Entry& e, const QString& format, double part)
{
    static const QHash<QString, double> mbitAt1080p30 {{QStringLiteral("h264"), 10},
        {QStringLiteral("prores_proxy"), 45}, {QStringLiteral("prores_lt"), 102},
        {QStringLiteral("prores_standard"), 147},
        {QStringLiteral("prores_4444"), 330}, {QStringLiteral("dnxhr_lb"), 45},
        {QStringLiteral("dnxhr_sq"), 145}, {QStringLiteral("dnxhr_hq"), 220}};
    const double scale = double(e.info.width) * e.info.height / (1920.0 * 1080.0)
        * e.info.frameRate.toDouble() / 30.0;
    const double video = mbitAt1080p30.value(format, 100) * 1e6 / 8 * scale;
    const double sound = e.info.hasAudio ? 48000.0 * 2 * 2 : 0.0;
    return qint64((video + sound) * double(e.info.durationUs) / 1e6 * part);
}

/// A free name for @p fileName in @p folder ("clip 2.mp4").
QString freeName(const QDir& folder, const QString& fileName)
{
    const QFileInfo info(fileName);
    QString name = fileName;
    for (int n = 2; QFileInfo::exists(folder.absoluteFilePath(name)); ++n) {
        name = info.completeBaseName() + QLatin1Char(' ') + QString::number(n);
        if (!info.suffix().isEmpty())
            name += QLatin1Char('.') + info.suffix();
    }
    return folder.absoluteFilePath(name);
}

/// The identity of a file, whatever path names it.
QString keyOf(const QString& file)
{
    const QString canonical = QFileInfo(file).canonicalFilePath();
    return canonical.isEmpty() ? file : canonical;
}

/// The files other projects use -> the name of one of them.
QHash<QString, QString> usedElsewhere(const QStringList& projects)
{
    QHash<QString, QString> out;
    for (const QString& path : projects) {
        QByteArray json;
        if (pack::isContainerFile(path)) {
            if (const auto package = pack::ProjectPackage::open(path, false, nullptr))
                json = package->document();
        } else if (QFile file(path); file.open(QIODevice::ReadOnly)) {
            json = file.readAll();
        }
        const QJsonObject root = QJsonDocument::fromJson(json).object();
        for (const Entry& e : entries(root, QFileInfo(path).absoluteDir(), Options {})) {
            for (const QString& file : e.files)
                out.insert(keyOf(file), QFileInfo(path).completeBaseName());
        }
    }
    return out;
}

struct Work
{
    pack::Progress progress;
    qint64 done = 0;
    qint64 total = 0;
    bool cancelled = false;
    QStringList written;
    QStringList folders; ///< created by this run

    bool tick(qint64 at)
    {
        if (progress && !progress(std::min(at, total), total))
            cancelled = true;
        return !cancelled;
    }

    bool makeFolder(const QString& path)
    {
        if (QFileInfo(path).isDir())
            return true;
        if (!QDir().mkpath(path))
            return false;
        folders.append(path);
        return true;
    }

    void undo()
    {
        for (const QString& f : std::as_const(written))
            QFile::remove(f);
        for (auto it = folders.crbegin(); it != folders.crend(); ++it)
            QDir().rmdir(*it);
        written.clear();
    }
};

/// Copies @p source to the new file @p target through "<target>.part", then reads the copy
/// back and compares the SHA-256 of both.
bool verifiedCopy(const QString& source, const QString& target, Work& work, QString* error)
{
    pack::RangeFile in;
    if (!in.openPath(source, error))
        return false;
    const QString temp = target + QStringLiteral(".part");
    const auto fail = [&](const QString& why) {
        QFile::remove(temp);
        if (error)
            *error = why;
        return false;
    };
    QFile out(temp);
    if (!out.open(QIODevice::WriteOnly | QIODevice::NewOnly))
        return fail(tr("Cannot write %1: %2").arg(target, out.errorString()));
    QCryptographicHash wanted(QCryptographicHash::Sha256);
    std::vector<char> buf(size_t(std::min(kChunk, std::max<qint64>(in.size(), 1))));
    const qint64 start = work.done;
    for (qint64 pos = 0; pos < in.size();) {
        const qint64 n = in.read(pos, buf.data(), qint64(buf.size()));
        if (n <= 0)
            return fail(tr("Cannot read %1").arg(source));
        if (out.write(buf.data(), n) != n)
            return fail(tr("Cannot write %1: %2").arg(target, out.errorString()));
        wanted.addData(QByteArrayView(buf.data(), n));
        pos += n;
        if (!work.tick(start + pos))
            return fail(tr("Cancelled"));
    }
    // On the disk, not only in memory: a move removes the original later.
    if (!out.flush() || !pack::syncFile(out))
        return fail(tr("Cannot write %1: %2").arg(target, out.errorString()));
    const qint64 modified = QFileInfo(source).lastModified().toMSecsSinceEpoch();
    if (modified > 0)
        out.setFileTime(QDateTime::fromMSecsSinceEpoch(modified), QFileDevice::FileModificationTime);
    out.close();
    QFile copy(temp);
    QCryptographicHash found(QCryptographicHash::Sha256);
    if (!copy.open(QIODevice::ReadOnly) || !found.addData(&copy) || found.result() != wanted.result())
        return fail(tr("The copy of %1 does not match the original").arg(source));
    copy.close();
    if (!QFile::rename(temp, target))
        return fail(tr("Cannot write %1").arg(target));
    pack::syncDirectory(QFileInfo(target).absolutePath());
    work.written.append(target);
    work.done = start + in.size();
    return true;
}

/// Renders [fromUs, fromUs + frames) of the video item to @p target in @p format.
bool transcode(const Entry& e, const QString& format, int64_t fromUs, int64_t frames,
    const QString& target, Compositor* compositor, Work& work, QString* error)
{
    const IntermediateFormat* f = findIntermediateFormat(format);
    if (!f) {
        *error = tr("Unknown format %1").arg(format);
        return false;
    }
    QSize size(e.info.displayWidth, e.info.displayHeight);
    if (size.isEmpty())
        size = QSize(e.info.width, e.info.height);
    size = QSize(size.width() & ~1, size.height() & ~1);
    TimelineData tl = makeDefaultTimeline(e.name, e.info.frameRate, size.width(), size.height());
    ClipData video;
    video.kind = ClipKind::Media;
    video.mediaId = e.id;
    video.name = e.name;
    video.duration = frames;
    video.sourceInUs = fromUs;
    video.sourceDurationUs = e.info.durationUs;
    editops::overwriteClip(tl, {TrackType::Video, 0}, video);
    if (e.info.hasAudio && !tl.audioTracks.empty()) {
        ClipData audio = video;
        audio.id = 0;
        editops::overwriteClip(tl, {TrackType::Audio, 0}, audio);
    }
    ExportSettings settings = intermediateSettings(*f, size, e.info.hasAudio);
    settings.outputPath = target;
    auto media = std::make_shared<MediaPathMap>();
    media->insert(e.id, e.source);
    ExportJob job(settings, std::make_shared<const TimelineData>(std::move(tl)), media);
    job.setCompositor(compositor);
    const qint64 start = work.done;
    const ExportResult result = job.run([&](const ExportProgress& p) {
        if (!work.tick(start + qint64(p.fraction() * double(e.bytes))))
            job.cancel();
    });
    if (!result.ok) {
        QFile::remove(target);
        work.cancelled = work.cancelled || result.cancelled;
        *error = result.cancelled ? tr("Cancelled") : result.error;
        return false;
    }
    work.written.append(target);
    work.done = start + e.bytes;
    return true;
}

} // namespace

Plan plan(const QByteArray& projectJson, const QString& baseDir, const Options& options)
{
    Plan result;
    const QJsonObject root = QJsonDocument::fromJson(projectJson).object();
    for (const Entry& e : entries(root, QDir(baseDir), options)) {
        if (e.source.isEmpty()) {
            ++result.offline;
            continue;
        }
        const double part = keptPart(e, options);
        PlannedItem item {e.id, e.name, e.files, e.bytes,
            options.action == Action::Transcode && transcodable(e)
                ? transcodeEstimate(e, options.format, part)
                : qint64(double(e.bytes) * part)};
        result.bytes += item.bytes;
        result.bytesAfter += item.bytesAfter;
        result.items.append(item);
    }
    return result;
}

Result run(const QByteArray& projectJson, const QString& baseDir, const Options& options,
    const pack::Progress& progress)
{
    Result result;
    QJsonObject root = QJsonDocument::fromJson(projectJson).object();
    if (root.isEmpty()) {
        result.error = tr("The project document is not valid");
        return result;
    }
    const bool move = options.action == Action::Move;
    const bool relink = options.relink || move;
    const bool trim = options.selection.trim && !move;
    Options o = options;
    o.relink = relink;
    const QVector<Entry> list = entries(root, QDir(baseDir), o);

    Work work;
    work.progress = progress;
    qint64 needed = 0;
    for (const Entry& e : list) {
        work.total += e.bytes;
        needed += options.action == Action::Transcode && transcodable(e)
            ? transcodeEstimate(e, options.format, keptPart(e, o))
            : qint64(double(e.bytes) * keptPart(e, o));
    }
    const QDir folder(QFileInfo(options.folder).absoluteFilePath());
    if (options.folder.isEmpty() || !work.makeFolder(folder.absolutePath())) {
        result.error = tr("Cannot create %1").arg(options.folder);
        return result;
    }
    const auto fail = [&](Status status, const QString& why) {
        work.undo();
        result.status = status;
        result.error = why;
        result.written.clear();
        return result;
    };
    // Trimming cuts at key frames and transcodes are estimates: only refuse the hopeless case.
    const QStorageInfo storage(folder.absolutePath());
    if (storage.isValid() && storage.bytesAvailable() >= 0
        && storage.bytesAvailable() < needed
        && !(trim || options.action == Action::Transcode)) {
        return fail(Status::Failed, tr("Not enough free space in %1").arg(folder.absolutePath()));
    }

    QHash<QString, QString> copied; // file (keyOf) -> new file, for items sharing a file
    QHash<QString, QString> sequences; // sequence pattern -> new pattern
    QHash<QString, QString> newPaths; // item id -> new path
    QHash<QString, media::MediaInfo> newInfos; // items whose file is another one now
    QHash<QString, pack::MediaCut> cuts;
    QVector<Original> originals;
    const QString inFolder = keyOf(folder.absolutePath()) + QLatin1Char('/');
    const auto original = [&](const QString& file, const QString& copy) {
        const QFileInfo info(file);
        originals.append(
            {file, copy, info.size(), info.lastModified().toMSecsSinceEpoch()});
    };
    std::unique_ptr<Compositor> own;
    Compositor* compositor = options.compositor;
    for (const Entry& e : list) {
        if (e.source.isEmpty()) {
            result.notes.append(tr("%1: media offline").arg(e.name));
            continue;
        }
        result.bytes += e.bytes;
        QString error;
        const auto failed = [&] {
            return fail(work.cancelled ? Status::Cancelled : Status::Failed, error);
        };
        const bool embedded = !QFileInfo(e.files.first()).isFile();
        // A full copy of a file that is in the folder already would only double it.
        const bool there = !embedded && keyOf(e.files.first()).startsWith(inFolder);
        const auto leaveThere = [&] {
            result.notes.append(tr("%1: already in the folder").arg(e.name));
            work.done += e.bytes;
        };
        if (isSequence(e)) {
            if (there) {
                leaveThere();
                continue;
            }
            if (sequences.contains(e.pattern)) { // another item of the same frames
                newPaths.insert(e.id, sequences.value(e.pattern) + e.source.mid(e.pattern.size()));
                continue;
            }
            const QString sub = freeName(folder, QFileInfo(e.files.first()).completeBaseName());
            if (!work.makeFolder(sub))
                return fail(Status::Failed, tr("Cannot create %1").arg(sub));
            const QString wav = media::sidecarAudio(e.source);
            for (const QString& file : e.files) {
                const QString target = sub + QLatin1Char('/')
                    + (file == wav
                            ? media::sidecarAudioName(wav, e.source, QFileInfo(sub).fileName())
                            : QFileInfo(file).fileName());
                if (!verifiedCopy(file, target, work, &error))
                    return failed();
                copied.insert(keyOf(file), target);
                if (!embedded)
                    original(file, target);
            }
            const QString pattern = sub + QLatin1Char('/') + QFileInfo(e.pattern).fileName();
            sequences.insert(e.pattern, pattern);
            newPaths.insert(e.id, pattern + e.source.mid(e.pattern.size())); // "#fps=N"
            if (trim)
                result.notes.append(tr("%1: copied whole (%2)").arg(e.name, tr("an image sequence")));
            continue;
        }
        if (options.action == Action::Transcode) {
            if (transcodable(e)) {
                const double frameUs = 1e6 / e.info.frameRate.toDouble();
                int64_t from = 0;
                int64_t to = e.info.durationUs;
                if (trim && e.use.used && e.use.wholeReason.isEmpty()) {
                    from = int64_t(std::floor(double(e.use.fromUs) / frameUs) * frameUs);
                    to = std::min(e.use.toUs, to);
                }
                const int64_t frames
                    = std::max<int64_t>(1, int64_t(std::ceil(double(to - from) / frameUs - 0.001)));
                const QString target = freeName(folder, QFileInfo(e.name).completeBaseName()
                        + QStringLiteral(".mov"));
                if (!compositor) {
                    own = std::make_unique<Compositor>();
                    compositor = own.get();
                }
                if (!transcode(e, options.format, from, frames, target, compositor, work, &error))
                    return failed();
                media::MediaInfo info = media::probe(target);
                if (!info.valid)
                    return fail(Status::Failed, info.error);
                if (from == 0)
                    info.startTimecode = e.info.startTimecode;
                cuts.insert(e.id, {from, info.durationUs});
                newPaths.insert(e.id, target);
                newInfos.insert(e.id, info);
                continue;
            }
            if (e.info.hasVideo && !e.info.isStillImage)
                result.notes.append(tr("%1: copied, not transcoded (several audio tracks or an "
                                       "unknown frame rate)").arg(e.name));
        }
        if (trim && options.action == Action::Copy && e.use.used) {
            QString why = e.use.wholeReason;
            if (why.isEmpty()) {
                const QString target = freeName(folder, QFileInfo(e.files.first()).fileName());
                const qint64 start = work.done;
                const media::TrimResult cut = media::trimFile(
                    e.files.first(), target, e.use.fromUs, e.use.toUs, [&](double part) {
                        return work.tick(start + qint64(part * double(e.bytes)));
                    });
                if (cut.status == media::TrimResult::Status::Cancelled)
                    return fail(Status::Cancelled, tr("Cancelled"));
                if (cut.status == media::TrimResult::Status::Failed)
                    return fail(Status::Failed, cut.reason);
                if (cut.status == media::TrimResult::Status::Trimmed) {
                    work.written.append(target);
                    const media::MediaInfo info = media::probe(target);
                    if (info.valid && info.durationUs > 0) {
                        work.done = start + e.bytes;
                        cuts.insert(e.id, {cut.offsetUs, info.durationUs});
                        newPaths.insert(e.id, target);
                        newInfos.insert(e.id, info);
                        continue;
                    }
                    QFile::remove(target);
                    work.written.removeLast();
                    why = tr("the cut file cannot be read");
                } else {
                    why = cut.reason;
                }
            }
            result.notes.append(tr("%1: copied whole (%2)").arg(e.name, why));
        }
        const QString source = e.files.first();
        if (there) {
            leaveThere();
            continue;
        }
        QString target = copied.value(keyOf(source));
        if (target.isEmpty()) {
            target = freeName(folder, QFileInfo(source).fileName());
            if (!verifiedCopy(source, target, work, &error))
                return failed();
            copied.insert(keyOf(source), target);
            if (!embedded)
                original(source, target);
        }
        newPaths.insert(e.id, target);
    }
    for (const QString& f : std::as_const(work.written))
        result.bytesAfter += QFileInfo(f).size();
    result.written = work.written;

    if (relink) {
        // A move takes every item of a moved file along, chosen or not.
        if (move) {
            for (const Entry& e : entries(root, QDir(baseDir), Options {})) {
                if (newPaths.contains(e.id) || e.source.isEmpty())
                    continue;
                if (isSequence(e) && sequences.contains(e.pattern))
                    newPaths.insert(e.id, sequences.value(e.pattern) + e.source.mid(e.pattern.size()));
                else if (!isSequence(e) && copied.contains(keyOf(e.files.first())))
                    newPaths.insert(e.id, copied.value(keyOf(e.files.first())));
            }
        }
        QJsonObject pool = root.value(QLatin1String("mediaPool")).toObject();
        QJsonArray items = pool.value(QLatin1String("items")).toArray();
        QStringList oldPaths;
        for (qsizetype i = 0; i < items.size(); ++i) {
            QJsonObject item = items.at(i).toObject();
            const QString id = item.value(QLatin1String("id")).toString();
            const QString target = newPaths.value(id);
            if (target.isEmpty())
                continue;
            oldPaths.append(item.value(QLatin1String("path")).toString());
            item[QLatin1String("path")] = target;
            item[QLatin1String("relativePath")] = QDir(baseDir).relativeFilePath(target);
            item.remove(QLatin1String("embedded"));
            if (newInfos.contains(id))
                item[QLatin1String("info")] = serialization::mediaInfoToJson(newInfos.value(id));
            items.replace(i, item);
        }
        pool[QLatin1String("items")] = items;
        // A linked folder would import the originals again.
        QJsonArray bins = pool.value(QLatin1String("bins")).toArray();
        for (qsizetype i = 0; i < bins.size(); ++i) {
            QJsonObject bin = bins.at(i).toObject();
            const QString linked = bin.value(QLatin1String("folder")).toString();
            if (linked.isEmpty()
                || std::none_of(oldPaths.cbegin(), oldPaths.cend(), [&linked](const QString& p) {
                       return p.startsWith(linked + QLatin1Char('/'));
                   }))
                continue;
            for (const char* key : {"folder", "folderRelative", "linkId", "excluded"})
                bin.remove(QLatin1String(key));
            bins.replace(i, bin);
            result.notes.append(tr("The bin “%1” is no longer linked to its folder")
                    .arg(bin.value(QLatin1String("name")).toString()));
        }
        pool[QLatin1String("bins")] = bins;
        root[QLatin1String("mediaPool")] = pool;
        pack::applyCuts(root, cuts);
        if (root.contains(QLatin1String("mediaLinks"))) {
            QJsonArray links;
            for (const QJsonValue& v : root.value(QLatin1String("mediaLinks")).toArray()) {
                if (!newInfos.contains(v.toObject().value(QLatin1String("mediaId")).toString()))
                    links.append(v);
            }
            root[QLatin1String("mediaLinks")] = links;
        }
        result.json = QJsonDocument(root).toJson(QJsonDocument::Indented);
    }

    // Every copy is verified. The originals stay until the caller has saved the new paths
    // (removeOriginals()).
    if (move) {
        const QHash<QString, QString> others = usedElsewhere(options.otherProjects);
        // Two sequences of one folder may share its sound: it stays for the one that stays.
        QSet<QString> needed;
        for (const Entry& e : entries(QJsonDocument::fromJson(projectJson).object(),
                 QDir(baseDir), Options {})) {
            if (isSequence(e) && !newPaths.contains(e.id)) {
                if (const QString wav = media::sidecarAudio(e.source); !wav.isEmpty())
                    needed.insert(keyOf(wav));
            }
        }
        for (const Original& o : std::as_const(originals)) {
            const QString shown = QDir::toNativeSeparators(o.file);
            const QFileInfo info(o.file);
            // The permission bit too: an administrator may write to a locked file.
            if (!info.isWritable() || !info.permission(QFileDevice::WriteOwner))
                result.notes.append(tr("%1 stays: it is read-only").arg(shown));
            else if (needed.contains(keyOf(o.file)))
                result.notes.append(tr("%1 stays: another clip uses it").arg(shown));
            else if (others.contains(keyOf(o.file)))
                result.notes.append(tr("%1 stays: the project “%2” uses it too")
                        .arg(shown, others.value(keyOf(o.file))));
            else
                result.originals.append(o);
        }
    }
    result.status = Status::Ok;
    return result;
}

void removeOriginals(Result& result)
{
    for (const Original& o : std::as_const(result.originals)) {
        const QFileInfo source(o.file);
        const QFileInfo copy(o.copy);
        const QString shown = QDir::toNativeSeparators(o.file);
        // Changed since it was copied, or the copy is gone: the original is all there is.
        if (!source.exists())
            continue;
        if (source.size() != o.size || source.lastModified().toMSecsSinceEpoch() != o.modified
            || !copy.isFile() || copy.size() != o.size)
            result.notes.append(tr("%1 stays: it or its copy changed").arg(shown));
        else if (QFile::remove(o.file))
            result.removed.append(o.file);
        else
            result.notes.append(tr("%1 could not be removed").arg(shown));
    }
    result.originals.clear();
}

} // namespace kk::transfer
