// SPDX-License-Identifier: GPL-3.0-or-later
// FolderLinks implementation.
#include "ui/common/FolderLinks.h"

#include "core/MediaPool.h"
#include "core/Project.h"
#include "media/FolderScan.h"
#include "ui/common/AppContext.h"
#include "ui/common/FolderImport.h"
#include "ui/common/MediaStore.h"

#include <QApplication>
#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QLoggingCategory>
#include <QMessageBox>
#include <QUuid>
#include <QtConcurrent>

namespace kk {

namespace {

Q_LOGGING_CATEGORY(lcFolderLinks, "kk.ui.folderlinks", QtInfoMsg)

int g_settleMs = 2000;
int g_debounceMs = 700;
#ifdef Q_OS_WIN
// Windows keeps a watched folder locked: nobody could rename or move the folders above it, or
// eject the drive. So the folders are only looked at regularly there.
constexpr bool kWatchFolders = false;
int g_pollMs = 10000;
#else
constexpr bool kWatchFolders = true;
int g_pollMs = 30000;
#endif
constexpr int kMaxEntries = 100000; ///< a whole drive linked by mistake is given up on

std::function<bool(int)>& confirmHandler()
{
    static std::function<bool(int)> handler;
    return handler;
}

QString newId()
{
    return QUuid::createUuid().toString(QUuid::WithoutBraces);
}

void collect(const media::ScannedFolder& node, folderlink::Scan& scan)
{
    scan.dirs.append(node.path);
    for (const QString& path : node.files) {
        const QFileInfo info(path);
        if (info.size() > 0)
            scan.files.append(
                {scan.linkId, path, info.size(), info.lastModified().toMSecsSinceEpoch()});
    }
    for (const media::ScannedFolder& sub : node.subfolders)
        collect(sub, scan);
}

/// Worker thread.
QVector<folderlink::Scan> scanFolders(const QVector<Bin>& links, const QSet<QString>& extensions)
{
    media::FolderScanOptions options;
    options.extensions = extensions;
    // Stills arrive one by one: folding them into sequences would change what was imported.
    options.detectSequences = false;
    options.maxDepth = FolderLinks::kMaxDepth;
    QVector<folderlink::Scan> out;
    for (const Bin& link : links) {
        folderlink::Scan scan;
        scan.linkId = link.id;
        scan.folder = link.folder;
        const media::FolderScanResult result = media::scanMediaFolder(
            link.folder, options, [](int seen) { return seen < kMaxEntries; });
        scan.ok = result.ok;
        if (result.ok)
            collect(result.root, scan);
        out.append(scan);
    }
    return out;
}

/// The bin of @p dir in the link of @p root, made (with its parents) when there is none.
QString binFor(const Bin& root, const QString& dir, const QVector<Bin>& bins,
    folderlink::Changes& changes)
{
    const QString wanted = folderlink::key(folderlink::cleanFolder(dir));
    if (wanted.size() <= folderlink::key(root.folder).size())
        return root.id;
    for (const QVector<Bin>* list : {&std::as_const(changes.movedBins), &bins,
             &std::as_const(changes.newBins)}) {
        for (const Bin& b : *list) {
            if (b.linkId == root.id && folderlink::key(b.folder) == wanted)
                return b.id;
        }
    }
    const QFileInfo info(dir);
    Bin b {newId(), info.fileName(), binFor(root, info.path(), bins, changes)};
    b.folder = folderlink::cleanFolder(dir);
    b.linkId = root.id;
    changes.newBins.append(b);
    return b.id;
}

/// A renamed or moved subfolder keeps its bin (and those below it).
void moveBins(const Bin& root, const QString& fromDir, const QString& toDir,
    const QVector<Bin>& bins, folderlink::Changes& changes)
{
    QString from = folderlink::cleanFolder(fromDir);
    QString to = folderlink::cleanFolder(toDir);
    while (QFileInfo(from).fileName() == QFileInfo(to).fileName()
        && QFileInfo(from).path() != QFileInfo(to).path()) {
        from = QFileInfo(from).path();
        to = QFileInfo(to).path();
    }
    if (from == to || QFileInfo::exists(from) || !from.startsWith(root.folder + QLatin1Char('/'))
        || !to.startsWith(root.folder + QLatin1Char('/')))
        return;
    for (const Bin& b : bins) {
        if (b.linkId == root.id && (b.folder == to || b.folder.startsWith(to + QLatin1Char('/'))))
            return; // the target has bins of its own
    }
    for (const Bin& b : bins) {
        if (b.linkId != root.id || (b.folder != from && !b.folder.startsWith(from + QLatin1Char('/'))))
            continue;
        if (std::any_of(changes.movedBins.cbegin(), changes.movedBins.cend(),
                [&b](const Bin& m) { return m.id == b.id; }))
            continue;
        Bin moved = b;
        moved.folder = to + b.folder.mid(from.size());
        if (moved.name == QFileInfo(b.folder).fileName())
            moved.name = QFileInfo(moved.folder).fileName();
        changes.movedBins.append(moved);
        changes.oldBins.append(b);
    }
    // What was removed from the old subfolder stays removed under the new one.
    const QString oldRelative = from.mid(root.folder.size() + 1);
    const QString newRelative = to.mid(root.folder.size() + 1);
    QStringList excluded = root.excluded;
    bool changed = false;
    for (QString& e : excluded) {
        if (e == oldRelative || e.startsWith(oldRelative + QLatin1Char('/'))) {
            e = newRelative + e.mid(oldRelative.size());
            changed = true;
        }
    }
    if (changed)
        changes.excluded.append({root.id, excluded});
}

} // namespace

FolderLinks* FolderLinks::of(const AppContext& ctx)
{
    FolderLinks* links = ctx.project->findChild<FolderLinks*>(Qt::FindDirectChildrenOnly);
    return links ? links : new FolderLinks(ctx);
}

void FolderLinks::setTimingForTests(int settleMs, int debounceMs)
{
    g_settleMs = settleMs;
    g_debounceMs = debounceMs;
    if (!kWatchFolders)
        g_pollMs = 2 * settleMs;
}

void FolderLinks::setConfirmForTests(std::function<bool(int)> confirm)
{
    confirmHandler() = std::move(confirm);
}

FolderLinks::FolderLinks(const AppContext& ctx)
    : QObject(ctx.project)
    , m_project(ctx.project)
    , m_store(ctx.mediaStore)
{
    m_timer.setSingleShot(true);
    connect(&m_timer, &QTimer::timeout, this, [this] {
        m_polled = false;
        startScan();
    });
    m_poll.setInterval(g_pollMs);
    connect(&m_poll, &QTimer::timeout, this, [this] {
        if (m_timer.isActive() || m_busy || m_scan.isRunning())
            return;
        m_polled = true;
        startScan();
    });
    connect(&m_watcher, &QFileSystemWatcher::directoryChanged, this, &FolderLinks::scheduleSync);
    connect(&m_scan, &QFutureWatcher<QVector<folderlink::Scan>>::finished, this,
        &FolderLinks::scanned);
    connect(&m_probe, &QFutureWatcher<QList<PreparedMedia>>::finished, this,
        &FolderLinks::probeDone);
    connect(m_project->mediaPool(), &MediaPool::changed, this, &FolderLinks::poolChanged);
    connect(m_project, &Project::projectReset, this, &FolderLinks::projectReset);
    // Files changed in place, and network folders, are not always reported.
    connect(qApp, &QGuiApplication::applicationStateChanged, this, [this](Qt::ApplicationState s) {
        if (s == Qt::ApplicationActive)
            scheduleSync();
    });
    poolChanged();
}

void FolderLinks::scheduleSync()
{
    if (!m_links.isEmpty() && (!m_timer.isActive() || m_timer.remainingTime() > g_debounceMs))
        m_timer.start(g_debounceMs);
}

void FolderLinks::poolChanged()
{
    QString now;
    for (const Bin& b : folderlink::links(m_project->mediaPool()->bins()))
        now += b.id + QLatin1Char('\n') + b.folder + QLatin1Char('\n') // and what stays away
            + b.excluded.join(QLatin1Char('\n')) + QLatin1Char('\n');
    if (now == m_links)
        return;
    m_links = now;
    if (now.isEmpty()) {
        m_timer.stop();
        m_pending.clear();
        watch({});
    } else {
        scheduleSync();
    }
}

void FolderLinks::projectReset()
{
    ++m_generation;
    m_pending.clear();
    m_failed.clear();
    m_declined.clear();
    m_lastScans.clear();
    m_links.clear(); // scan the new project even with the same links
    poolChanged();
}

void FolderLinks::startScan()
{
    if (m_busy || m_scan.isRunning()) {
        m_again = true;
        return;
    }
    const QVector<Bin> links = folderlink::links(m_project->mediaPool()->bins());
    if (links.isEmpty())
        return;
    m_scanGeneration = m_generation;
    m_scan.setFuture(QtConcurrent::run(&scanFolders, links, importableExtensions()));
}

void FolderLinks::watch(const QVector<folderlink::Scan>& scans)
{
    QSet<QString> wanted;
    bool unwatched = false;
    for (const folderlink::Scan& scan : scans) {
        unwatched = unwatched || !scan.ok; // an unplugged drive may come back
        unwatched = unwatched || !kWatchFolders;
        if (!kWatchFolders)
            continue;
        for (const QString& dir : scan.dirs)
            wanted.insert(dir);
    }
    const QStringList watched = m_watcher.directories();
    QStringList gone;
    for (const QString& dir : watched) {
        if (!wanted.remove(dir))
            gone.append(dir);
    }
    if (!gone.isEmpty())
        m_watcher.removePaths(gone);
    // Out of watches (inotify limit): the folders are looked at now and then instead.
    if (!wanted.isEmpty() && !m_watcher.addPaths(wanted.values()).isEmpty())
        unwatched = true;
    if (!unwatched)
        m_poll.stop();
    else if (!m_poll.isActive())
        m_poll.start();
}

bool FolderLinks::settled(const folderlink::File& file)
{
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    Seen& seen = m_pending[file.path];
    if (seen.size != file.size || seen.modifiedMs != file.modifiedMs) {
        seen = {file.size, file.modifiedMs, now};
        return false;
    }
    return now - seen.sinceMs >= g_settleMs;
}

bool FolderLinks::confirmMany(const QVector<folderlink::File>& files)
{
    const int count = int(files.size());
    if (confirmHandler())
        return confirmHandler()(count);
    return QMessageBox::question(QApplication::activeWindow(), tr("Linked Folder"),
               tr("The linked folder has %1 new media files. Import them all?").arg(count))
        == QMessageBox::Yes;
}

void FolderLinks::scanned()
{
    if (m_scanGeneration != m_generation) {
        scheduleSync();
        return;
    }
    if (m_project->isEditing()) { // a drag in progress: later
        m_timer.start(g_debounceMs);
        return;
    }
    const QVector<folderlink::Scan> scans = m_scan.result();
    if (m_polled && !m_waiting && scans == m_lastScans)
        return; // a regular look that found nothing new
    m_lastScans = scans;
    MediaPool* pool = m_project->mediaPool();
    watch(scans);
    pool->recheckOffline(); // deleted files stay in the project, offline
    folderlink::Findings found = folderlink::compare(pool->state(), scans);

    // Only files that are complete.
    bool waiting = false;
    const auto ready = [this, &waiting](const folderlink::File& f) {
        const auto failed = m_failed.constFind(f.path);
        if (m_declined.contains(f.path)
            || (failed != m_failed.cend() && *failed == qMakePair(f.size, f.modifiedMs)))
            return false;
        const bool done = settled(f);
        waiting = waiting || !done;
        return done;
    };
    const qsizetype newFiles = std::count_if(found.added.cbegin(), found.added.cend(),
        [this](const folderlink::File& f) { return !m_declined.contains(f.path); });
    QVector<folderlink::File> added;
    for (const folderlink::File& f : std::as_const(found.added)) {
        if (ready(f))
            added.append(f);
    }
    // Many at once: ask once they are all there.
    if (newFiles > kAskAbove) {
        if (added.size() < newFiles) {
            added.clear();
        } else {
            m_busy = true;
            const bool yes = confirmMany(added);
            m_busy = false;
            if (m_scanGeneration != m_generation || m_project->isEditing()) {
                scheduleSync();
                return;
            }
            if (!yes) {
                for (const folderlink::File& f : std::as_const(added))
                    m_declined.insert(f.path);
                added.clear();
            }
        }
    }
    found.added = added;
    found.moved.removeIf([&](const folderlink::Seen& s) { return !ready(s.file); });
    found.changed.removeIf([&](const folderlink::Seen& s) { return !ready(s.file); });

    m_waiting = waiting;
    m_found = found;
    m_busy = true;
    const QStringList paths = probePaths();
    if (paths.isEmpty()) {
        import({});
        finish();
    } else {
        m_probe.setFuture(QtConcurrent::run([paths] { return MediaPool::prepareFiles(paths); }));
    }
}

QStringList FolderLinks::probePaths() const
{
    QStringList paths;
    for (const folderlink::File& f : m_found.added)
        paths.append(f.path);
    for (const folderlink::Seen& s : m_found.changed)
        paths.append(s.file.path);
    return paths;
}

void FolderLinks::probeDone()
{
    if (m_scanGeneration == m_generation && !m_project->isEditing())
        import(m_probe.result());
    else
        m_waiting = true;
    finish();
}

void FolderLinks::finish()
{
    m_busy = false;
    if (m_again || m_waiting) {
        m_again = false;
        m_timer.start(std::max(g_settleMs, g_debounceMs));
    }
}

void FolderLinks::import(const QList<PreparedMedia>& prepared)
{
    MediaPool* pool = m_project->mediaPool();
    const folderlink::Findings& found = m_found;
    const QStringList paths = probePaths();
    // A single-file project copies the good ones in.
    QStringList stored = paths;
    if (m_store && m_store->storesMedia()) {
        QStringList good;
        for (qsizetype i = 0; i < prepared.size(); ++i) {
            if (prepared.at(i).ok)
                good.append(paths.at(i));
        }
        const QStringList sources = good;
        if (!good.isEmpty() && !m_store->storeMedia(good, QApplication::activeWindow())) {
            for (const QString& path : sources)
                m_declined.insert(path);
            return;
        }
        for (qsizetype i = 0, k = 0; i < prepared.size(); ++i) {
            if (prepared.at(i).ok)
                stored[i] = good.value(k++, paths.at(i));
        }
    }
    if (m_scanGeneration != m_generation || m_project->isEditing())
        return; // the next look finds them again

    const QVector<Bin> bins = pool->bins();
    const QVector<Bin> links = folderlink::links(bins);
    const auto rootOf = [&links](const QString& id) -> const Bin* {
        for (const Bin& b : links) {
            if (b.id == id)
                return &b;
        }
        return nullptr;
    };
    folderlink::Changes changes;
    const auto seenAt = [](MediaItem& item, const folderlink::File& f) {
        item.linkSource = f.path;
        item.linkSize = f.size;
        item.linkModifiedMs = f.modifiedMs;
    };
    bool mediaChanged = false;

    // Renamed or moved: the item (and so its clips) stays.
    for (const folderlink::Seen& s : found.moved) {
        const MediaItem* m = pool->item(s.itemId);
        if (m && rootOf(s.file.linkId))
            moveBins(*rootOf(s.file.linkId), QFileInfo(folderlink::sourceOf(*m)).path(),
                QFileInfo(s.file.path).path(), bins, changes);
    }
    for (const folderlink::Seen& s : found.moved) {
        const MediaItem* m = pool->item(s.itemId);
        const Bin* root = rootOf(s.file.linkId);
        if (!m || !root)
            continue;
        folderlink::Update u {*m, *m};
        const QString oldSource = folderlink::sourceOf(*m);
        if (m->path == oldSource) {
            u.after.path = u.after.info.path = s.file.path;
            u.after.fileModifiedMs = s.file.modifiedMs;
            mediaChanged = true;
        }
        if (m->name == QFileInfo(oldSource).fileName())
            u.after.name = QFileInfo(s.file.path).fileName();
        seenAt(u.after, s.file);
        // It follows into the other subfolder's bin unless the user filed it elsewhere.
        const QString oldDir = QFileInfo(oldSource).path();
        const Bin* home = pool->bin(m->binId);
        const QString newDir = QFileInfo(s.file.path).path();
        const bool binMoved = std::any_of(changes.movedBins.cbegin(), changes.movedBins.cend(),
            [m](const Bin& b) { return b.id == m->binId; });
        if (!binMoved && home && home->folder == oldDir && oldDir != newDir)
            u.after.binId = binFor(*root, newDir, bins, changes);
        changes.updates.append(u);
    }

    for (const folderlink::Seen& s : found.adopted) {
        const MediaItem* m = pool->item(s.itemId);
        if (!m)
            continue;
        folderlink::Update u {*m, *m};
        seenAt(u.after, s.file);
        changes.updates.append(u);
    }

    qsizetype i = 0;
    QSet<QString> storedNow;
    for (const folderlink::File& f : found.added) {
        const PreparedMedia& p = prepared.at(i);
        const QString path = stored.at(i++);
        const Bin* root = rootOf(f.linkId);
        if (!p.ok) {
            m_failed.insert(f.path, {f.size, f.modifiedMs});
            continue;
        }
        if (!root)
            continue;
        // The single-file project had this content already.
        if (const MediaItem* m = pool->itemByPath(path)) {
            folderlink::Update u {*m, *m};
            seenAt(u.after, f);
            changes.updates.append(u);
            continue;
        }
        if (storedNow.contains(path)) {
            m_declined.insert(f.path);
            continue;
        }
        storedNow.insert(path);
        MediaItem item = p.item;
        item.id = newId();
        item.name = QFileInfo(f.path).fileName();
        item.addedMs = QDateTime::currentMSecsSinceEpoch();
        if (path != item.path) {
            item.path = item.info.path = path;
            item.fileModifiedMs = MediaPool::modifiedMsOf(path);
        }
        seenAt(item, f);
        item.binId = binFor(*root, QFileInfo(f.path).path(), bins, changes);
        changes.newItems.append({root->id, item});
    }

    for (const folderlink::Seen& s : found.changed) {
        const PreparedMedia& p = prepared.at(i);
        const QString path = stored.at(i++);
        const MediaItem* m = pool->item(s.itemId);
        if (!p.ok) {
            m_failed.insert(s.file.path, {s.file.size, s.file.modifiedMs});
            continue;
        }
        if (!m || m->kind != p.item.kind)
            continue;
        folderlink::Update u {*m, *m};
        u.after.path = path;
        u.after.info = p.item.info;
        u.after.info.path = path;
        u.after.cues = p.item.cues;
        u.after.fileModifiedMs
            = path == s.file.path ? s.file.modifiedMs : MediaPool::modifiedMsOf(path);
        seenAt(u.after, s.file);
        changes.updates.append(u);
        mediaChanged = true;
    }

    for (const folderlink::File& f : found.added)
        m_pending.remove(f.path);
    if (changes.isEmpty())
        return;
    pool->mergeLinked(changes);
    m_project->amendPoolHistory(
        [&changes](MediaPoolState& state) { folderlink::apply(state, changes); }, mediaChanged);
    qCInfo(lcFolderLinks) << "linked folders:" << changes.newItems.size() << "new,"
                          << changes.updates.size() << "updated";
}

} // namespace kk
