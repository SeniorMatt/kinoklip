// SPDX-License-Identifier: GPL-3.0-or-later
// ScriptMatch — a timeline from a script (spec 390): finds where the lines of a written script are
// said in the transcripts of media pool clips and puts those takes in script order, the best take
// on track 1 and the others above it, disabled. Pure logic; plain text matching, no model.
#pragma once

#include "core/TimelineData.h"
#include "core/Transcripts.h"

#include <QStringList>
#include <QVector>

namespace kk::script {

/// The spoken lines of a script file, one entry per sentence. @p suffix picks the format ("srt",
/// "fountain", anything else = plain text). Sentences of fewer than three words stay with their
/// neighbour in the same paragraph.
[[nodiscard]] QStringList parseScript(const QString& content, const QString& suffix);

/// The text of a script file's bytes: UTF-8 or UTF-16 (byte order mark), else Latin-1.
[[nodiscard]] QString decodeScript(const QByteArray& bytes);

/// The comparable words of a text: lower case, no punctuation, hyphenated words split.
[[nodiscard]] QStringList matchWords(const QString& text);

/// One recording to search: the transcript of one audio stream of a media item.
struct Source
{
    QString mediaId;
    QString name;
    int audioStream = 0;
    bool hasVideo = false;
    bool hasAudio = true;
    int64_t durationUs = 0; ///< 0 = unknown
    QVector<TranscriptWord> words;
};

/// One place where a line is said.
struct Take
{
    int source = 0; ///< index into the sources
    int firstWord = 0; ///< index into Source::words
    int lastWord = 0;
    double score = 0.0; ///< 1 = every word as written
};

/// The takes of every line, the best one first (highest score; of equally good ones the last one
/// recorded). An empty list: the line is not said. A word belongs to the takes of one line only;
/// lines with the same words share their takes.
[[nodiscard]] QVector<QVector<Take>> matchTakes(
    const QStringList& lines, const QVector<Source>& sources);

struct BuildOptions
{
    QString name;
    Rational fps {25, 1};
    int width = 1920;
    int height = 1080;
    bool gaps = true; ///< leave room for a line that is not said, not only a marker
    QString missingName; ///< name of the marker of such a line
};

/// The timeline: the lines in script order, each with its best take on V1 / A1 and the others on
/// the tracks above, disabled. A line without a take gets a marker with its text (and a gap).
[[nodiscard]] TimelineData buildTimeline(const QStringList& lines,
    const QVector<QVector<Take>>& takes, const QVector<Source>& sources,
    const BuildOptions& options);

} // namespace kk::script
