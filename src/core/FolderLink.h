// SPDX-License-Identifier: GPL-3.0-or-later
// FolderLink — a media pool bin that mirrors a folder on the computer (folder -> project only):
// what is new, changed, renamed or moved in the folder compared with the pool, and how that is
// put into a pool state. Reads the file system, never writes to it.
#pragma once

#include "core/MediaItem.h"

#include <QSet>
#include <QStringList>
#include <QVector>

namespace kk::folderlink {

/// A file of a linked folder, as seen on disk.
struct File
{
    QString linkId; ///< the linked bin whose folder holds it
    QString path;
    qint64 size = 0;
    qint64 modifiedMs = 0;

    friend bool operator==(const File&, const File&) = default;
};

/// One look at the folder of a linked bin.
struct Scan
{
    QString linkId;
    QString folder;
    bool ok = false; ///< false: the folder is not there (nothing is concluded from it)
    QStringList dirs; ///< the folder and every subfolder
    QVector<File> files; ///< the media files

    friend bool operator==(const Scan&, const Scan&) = default;
};

/// A known item and the file it now stands for (changed, or renamed / moved).
struct Seen
{
    QString itemId;
    File file;
};

/// The scans compared with the pool.
struct Findings
{
    QVector<File> added; ///< files the pool does not have
    QVector<Seen> moved; ///< a missing item's file under another name (same size and time)
    QVector<Seen> changed; ///< the same file with other content
    QVector<Seen> adopted; ///< already imported, not yet known as a file of the folder
};

struct NewItem
{
    QString linkId;
    MediaItem item; ///< with id, bin and link fields set
};

struct Update
{
    MediaItem before;
    MediaItem after;
};

struct Exclusion
{
    QString linkId;
    QStringList excluded;
};

/// What the pool takes over. Never a removal.
struct Changes
{
    QVector<Bin> newBins; ///< parents before children
    QVector<Bin> movedBins; ///< sub-bins whose subfolder was renamed or moved
    QVector<Bin> oldBins; ///< movedBins as they were, in the same order
    QVector<Exclusion> excluded; ///< removals that moved along with a renamed subfolder
    QVector<NewItem> newItems;
    QVector<Update> updates;

    [[nodiscard]] bool isEmpty() const
    {
        return newBins.isEmpty() && movedBins.isEmpty() && newItems.isEmpty() && updates.isEmpty();
    }
};

/// @p folder cleaned, with '/' separators.
[[nodiscard]] QString cleanFolder(const QString& folder);
/// @p path in the form paths are compared in (Windows and macOS ignore case).
[[nodiscard]] QString key(const QString& path);
/// The file of the folder @p item stands for.
[[nodiscard]] QString sourceOf(const MediaItem& item);
/// The linked bins (not their sub-bins).
[[nodiscard]] QVector<Bin> links(const QVector<Bin>& bins);

/// The user removed @p item / @p bin: every link whose folder holds it remembers that.
void noteRemovedItem(QVector<Bin>& bins, const MediaItem& item);
void noteRemovedBin(QVector<Bin>& bins, const Bin& bin);
/// True if @p path was removed by the user from the link of @p root.
[[nodiscard]] bool isExcluded(const Bin& root, const QString& path);

/// Compares @p scans with @p state (stats the files of items that the scans do not show).
[[nodiscard]] Findings compare(const MediaPoolState& state, const QVector<Scan>& scans);

/// Puts @p changes into an older or newer pool state (the undo history): only where the link
/// exists and the user had not removed the file.
void apply(MediaPoolState& state, const Changes& changes);

} // namespace kk::folderlink
