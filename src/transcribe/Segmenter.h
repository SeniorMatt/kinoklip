// SPDX-License-Identifier: GPL-3.0-or-later
// Segmenter — turns a transcript (phrases with word times) into subtitles: lines of at most N
// characters, one or two lines per subtitle, a new subtitle at a sentence end, a long pause or a
// new phrase, a minimum on-screen time, and the gap between subtitles (Resolve's "Create Subtitles
// from Audio" options: characters per line, single / double line, gap in frames). Pure logic, no
// Qt GUI, no engine: the tests drive it with hand-made transcripts.
//
// Lessons taken from how open-source editors do it (Shotcut's Speech to Text, Subtitle Edit's
// Whisper import): the engine's phrases are only a hint, so words are re-flowed into lines by length;
// sentence ends and pauses decide where a subtitle ends; a word longer than a line (languages
// written without spaces) is cut at the line length.
#pragma once

#include "core/CaptionAnimation.h"
#include "core/Rational.h"
#include "core/Subtitles.h"
#include "transcribe/TranscribeTypes.h"

#include <QVector>

namespace kk::transcribe {

struct LayoutOptions
{
    int maxCharsPerLine = 42; ///< 10 .. 80 in the dialog
    int maxLines = 2; ///< 1 = single line, 2 = double line
    int gapFrames = 0; ///< empty frames kept between two subtitles
    int64_t splitPauseUs = 1'000'000; ///< a pause this long between two words ends the subtitle
    int64_t minDurationUs = 800'000; ///< a subtitle stays at least this long when there is room
};

/// A subtitle with the times of its words (µs from the start of the cue).
struct Cue
{
    int64_t startUs = 0;
    int64_t endUs = 0;
    QString text; ///< lines joined by '\n'
    QVector<subtitles::CaptionWord> words; ///< one per white-space separated word of text
    friend bool operator==(const Cue&, const Cue&) = default;
};

/// Words of @p segment without engine word times: spread over the phrase by length (letters + 1).
[[nodiscard]] QVector<Word> spreadWords(const Segment& segment);

/// The subtitles of @p transcript, in time order, never overlapping.
[[nodiscard]] QVector<Cue> segmentTranscript(const Transcript& transcript, const LayoutOptions& options);

/// Caption clips (no ids) for @p cues, placed with their zero at timeline frame @p startFrame on a
/// timeline of @p fps: nearest frames, at least one frame long, at least @p gapFrames apart (the
/// earlier subtitle is shortened). Each clip carries its word times (CaptionAnimation WordTimes)
/// relative to its own start, so Karaoke Fill / Word Highlight follow the speech. Cues must be in
/// time order (segmentTranscript() gives that).
[[nodiscard]] QVector<ClipData> placeCaptions(
    const QVector<Cue>& cues, Rational fps, int64_t startFrame, int gapFrames);

/// The cues as plain subtitle cues (for exporting them as SRT / VTT).
[[nodiscard]] QVector<SubtitleCue> toSubtitleCues(const QVector<Cue>& cues);

/// With speech detection the engine ends the last word before a silence where the silence ends. The
/// subtitle would hang on the screen all that time, and deleting the word in the Transcript panel
/// would cut the silence too: every word ends after the longest time it can take.
void limitWordLengths(Transcript* transcript);

} // namespace kk::transcribe
