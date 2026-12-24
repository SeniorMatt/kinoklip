// SPDX-License-Identifier: GPL-3.0-or-later
// ProjectMerge — three-way merge of project documents (File > Merge Project Changes): what
// "theirs" changed since the common "base" is brought into "mine". Works on the saved JSON of the
// three (all written by the same Kinoklip, with paths relative to the same folder), on the level
// of timelines, tracks, clips, markers, bins and media. A thing changed on one side only takes
// that side's version; a thing changed differently on both is a conflict, "mine" unless chosen
// otherwise. Clips are merged property group by property group, so "they graded the clip I moved"
// is no conflict. Library only (QtCore), no state.
#pragma once

#include <QByteArray>
#include <QHash>
#include <QList>
#include <QString>
#include <QStringList>

namespace kk::merge {

struct Conflict
{
    QString id; ///< stable for the same three documents
    QString where; ///< "Timeline 1, clip "intro""
    QString mine; ///< what mine did, in words
    QString theirs;
};

/// Conflict id -> take theirs. A conflict not listed keeps mine.
using Choices = QHash<QString, bool>;

struct Result
{
    bool ok = false;
    QString error; ///< a document that cannot be read
    QByteArray document; ///< mine with the merged timelines and media pool
    QList<Conflict> conflicts;
    /// What theirs brings, one line per thing.
    QStringList changes;
};

[[nodiscard]] Result merge(const QByteArray& base, const QByteArray& mine,
    const QByteArray& theirs, const Choices& choices = {});

/// The document of the project file @p file as merge() wants it: loaded and written again with
/// paths relative to the folder of @p as (old formats are upgraded on the way). Empty + @p error
/// when it cannot be read.
[[nodiscard]] QByteArray readDocument(const QString& file, const QString& as, QString* error);

} // namespace kk::merge
