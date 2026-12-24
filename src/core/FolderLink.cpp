// SPDX-License-Identifier: GPL-3.0-or-later
// FolderLink implementation: comparing a linked folder with the pool.
#include "core/FolderLink.h"

#include <QDir>
#include <QFileInfo>
#include <QHash>

#include <algorithm>

namespace kk::folderlink {

namespace {

bool isRoot(const Bin& b)
{
    return !b.folder.isEmpty() && b.linkId == b.id;
}

/// @p path relative to @p folder, empty when it is not inside it.
QString relativeIn(const QString& folder, const QString& path)
{
    QString prefix = cleanFolder(folder);
    if (!prefix.endsWith(QLatin1Char('/')))
        prefix += QLatin1Char('/');
    const QString clean = cleanFolder(path);
    return key(clean).startsWith(key(prefix)) ? clean.mid(prefix.size()) : QString();
}

void exclude(QVector<Bin>& bins, const QString& path, const QString& onlyLink = {})
{
    for (Bin& b : bins) {
        if (!isRoot(b) || (!onlyLink.isEmpty() && b.id != onlyLink))
            continue;
        const QString relative = relativeIn(b.folder, path);
        if (!relative.isEmpty() && !b.excluded.contains(relative))
            b.excluded.append(relative);
    }
}

const Bin* find(const QVector<Bin>& bins, const QString& id)
{
    for (const Bin& b : bins) {
        if (b.id == id)
            return &b;
    }
    return nullptr;
}

} // namespace

QString cleanFolder(const QString& folder)
{
    return QDir::cleanPath(QDir::fromNativeSeparators(folder));
}

QString key(const QString& path)
{
#if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
    return path.toCaseFolded();
#else
    return path;
#endif
}

QString sourceOf(const MediaItem& item)
{
    return item.linkSource.isEmpty() ? item.path : item.linkSource;
}

QVector<Bin> links(const QVector<Bin>& bins)
{
    QVector<Bin> out;
    for (const Bin& b : bins) {
        if (isRoot(b))
            out.append(b);
    }
    return out;
}

void noteRemovedItem(QVector<Bin>& bins, const MediaItem& item)
{
    if (item.isTimeline() || item.path.isEmpty())
        return;
    exclude(bins, sourceOf(item));
}

void noteRemovedBin(QVector<Bin>& bins, const Bin& bin)
{
    if (bin.folder.isEmpty() || bin.linkId == bin.id)
        return;
    const QString folder = bin.folder; // a copy: exclude() changes bins
    const QString link = bin.linkId;
    exclude(bins, folder, link);
}

bool isExcluded(const Bin& root, const QString& path)
{
    const QString relative = key(relativeIn(root.folder, path));
    for (const QString& e : root.excluded) {
        const QString gone = key(e);
        if (relative == gone || relative.startsWith(gone + QLatin1Char('/')))
            return true;
    }
    return false;
}

Findings compare(const MediaPoolState& state, const QVector<Scan>& scans)
{
    Findings out;
    QHash<QString, const MediaItem*> known; // by source and by path
    for (const MediaItem& m : state.items) {
        if (m.isTimeline() || m.path.isEmpty())
            continue;
        known.insert(key(m.path), &m);
        if (!m.linkSource.isEmpty())
            known.insert(key(m.linkSource), &m);
    }
    QSet<QString> onDisk;
    QVector<File> unknown;
    for (const Scan& scan : scans) {
        const Bin* root = find(state.bins, scan.linkId);
        if (!scan.ok || !root)
            continue;
        for (const File& f : scan.files) {
            const QString k = key(f.path);
            if (onDisk.contains(k)) // two links over the same folder: the first one takes it
                continue;
            onDisk.insert(k);
            const MediaItem* m = known.value(k);
            if (!m) {
                if (!isExcluded(*root, f.path))
                    unknown.append(f);
            } else if (m->linkSize <= 0) {
                const bool stale = key(m->path) == k && m->fileModifiedMs > 0
                    && m->fileModifiedMs != f.modifiedMs;
                (stale ? out.changed : out.adopted).append({m->id, f});
            } else if (key(sourceOf(*m)) == k
                && (m->linkSize != f.size || m->linkModifiedMs != f.modifiedMs)) {
                out.changed.append({m->id, f});
            }
        }
    }
    // Items of a linked folder whose file is gone: a new file with the same size and time is
    // that file under another name.
    QVector<const MediaItem*> missing;
    for (const MediaItem& m : state.items) {
        if (m.isTimeline() || m.linkSize <= 0)
            continue;
        const QString source = sourceOf(m);
        const bool linked = std::any_of(scans.cbegin(), scans.cend(), [&source](const Scan& s) {
            return s.ok && !relativeIn(s.folder, source).isEmpty();
        });
        if (linked && !onDisk.contains(key(source)) && !QFileInfo::exists(source))
            missing.append(&m);
    }
    const auto same = [](const MediaItem* m, const File& f) {
        return m->linkSize == f.size && m->linkModifiedMs == f.modifiedMs;
    };
    QSet<QString> taken;
    for (const bool byName : {true, false}) {
        for (qsizetype i = 0; i < unknown.size();) {
            const File& f = unknown.at(i);
            const MediaItem* match = nullptr;
            int items = 0;
            for (const MediaItem* m : std::as_const(missing)) {
                if (taken.contains(m->id) || !same(m, f)
                    || (byName
                        && QFileInfo(sourceOf(*m)).fileName() != QFileInfo(f.path).fileName()))
                    continue;
                match = m;
                ++items;
            }
            // Without the name to go by, only an unmistakable pair counts.
            const bool alone = byName
                || std::count_if(unknown.cbegin(), unknown.cend(),
                       [&](const File& o) { return o.size == f.size && o.modifiedMs == f.modifiedMs; })
                    == 1;
            if (!match || (!byName && (items != 1 || !alone))) {
                ++i;
                continue;
            }
            taken.insert(match->id);
            out.moved.append({match->id, f});
            unknown.removeAt(i);
        }
    }
    out.added = unknown;
    return out;
}

void apply(MediaPoolState& state, const Changes& changes)
{
    const auto root = [&state](const QString& id) -> const Bin* {
        const Bin* b = find(state.bins, id);
        return b && isRoot(*b) ? b : nullptr;
    };
    for (qsizetype i = 0; i < changes.movedBins.size(); ++i) {
        for (Bin& b : state.bins) {
            const Bin& moved = changes.movedBins.at(i);
            const Bin& old = changes.oldBins.at(i);
            if (b.id != moved.id || b.folder != old.folder)
                continue;
            b.folder = moved.folder;
            if (b.name == old.name)
                b.name = moved.name;
        }
    }
    for (const Exclusion& e : changes.excluded) {
        for (Bin& b : state.bins) {
            if (b.id == e.linkId && isRoot(b))
                b.excluded = e.excluded;
        }
    }
    for (Bin b : changes.newBins) {
        const Bin* link = root(b.linkId);
        if (!link || find(state.bins, b.id) || isExcluded(*link, b.folder))
            continue;
        if (!find(state.bins, b.parentId))
            b.parentId = b.linkId;
        state.bins.append(b);
    }
    for (const Update& u : changes.updates) {
        for (MediaItem& m : state.items) {
            if (m.id != u.after.id)
                continue;
            if (m.path == u.before.path) {
                m.path = u.after.path;
                m.info = u.after.info;
                m.fileModifiedMs = u.after.fileModifiedMs;
            }
            m.linkSource = u.after.linkSource;
            m.linkSize = u.after.linkSize;
            m.linkModifiedMs = u.after.linkModifiedMs;
            if (m.name == u.before.name)
                m.name = u.after.name;
            if (m.binId == u.before.binId && find(state.bins, u.after.binId))
                m.binId = u.after.binId;
        }
    }
    for (const NewItem& n : changes.newItems) {
        const Bin* link = root(n.linkId);
        if (!link || isExcluded(*link, sourceOf(n.item)))
            continue;
        const bool have = std::any_of(state.items.cbegin(), state.items.cend(),
            [&n](const MediaItem& m) {
                return m.id == n.item.id || m.path == n.item.path
                    || (!m.isTimeline() && key(sourceOf(m)) == key(sourceOf(n.item)));
            });
        if (have)
            continue;
        MediaItem item = n.item;
        if (!find(state.bins, item.binId))
            item.binId = n.linkId;
        state.items.append(item);
    }
}

} // namespace kk::folderlink
