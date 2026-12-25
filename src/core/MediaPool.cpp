// SPDX-License-Identifier: GPL-3.0-or-later
// MediaPool implementation: import via media::probe(), bin management, change signals.
#include "core/MediaPool.h"

#include "core/Logging.h"
#include "media/ImageSequence.h"
#include "media/MediaSource.h"

#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QFileInfo>
#include <QRegularExpression>
#include <QSet>
#include <QThreadPool>
#include <QUuid>
#include <QtConcurrent>

#include <algorithm>

namespace kk {

namespace {
QString newId()
{
    return QUuid::createUuid().toString(QUuid::WithoutBraces);
}

/// Modification time of @p path in ms since the epoch (0 if the file does not exist).
qint64 fileModifiedMs(const QString& path)
{
    const media::MediaSource source = media::MediaSource::resolve(path);
    return source.exists() ? source.modifiedMs() : 0;
}
} // namespace

media::MediaInfo subtitleInfo(const QString& path, const QVector<SubtitleCue>& cues)
{
    media::MediaInfo info;
    info.valid = true;
    info.path = path;
    info.durationUs = subtitles::cuesDurationUs(cues);
    info.container = QFileInfo(path).suffix().toLower();
    return info;
}

namespace { } // namespace

MediaPool::MediaPool(QObject* parent)
    : QObject(parent)
{ }

int MediaPool::indexOfItem(const QString& id) const
{
    if (!m_indexValid) {
        m_index.clear();
        m_index.reserve(m_state.items.size());
        for (int i = 0; i < m_state.items.size(); ++i)
            m_index.insert(m_state.items[i].id, i);
        m_indexValid = true;
    }
    return m_index.value(id, -1);
}

int MediaPool::indexOfBin(const QString& id) const
{
    for (int i = 0; i < m_state.bins.size(); ++i) {
        if (m_state.bins[i].id == id)
            return i;
    }
    return -1;
}

bool MediaPool::recheckOffline()
{
    QSet<QString> offline;
    for (const MediaItem& m : m_state.items)
        if (!m.isTimeline() && !m.path.isEmpty() && !media::mediaExists(m.path))
            offline.insert(m.id);
    if (offline == m_offline)
        return false;
    m_offline = std::move(offline);
    emit offlineChanged();
    return true;
}

void MediaPool::touch()
{
    ++m_revision;
    emit changed();
}

const MediaItem* MediaPool::item(const QString& id) const
{
    const int i = indexOfItem(id);
    return i < 0 ? nullptr : &m_state.items[i];
}

bool MediaPool::setSubclipLimits(const QString& id, int64_t inUs, int64_t outUs)
{
    const int i = indexOfItem(id);
    if (i < 0 || m_state.items[i].kind != MediaItemKind::File)
        return false;
    MediaItem& m = m_state.items[i];
    inUs = std::max<int64_t>(0, inUs);
    if (outUs <= inUs)
        inUs = outUs = 0;
    if (m.subInUs == inUs && m.subOutUs == outUs)
        return false;
    m.subInUs = inUs;
    m.subOutUs = outUs;
    touch();
    emit itemChanged(id);
    return true;
}

const Bin* MediaPool::bin(const QString& id) const
{
    const int i = indexOfBin(id);
    return i < 0 ? nullptr : &m_state.bins[i];
}

const MediaItem* MediaPool::itemByPath(const QString& path) const
{
    for (const MediaItem& m : m_state.items) {
        if (!m.isTimeline() && !m.isSubclip() && m.path == path)
            return &m;
    }
    return nullptr;
}

QStringList MediaPool::childBins(const QString& parentId) const
{
    QStringList ids;
    for (const Bin& b : m_state.bins) {
        if (b.parentId == parentId)
            ids.append(b.id);
    }
    return ids;
}

bool MediaPool::binIsInside(const QString& binId, const QString& ancestorId) const
{
    if (ancestorId.isEmpty())
        return true;
    // Walk up the parents; the step limit guards against cycles in damaged files.
    QString current = binId;
    for (int steps = 0; steps <= m_state.bins.size(); ++steps) {
        if (current == ancestorId)
            return true;
        const Bin* b = bin(current);
        if (!b)
            return false;
        current = b->parentId;
    }
    return false;
}

QStringList MediaPool::itemIdsInBin(const QString& binId) const
{
    QStringList ids;
    for (const MediaItem& m : m_state.items) {
        if (m.binId == binId)
            ids.append(m.id);
    }
    return ids;
}

PreparedMedia MediaPool::prepareFile(const QString& absolutePath)
{
    PreparedMedia prepared;
    MediaItem& item = prepared.item;
    if (subtitles::isSubtitleFile(absolutePath)) {
        // Subtitle files are parsed, not probed: the captions are stored in the item.
        int emptyCues = 0;
        if (!subtitles::readFile(absolutePath, &item.cues, &prepared.error, &emptyCues))
            return prepared;
        if (emptyCues > 0)
            prepared.note = emptyCues == 1
                ? tr("1 empty subtitle cue was skipped")
                : tr("%1 empty subtitle cues were skipped").arg(emptyCues);
        item.kind = MediaItemKind::Subtitle;
        item.path = absolutePath;
        item.info = subtitleInfo(absolutePath, item.cues);
        prepared.ok = true;
        return prepared;
    }
    media::MediaInfo info = media::probe(absolutePath);
    if (!info.valid) {
        prepared.error = info.error.isEmpty() ? tr("unsupported file") : info.error;
        qCWarning(lcCore) << "import skipped" << absolutePath << prepared.error;
        return prepared;
    }
    // A note of the probe worth telling at import (an incomplete file, spec 46.4; image
    // sequences report their missing frames in the Metadata panel only).
    if (!info.error.isEmpty() && !info.isImageSequence)
        prepared.note = info.error;
    item.path = absolutePath;
    item.info = std::move(info);
    item.fileModifiedMs = fileModifiedMs(absolutePath);
    prepared.ok = true;
    return prepared;
}

qint64 MediaPool::modifiedMsOf(const QString& path)
{
    return fileModifiedMs(path);
}

QList<PreparedMedia> MediaPool::prepareFiles(
    const QStringList& absolutePaths, const std::function<bool(qint64, qint64)>& progress)
{
    const qint64 total = absolutePaths.size();
    QList<PreparedMedia> out;
    out.reserve(total);
    if (total <= 1) {
        for (qint64 i = 0; i < total; ++i) {
            if (progress && !progress(i, total))
                return {};
            out.append(prepareFile(absolutePaths.at(i)));
        }
        if (progress)
            progress(total, total);
        return out;
    }
    static QThreadPool pool; // probes only; never the global pool the GUI work uses
    pool.setMaxThreadCount(std::clamp(QThread::idealThreadCount() / 2, 2, 4));
    QList<QFuture<PreparedMedia>> futures;
    futures.reserve(total);
    for (const QString& path : absolutePaths)
        futures.append(QtConcurrent::run(&pool, &MediaPool::prepareFile, path));
    for (qint64 i = 0; i < total; ++i) {
        if (progress && !progress(i, total)) {
            for (QFuture<PreparedMedia>& f : futures)
                f.cancel();
            for (QFuture<PreparedMedia>& f : futures)
                f.waitForFinished(); // the probes already running end first
            return {};
        }
        futures[i].waitForFinished();
        out.append(futures[i].result());
    }
    if (progress)
        progress(total, total);
    return out;
}

ImportResult MediaPool::importFiles(const QStringList& paths, const QString& binId)
{
    ImportResult result;
    const QString targetBin = binId.isEmpty() || bin(binId) ? binId : QString();
    // The files that are not in the pool yet are probed together, then added in the given order
    // (a path twice in the list is the second one's duplicate, as before).
    QSet<QString> known;
    known.reserve(m_state.items.size() + paths.size());
    for (const MediaItem& m : std::as_const(m_state.items))
        known.insert(m.path);
    QStringList toProbe;
    for (const QString& path : paths) {
        const QString absolute = QFileInfo(path).absoluteFilePath();
        if (!known.contains(absolute))
            toProbe.append(absolute);
        known.insert(absolute);
    }
    QList<PreparedMedia> probed = prepareFiles(toProbe);
    qsizetype next = 0;
    QSet<QString> inPoolNow;
    inPoolNow.reserve(m_state.items.size() + paths.size());
    for (const MediaItem& m : std::as_const(m_state.items))
        inPoolNow.insert(m.path);
    for (const QString& path : paths) {
        const QString absolute = QFileInfo(path).absoluteFilePath();
        // In the pool before this call, or added earlier by this one (an item whose probe
        // failed is not in the pool, and a second copy of it fails again, as it used to).
        if (inPoolNow.contains(absolute)) {
            result.warnings.append(tr("%1: already in the media pool").arg(absolute));
            continue;
        }
        PreparedMedia prepared;
        if (next < toProbe.size() && toProbe.at(next) == absolute)
            prepared = std::move(probed[next++]);
        else
            prepared = prepareFile(absolute); // a repeat of a file whose probe failed
        if (!prepared.ok) {
            result.warnings.append(tr("%1: %2").arg(absolute, prepared.error));
            continue;
        }
        prepared.item.binId = targetBin;
        if (!prepared.note.isEmpty())
            result.notes.append(tr("%1: %2").arg(absolute, prepared.note));
        inPoolNow.insert(prepared.item.path);
        result.importedIds.append(addItem(std::move(prepared.item)));
    }
    return result;
}

QString MediaPool::addItem(MediaItem item)
{
    if ((item.id.isEmpty() || indexOfItem(item.id) >= 0) && !item.isTimeline()
        && !item.path.isEmpty()) {
        // The same file comes back after it was deleted: take its old id, so the clips that
        // still point at it are linked again.
        const auto old = m_removedIds.constFind(item.path);
        if (old != m_removedIds.cend() && indexOfItem(old.value()) < 0)
            item.id = old.value();
    }
    if (item.id.isEmpty() || indexOfItem(item.id) >= 0)
        item.id = newId();
    m_removedIds.remove(item.path);
    if (item.name.isEmpty())
        item.name = QFileInfo(item.path).fileName();
    if (!item.binId.isEmpty() && !bin(item.binId))
        item.binId.clear();
    if (item.addedMs == 0)
        item.addedMs = QDateTime::currentMSecsSinceEpoch();
    const QString id = item.id;
    m_state.items.append(std::move(item));
    m_index.insert(id, int(m_state.items.size()) - 1); // appending keeps every other index
    const MediaItem& added = m_state.items.back();
    if (!added.isTimeline() && !added.path.isEmpty() && !media::mediaExists(added.path)) {
        m_offline.insert(id); // e.g. a project's item whose file was moved
        emit offlineChanged();
    }
    emit itemAdded(id);
    touch();
    return id;
}

bool MediaPool::removeItem(const QString& id)
{
    const int i = indexOfItem(id);
    if (i < 0)
        return false;
    m_offline.remove(id);
    if (!m_state.items[i].isTimeline() && !m_state.items[i].path.isEmpty())
        m_removedIds.insert(m_state.items[i].path, id);
    folderlink::noteRemovedItem(m_state.bins, m_state.items[i]);
    m_state.items.remove(i);
    invalidateIndex();
    emit itemRemoved(id);
    touch();
    return true;
}

bool MediaPool::updateItem(const QString& id, const QString& name, const media::MediaInfo& info)
{
    const int i = indexOfItem(id);
    if (i < 0)
        return false;
    MediaItem& item = m_state.items[i];
    if (item.name == name && sameMediaInfo(item.info, info))
        return true;
    item.name = name;
    item.info = info;
    emit itemChanged(id);
    touch();
    return true;
}

bool MediaPool::relinkItem(const QString& id, const QString& path)
{
    const int i = indexOfItem(id);
    if (i < 0 || m_state.items[i].isTimeline())
        return false;
    MediaItem& item = m_state.items[i];
    if (item.path == path)
        return true;
    item.path = path;
    item.info.path = path;
    item.fileModifiedMs = fileModifiedMs(path);
    emit itemChanged(id);
    recheckOffline();
    touch();
    return true;
}

int MediaPool::relinkFromFolder(const QString& folder, const QStringList& onlyIds,
    const std::function<bool(int scanned)>& progress)
{
    // The offline file names we look for (only those, so a big folder tree costs one walk).
    // A file whose name differs only in case is found too (Windows and macOS file systems
    // ignore case, and a copy from a camera card often changes it); a match with the same
    // case wins.
    struct Match
    {
        QString path;
        int depth = 0;
    };
    QHash<QString, Match> exact; // file name -> path (the shallowest match wins)
    QHash<QString, Match> folded; // case-folded file name -> path
    auto offer = [](QHash<QString, Match>& map, const QString& key, const QString& path) {
        const auto slot = map.find(key);
        if (slot == map.end())
            return;
        const int d = int(path.count(QLatin1Char('/')));
        if (slot->path.isEmpty() || d < slot->depth)
            *slot = {path, d};
    };
    // An image sequence is looked for by any of its frames: pattern name -> what a frame is.
    QHash<QString, QRegularExpression> sequences;
    // The name to look for, and what follows the pattern in the item's path ("#fps=24").
    auto wanted = [](const QString& path, QString* suffix) {
        QString pattern;
        if (!media::ImageSequence::parsePath(path, &pattern, nullptr))
            return QFileInfo(path).fileName();
        if (suffix)
            *suffix = path.mid(pattern.size());
        return QFileInfo(pattern).fileName();
    };
    for (const MediaItem& item : m_state.items) {
        if (item.isTimeline() || (!onlyIds.isEmpty() && !onlyIds.contains(item.id))
            || media::mediaExists(item.path))
            continue;
        const QString name = wanted(item.path, nullptr);
        if (media::ImageSequence::isSequencePath(item.path)) {
            const qsizetype at = name.lastIndexOf(QLatin1Char('%'));
            const qsizetype end = name.indexOf(QLatin1Char('d'), at);
            if (at >= 0 && end > at) {
                sequences.insert(name,
                    QRegularExpression(QRegularExpression::anchoredPattern(
                                           QRegularExpression::escape(name.left(at))
                                           + QStringLiteral("\\d+")
                                           + QRegularExpression::escape(name.mid(end + 1))),
                        QRegularExpression::CaseInsensitiveOption));
            }
        }
        exact.insert(name, {});
        folded.insert(name.toCaseFolded(), {});
    }
    if (exact.isEmpty())
        return 0;
    // Resolve's Relink searches the chosen folder and its subfolders.
    const QString root = QDir(folder).absolutePath();
    QDirIterator it(root, QDir::Files | QDir::NoDotAndDotDot, QDirIterator::Subdirectories);
    int scanned = 0;
    while (it.hasNext() && scanned++ < kMaxRelinkScanFiles) {
        const QString path = it.next();
        if (progress && scanned % kRelinkProgressStep == 0 && !progress(scanned))
            return -1;
        const QString name = it.fileName();
        offer(exact, name, path);
        offer(folded, name.toCaseFolded(), path);
        for (auto s = sequences.cbegin(); s != sequences.cend(); ++s) {
            if (s.value().match(name).hasMatch())
                offer(exact, s.key(), it.fileInfo().path() + QLatin1Char('/') + s.key());
        }
    }
    if (progress && !progress(scanned))
        return -1; // the last look: Cancel pressed during a slow final folder
    int relinked = 0;
    for (MediaItem& item : m_state.items) {
        if (item.isTimeline() || (!onlyIds.isEmpty() && !onlyIds.contains(item.id))
            || media::mediaExists(item.path))
            continue;
        QString suffix;
        const QString name = wanted(item.path, &suffix);
        QString candidate = exact.value(name).path;
        if (candidate.isEmpty())
            candidate = folded.value(name.toCaseFolded()).path;
        if (candidate.isEmpty())
            continue;
        item.path = QFileInfo(candidate).absoluteFilePath() + suffix;
        item.info.path = item.path;
        item.fileModifiedMs = fileModifiedMs(item.path);
        emit itemChanged(item.id);
        ++relinked;
    }
    if (relinked > 0) {
        recheckOffline();
        touch();
    }
    return relinked;
}

bool MediaPool::renameItem(const QString& id, const QString& name)
{
    const int i = indexOfItem(id);
    if (i < 0)
        return false;
    if (m_state.items[i].name == name)
        return true;
    m_state.items[i].name = name;
    emit itemChanged(id);
    touch();
    return true;
}

bool MediaPool::setItemAttributes(const QString& id, const ClipAttributes& attributes)
{
    const int i = indexOfItem(id);
    if (i < 0)
        return false;
    if (m_state.items[i].attributes == attributes)
        return true;
    m_state.items[i].attributes = attributes;
    emit itemChanged(id);
    touch();
    return true;
}

bool MediaPool::moveItemToBin(const QString& itemId, const QString& binId)
{
    const int i = indexOfItem(itemId);
    if (i < 0 || (!binId.isEmpty() && !bin(binId)))
        return false;
    if (m_state.items[i].binId == binId)
        return true;
    m_state.items[i].binId = binId;
    emit itemChanged(itemId);
    touch();
    return true;
}

QString MediaPool::addBin(const QString& name, const QString& parentId)
{
    Bin b;
    b.id = newId();
    b.name = name;
    b.parentId = parentId.isEmpty() || bin(parentId) ? parentId : QString();
    m_state.bins.append(b);
    emit binsChanged();
    touch();
    return b.id;
}

bool MediaPool::removeBin(const QString& id)
{
    const int i = indexOfBin(id);
    if (i < 0)
        return false;
    const QString parent = m_state.bins[i].parentId;
    folderlink::noteRemovedBin(m_state.bins, m_state.bins[i]);
    m_state.bins.remove(i);
    for (Bin& b : m_state.bins) {
        if (b.parentId == id)
            b.parentId = parent;
    }
    for (MediaItem& m : m_state.items) {
        if (m.binId == id) {
            m.binId = parent;
            emit itemChanged(m.id);
        }
    }
    emit binsChanged();
    touch();
    return true;
}

bool MediaPool::renameBin(const QString& id, const QString& name)
{
    const int i = indexOfBin(id);
    if (i < 0)
        return false;
    m_state.bins[i].name = name;
    emit binsChanged();
    touch();
    return true;
}

bool MediaPool::moveBin(const QString& id, const QString& parentId, int index)
{
    const int from = indexOfBin(id);
    if (from < 0 || (!parentId.isEmpty() && !bin(parentId)) || binIsInside(parentId, id))
        return false;
    Bin moved = m_state.bins[from];
    const QStringList siblingsBefore = childBins(parentId);
    m_state.bins.remove(from);
    moved.parentId = parentId;
    // Siblings without the moved bin, in order: insert before the one now at @p index.
    QStringList siblings = siblingsBefore;
    siblings.removeAll(id);
    int insertAt = int(m_state.bins.size());
    if (index >= 0 && index < siblings.size())
        insertAt = indexOfBin(siblings[index]);
    else if (!siblings.isEmpty())
        insertAt = indexOfBin(siblings.back()) + 1;
    m_state.bins.insert(insertAt, moved);
    emit binsChanged();
    touch();
    return true;
}

QStringList MediaPool::removeBinWithContents(const QString& id)
{
    if (indexOfBin(id) < 0)
        return {};
    QSet<QString> doomed;
    for (const Bin& b : m_state.bins) {
        if (binIsInside(b.id, id))
            doomed.insert(b.id);
    }
    // What is removed from a linked folder must not come straight back.
    for (const Bin& b : std::as_const(m_state.bins)) {
        if (doomed.contains(b.id) && !doomed.contains(b.linkId))
            folderlink::noteRemovedBin(m_state.bins, b);
    }
    QStringList removed;
    for (qsizetype i = m_state.items.size() - 1; i >= 0; --i) {
        MediaItem& m = m_state.items[i];
        if (!doomed.contains(m.binId))
            continue;
        if (m.isTimeline()) {
            m.binId.clear();
            emit itemChanged(m.id);
            continue;
        }
        removed.prepend(m.id);
        folderlink::noteRemovedItem(m_state.bins, m);
        m_state.items.remove(i);
    }
    invalidateIndex();
    m_state.bins.removeIf([&](const Bin& b) { return doomed.contains(b.id); });
    for (const QString& itemId : std::as_const(removed))
        emit itemRemoved(itemId);
    emit binsChanged();
    touch();
    return removed;
}

bool MediaPool::setBinFolder(const QString& id, const QString& folder)
{
    const int i = indexOfBin(id);
    if (i < 0)
        return false;
    // An earlier link of this bin ends first: its sub-bins become ordinary bins.
    for (Bin& b : m_state.bins) {
        if (b.id == id || b.linkId == id) {
            b.folder.clear();
            b.linkId.clear();
            b.excluded.clear();
        }
    }
    if (!folder.isEmpty()) {
        m_state.bins[i].folder = folderlink::cleanFolder(folder);
        m_state.bins[i].linkId = id;
    }
    emit binsChanged();
    touch();
    return true;
}

void MediaPool::mergeLinked(const folderlink::Changes& changes)
{
    bool bins = !changes.newBins.isEmpty();
    for (const Bin& moved : changes.movedBins) {
        const int i = indexOfBin(moved.id);
        if (i >= 0) {
            m_state.bins[i] = moved;
            bins = true;
        }
    }
    m_state.bins += changes.newBins;
    for (const folderlink::Exclusion& e : changes.excluded) {
        const int i = indexOfBin(e.linkId);
        if (i >= 0)
            m_state.bins[i].excluded = e.excluded;
    }
    if (bins) {
        emit binsChanged();
        touch();
    }
    for (const folderlink::Update& u : changes.updates) {
        const int i = indexOfItem(u.after.id);
        if (i < 0)
            continue;
        m_state.items[i] = u.after;
        emit itemChanged(u.after.id);
        touch();
    }
    for (const folderlink::NewItem& n : changes.newItems)
        addItem(n.item);
    recheckOffline();
}

bool MediaPool::setClipColor(const QString& id, const QString& colorId)
{
    const int i = indexOfItem(id);
    if (i < 0)
        return false;
    if (m_state.items[i].clipColor == colorId)
        return true;
    m_state.items[i].clipColor = colorId;
    emit itemChanged(id);
    touch();
    return true;
}

bool MediaPool::setFlags(const QString& id, quint32 flags)
{
    const int i = indexOfItem(id);
    if (i < 0)
        return false;
    if (m_state.items[i].flags == flags)
        return true;
    m_state.items[i].flags = flags;
    emit itemChanged(id);
    touch();
    return true;
}

bool MediaPool::setTranscript(const QString& id, const MediaTranscript& transcript)
{
    const int i = indexOfItem(id);
    if (i < 0)
        return false;
    QVector<MediaTranscript>& list = m_state.items[i].transcripts;
    auto it = std::find_if(list.begin(), list.end(), [&](const MediaTranscript& t) {
        return t.audioStream == transcript.audioStream;
    });
    if (it == list.end())
        list.append(transcript);
    else if (*it == transcript)
        return false;
    else
        *it = transcript;
    emit itemChanged(id);
    touch();
    return true;
}

bool MediaPool::setMetadata(const QString& id, MediaMetadata metadata)
{
    const int i = indexOfItem(id);
    if (i < 0)
        return false;
    QStringList keywords;
    for (const QString& k : std::as_const(metadata.keywords)) {
        const QString t = k.trimmed();
        if (!t.isEmpty() && !keywords.contains(t, Qt::CaseInsensitive))
            keywords.append(t);
    }
    metadata.keywords = keywords;
    metadata.rating = std::clamp(metadata.rating, 0, 5);
    if (m_state.items[i].metadata == metadata)
        return true;
    m_state.items[i].metadata = std::move(metadata);
    emit itemChanged(id);
    touch();
    return true;
}

bool MediaPool::setOnlineCredit(const QString& id, const OnlineCredit& credit)
{
    const int i = indexOfItem(id);
    if (i < 0)
        return false;
    if (m_state.items[i].online == credit)
        return true;
    m_state.items[i].online = credit;
    emit itemChanged(id);
    touch();
    return true;
}

const SmartBin* MediaPool::smartBin(const QString& id) const
{
    for (const SmartBin& b : m_state.smartBins) {
        if (b.id == id)
            return &b;
    }
    return nullptr;
}

QString MediaPool::addSmartBin(SmartBin bin)
{
    if (bin.id.isEmpty() || smartBin(bin.id))
        bin.id = newId();
    const QString id = bin.id;
    m_state.smartBins.append(std::move(bin));
    emit smartBinsChanged();
    touch();
    return id;
}

bool MediaPool::updateSmartBin(const SmartBin& bin)
{
    for (SmartBin& b : m_state.smartBins) {
        if (b.id != bin.id)
            continue;
        if (!(b == bin)) {
            b = bin;
            emit smartBinsChanged();
            touch();
        }
        return true;
    }
    return false;
}

bool MediaPool::removeSmartBin(const QString& id)
{
    const qsizetype removed
        = m_state.smartBins.removeIf([&](const SmartBin& b) { return b.id == id; });
    if (removed == 0)
        return false;
    emit smartBinsChanged();
    touch();
    return true;
}

void MediaPool::setState(MediaPoolState state)
{
    m_state = std::move(state);
    invalidateIndex();
    recheckOffline();
    emit reset();
    touch();
}

} // namespace kk
