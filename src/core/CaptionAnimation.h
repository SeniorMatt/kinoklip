// SPDX-License-Identifier: GPL-3.0-or-later
// CaptionAnimation — animated caption styles as data (spec section 258): the style keys, the
// words of a caption with their timing (transcription word times or an even spread weighted by
// word length), re-chunking into short social-media lines and the ASS karaoke text of a caption.
// No drawing here: render/CaptionAnimator.cpp turns this into pictures.
#pragma once

#include "core/TimelineData.h"

#include <QColor>
#include <QString>
#include <QStringList>
#include <QVector>

#include <cstdint>

namespace kk::subtitles {

/// The animated caption styles (Style choice of a subtitle track or of a caption with its own
/// style). None is the plain caption of every older project.
enum class CaptionAnim {
    None,
    WordHighlight, ///< the word being said changes colour or gets a box
    WordByWord, ///< words appear one at a time
    PopIn, ///< each chunk scales in with overshoot
    Typewriter, ///< letters appear one at a time
    Bounce, ///< each word drops in and bounces
    FadeUp, ///< each chunk fades in while rising
    KaraokeFill ///< a fill sweeps across the words
};

/// Stable ids of the Style choice: "none", "wordHighlight", "wordByWord", "popIn", "typewriter",
/// "bounce", "fadeUp", "karaokeFill".
[[nodiscard]] QString captionAnimId(CaptionAnim anim);
/// The style of an id; None for an unknown or empty one.
[[nodiscard]] CaptionAnim captionAnimFromId(const QString& id);
[[nodiscard]] QStringList captionAnimIds();

// ---- Style keys (statics of the track style / of a caption with its own style) ----
/// static choice, see captionAnimId(); absent = "none"
inline const QString AnimStyle = QStringLiteral("animStyle");
/// static colour of the highlighted / filled word; default kDefaultHighlight
inline const QString AnimColor = QStringLiteral("animColor");
/// static bool: the highlighted word gets a box in AnimColor instead of changing colour
inline const QString AnimBox = QStringLiteral("animBox");
/// number, percent: the biggest size of Pop In (overshoot) and the height of Bounce; default 120
inline const QString AnimScale = QStringLiteral("animScale");
/// static choice "linear" | "easeIn" | "easeOut" | "easeInOut"; default "easeOut"
inline const QString AnimEase = QStringLiteral("animEase");
/// number: words per line (0 = the lines as written); default 0
inline const QString WordsPerLine = QStringLiteral("animWordsPerLine");
/// number: lines shown at once when WordsPerLine > 0; default 2
inline const QString MaxLines = QStringLiteral("animMaxLines");
/// Caption only, static string: word times "startMs-endMs startMs-endMs ..." relative to the
/// caption's start, one pair per word (as a transcription gives them). Unusable lists (wrong
/// count, going backwards) are ignored.
inline const QString WordTimes = QStringLiteral("subWordTimes");
/// Descriptor id of the inspector group (category ClipProperties, storage "title").
inline const QString AnimGroup = QStringLiteral("builtin.subtitle_animation");

inline const QColor kDefaultHighlight(0xFF, 0xD6, 0x0A);
inline constexpr double kDefaultAnimScale = 120.0;
inline constexpr double kDefaultWordsPerLine = 0.0;
inline constexpr double kDefaultMaxLines = 2.0;
/// Length of the intro of Pop In, Fade Up and Bounce (microseconds).
inline constexpr int64_t kIntroUs = 250000;

/// Everything the animation needs, resolved through the caption (own style) -> track chain.
struct AnimParams
{
    CaptionAnim anim = CaptionAnim::None;
    QColor highlight = kDefaultHighlight;
    bool box = false;
    double scalePercent = kDefaultAnimScale;
    QString ease = QStringLiteral("easeOut");
    int wordsPerLine = 0;
    int maxLines = 2;
};
[[nodiscard]] AnimParams animParams(const ClipData& caption, const TrackData* track);

/// One word of a caption: its time inside the caption (µs from the caption's start).
struct CaptionWord
{
    QString text;
    int64_t startUs = 0;
    int64_t endUs = 0;
    friend bool operator==(const CaptionWord&, const CaptionWord&) = default;
};

/// The words of @p text (split at white space, line breaks included) with their times inside a
/// caption of @p durationUs: from @p wordTimes when it holds one usable pair per word, else
/// spread over the duration in proportion to length (letters + 1 per word).
[[nodiscard]] QVector<CaptionWord> wordTimings(
    const QString& text, const QString& wordTimes, int64_t durationUs);
/// "0-320 320-610 ..." for @p words (what WordTimes stores) and back (empty list when invalid).
[[nodiscard]] QString formatWordTimes(const QVector<CaptionWord>& words);
[[nodiscard]] QVector<std::pair<int64_t, int64_t>> parseWordTimes(const QString& spec);

/// What is shown at one moment: a short text of one or more lines with its words.
struct CaptionChunk
{
    QString text; ///< lines joined with '\n'
    QVector<CaptionWord> words; ///< the words of the chunk, times inside the caption
    QVector<int> begin; ///< UTF-16 offset of every word in text
    QVector<int> line; ///< line of every word
    int64_t startUs = 0; ///< shown from here ...
    int64_t endUs = 0; ///< ... until here (the next chunk's start; the caption's end for the last)
};

/// Cuts a caption into chunks of @p maxLines lines with @p wordsPerLine words each; the first
/// chunk starts with the caption, the others with their first word, each ends where the next
/// begins. @p wordsPerLine <= 0 keeps the text as written: one chunk, its lines unchanged.
[[nodiscard]] QVector<CaptionChunk> chunkCaption(
    const QString& text, const QVector<CaptionWord>& words, int wordsPerLine, int maxLines,
    int64_t durationUs);
/// The chunk shown at @p timeUs (inside the caption): the last one that has started.
[[nodiscard]] const CaptionChunk& chunkAt(const QVector<CaptionChunk>& chunks, int64_t timeUs);

/// Index of the word being said at @p timeUs in @p chunk: the last that has started, -1 before
/// the first.
[[nodiscard]] int currentWord(const CaptionChunk& chunk, int64_t timeUs);

/// Easing of 0..1: "linear", "easeIn" (p^2), "easeOut", "easeInOut" (smoothstep).
[[nodiscard]] double ease(const QString& kind, double p);

/// The caption as ASS dialogue text with karaoke tags ({\kf<centiseconds>} per word, {\k} for
/// Word Highlight) in the highlight colour; empty for the other styles. Line breaks of the
/// chunking are \N. @p base is the colour of the words not sung yet.
[[nodiscard]] QString assKaraokeText(const ClipData& caption, const TrackData* track,
    const QString& text, int64_t durationUs, const QColor& base);

} // namespace kk::subtitles
