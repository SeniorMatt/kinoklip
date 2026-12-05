// SPDX-License-Identifier: GPL-3.0-or-later
// SubtitleSplit — turns recognised speech into captions that read well (spec 227): the
// Characters per line, Lines and Duration of Create Subtitles from Audio. Pure functions, so the
// rules are tested without a model.
#pragma once

#include "core/Subtitles.h"
#include "transcribe/SpeechRecognizer.h"

#include <QVector>

namespace kk::transcribe {

struct SplitOptions
{
    int charsPerLine = 42; ///< a line is wrapped at a word boundary before it gets longer
    int lines = 2; ///< lines in one caption (1 or 2; more are allowed)
    int64_t maxDurationUs = 6'000'000; ///< a caption is cut at the end of a sentence or word
    int64_t minDurationUs = 700'000; ///< a shorter caption is kept this long if the next one allows
    int64_t gapUs = 40'000; ///< silence left between two captions (one frame at 25 fps)
};

/// Wraps @p text into lines of at most @p charsPerLine characters at word boundaries; a word
/// longer than a line stays whole. Newlines are joined to spaces first.
[[nodiscard]] QStringList wrapLines(const QString& text, int charsPerLine);

/// The captions of @p segments: a segment that does not fit one caption (charsPerLine * lines,
/// or longer than maxDurationUs) is split at word boundaries, preferring the end of a sentence;
/// the time of each part follows its share of the characters. Every caption starts after the
/// previous one ended (minus nothing: overlaps are removed by shortening the earlier one, a gap
/// of gapUs is kept where the audio allows) and has at least one character. Empty text is
/// dropped.
[[nodiscard]] QVector<SubtitleCue> splitIntoCues(
    const QVector<Segment>& segments, const SplitOptions& options);

/// Whisper's languages the dialog offers: code and English name, sorted by name ("auto" first).
struct Language
{
    QString code;
    QString name;
};
[[nodiscard]] QVector<Language> languages();

} // namespace kk::transcribe
