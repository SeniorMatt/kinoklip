// SPDX-License-Identifier: GPL-3.0-or-later
// TranscriptEdit — edit a video by editing its text. Pure logic: the words of the timeline (derived
// from the media transcripts and the clips' source ranges and speed) and the cuts that removing,
// moving or copying words makes.
//
// How it follows open-source editors: Kdenlive's speech editor (src/dialogs/textbasededit.cpp)
// shows silences as items of their own in the text, which can be selected and deleted like words;
// auto-editor keeps a margin of silence around speech when it cuts. Both are done here: pauses are
// tokens, and a cut keeps kCutMarginSeconds of the silence next to every word that stays.
#pragma once

#include "core/EditOps.h"
#include "core/MediaItem.h"
#include "core/TimelineData.h"

#include <QStringList>
#include <QVector>

#include <functional>

namespace kk::textedit {

/// Silence kept beside a word that stays, when there is that much.
inline constexpr double kCutMarginSeconds = 0.08;

/// One item of the timeline's text, in time order.
struct Token
{
    enum class Kind {
        Word,
        Pause, ///< silence at least Options::pauseSeconds long between two words
        Missing ///< a clip whose media has no (usable) transcript
    };
    Kind kind = Kind::Word;
    double start = 0.0; ///< timeline frames, not rounded
    double end = 0.0;
    QString text; ///< the word; Missing: the clip's name
    quint64 clipId = 0;
    TrackRef track;
    QString mediaId;
    int stream = 0;
    int wordIndex = -1; ///< into the media transcript's words
    bool paragraph = false; ///< a new paragraph starts here
    bool stale = false; ///< Missing: there is a transcript, but the file changed since
};

struct Options
{
    double pauseSeconds = 1.0; ///< shorter silences make no Pause token
};

using ItemLookup = std::function<const MediaItem*(const QString& mediaId)>;

/// The text of the audio tracks of @p data (enabled clips on unmuted tracks). The same sound on two
/// tracks (dual mono) is listed once.
[[nodiscard]] QVector<Token> timelineTokens(
    const TimelineData& data, const ItemLookup& items, const Options& options = {});

/// Frames [in, out) to remove, for the tokens [first, last].
struct Range
{
    int64_t in = 0;
    int64_t out = 0;
    int first = 0;
    int last = 0;
};

/// The cut for deleting the tokens [first, last]: on frame boundaries, in the silence around the
/// words where there is some; whole clips when nothing of their speech stays.
[[nodiscard]] Range cutRange(
    const TimelineData& data, const QVector<Token>& tokens, int first, int last);

/// The tracks a cut of @p range works on: those of its tokens and of linked clips. False when
/// one of them is locked.
bool rangeTracks(const TimelineData& data, const QVector<Token>& tokens, const Range& range,
    std::vector<TrackRef>* tracks);

/// Ripple deletes every range (overlapping ones are joined) on its tracks and every sync-locked
/// track, from the last to the first. Ranges on locked tracks are skipped. Returns how many cuts
/// were made.
int removeRanges(TimelineData& data, const QVector<Token>& tokens, QVector<Range> ranges);

/// The part of the timeline in @p range on the tracks a cut would remove (for Copy and Cut).
[[nodiscard]] editops::Clipboard copyTokens(
    const TimelineData& data, const QVector<Token>& tokens, const Range& range);

/// Runs of consecutive words (indices first..last) that are in @p fillers (words or phrases;
/// case and punctuation do not count).
[[nodiscard]] QVector<std::pair<int, int>> fillerRuns(
    const QVector<Token>& tokens, const QStringList& fillers);

/// The default filler words of a language (ISO 639-1; unknown = English).
[[nodiscard]] QStringList defaultFillers(const QString& language);

/// Lower case without punctuation.
[[nodiscard]] QString normalizedWord(const QString& word);

/// Cuts that shorten every silence longer than @p seconds between two words to the margins. Only
/// the sound of clips with words is cut: other clips between two words are left alone.
[[nodiscard]] QVector<Range> pauseRanges(
    const TimelineData& data, const QVector<Token>& tokens, double seconds);

} // namespace kk::textedit
