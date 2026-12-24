// SPDX-License-Identifier: GPL-3.0-or-later
// MediaTransfer — File > Media Management: copies, moves or transcodes the media of a project,
// of chosen timelines or of chosen media pool clips into a folder, all of it or only what is
// used, trimmed with handles, and gives the project document that uses the new files. It works
// on a saved document; the open project changes only when the caller applies the result.
//
// The originals are safe: nothing is overwritten, every copy is read back and compared by
// checksum, and "move" removes a source only after every copy was verified and the project was
// saved with the new paths (removeOriginals()). A cancelled or failed run removes what it wrote.
#pragma once

#include "pack/MediaSelection.h"

#include <QByteArray>
#include <QString>
#include <QStringList>
#include <QVector>

namespace kk {
class Compositor;
}

namespace kk::transfer {

enum class Action {
    Copy,
    Move, ///< copy, verify, then remove the originals (always relinks, never trims)
    Transcode, ///< video is rendered to an intermediate format; the rest is copied
};

struct Options
{
    Action action = Action::Copy;
    /// timelines / items (both empty = the entire project), usedOnly, trim and handleFrames.
    pack::SelectionOptions selection;
    bool relink = true; ///< the returned document uses the new files
    QString format = QStringLiteral("prores_proxy"); ///< IntermediateFormat id (Transcode)
    QString folder; ///< destination
    /// Renders a transcode; create it on the GUI thread. Null = run() makes its own (then run()
    /// must be on the GUI thread).
    Compositor* compositor = nullptr;
    /// Other project files: a move keeps the originals they use.
    QStringList otherProjects;
};

struct PlannedItem
{
    QString id;
    QString name;
    QStringList files; ///< the source files (every frame of a sequence)
    qint64 bytes = 0;
    qint64 bytesAfter = 0; ///< an estimate
};

struct Plan
{
    QVector<PlannedItem> items;
    qint64 bytes = 0;
    qint64 bytesAfter = 0;
    int offline = 0; ///< items in scope whose file is missing
};

[[nodiscard]] Plan plan(const QByteArray& projectJson, const QString& baseDir, const Options& options);

/// An original a move may remove, as it was when its copy was verified.
struct Original
{
    QString file;
    QString copy;
    qint64 size = 0;
    qint64 modified = 0;
};

struct Result
{
    pack::Status status = pack::Status::Failed;
    QString error;
    QByteArray json; ///< the relinked document (empty without relink)
    QStringList written; ///< files in the destination
    QVector<Original> originals; ///< what a move may remove (removeOriginals())
    QStringList removed; ///< originals removed by a move
    QStringList notes;
    qint64 bytes = 0; ///< size of the sources
    qint64 bytesAfter = 0; ///< size of what was written
};

Result run(const QByteArray& projectJson, const QString& baseDir, const Options& options,
    const pack::Progress& progress = {});

/// The last step of a move, once the project is saved with the new paths: removes the
/// originals, keeping any that changed since or whose copy did.
void removeOriginals(Result& result);

} // namespace kk::transfer
