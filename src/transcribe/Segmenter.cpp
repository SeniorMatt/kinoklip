// SPDX-License-Identifier: GPL-3.0-or-later
#include "transcribe/Segmenter.h"

#include <QRegularExpression>

#include <algorithm>
#include <cmath>

namespace kk::transcribe {

QVector<Word> spreadWords(const Segment& s)
{
    const QStringList parts = s.text.split(QRegularExpression(QStringLiteral("\\s+")), Qt::SkipEmptyParts);
    QVector<Word> out;
    int64_t total = 0;
    for (const QString& p : parts)
        total += p.size() + 1;
    if (total == 0)
        return out;
    const int64_t span = std::max<int64_t>(0, s.endUs - s.startUs);
    int64_t used = 0;
    for (const QString& p : parts) {
        const int64_t a = s.startUs + span * used / total;
        used += p.size() + 1;
        const int64_t b = s.startUs + span * used / total;
        out.append({p, a, b});
    }
    return out;
}

namespace {

struct FlatWord
{
    QString text;
    int64_t startUs = 0;
    int64_t endUs = 0;
    int segment = 0;
};

bool endsSentence(const QString& word)
{
    int i = int(word.size()) - 1;
    // Closing quotes and brackets after the mark do not hide it.
    while (i >= 0 && QStringLiteral("\"'”’»)]").contains(word[i]))
        --i;
    if (i < 0)
        return false;
    return QStringLiteral(".?!…。？！।").contains(word[i]);
}

/// Characters shown two columns wide (Chinese, Japanese, Korean): they have no spaces between
/// words and fill twice the width of a Latin letter.
bool isWide(char32_t c)
{
    return (c >= 0x1100 && c <= 0x115F) || (c >= 0x2E80 && c <= 0xA4CF) || (c >= 0xAC00 && c <= 0xD7A3)
        || (c >= 0xF900 && c <= 0xFAFF) || (c >= 0xFE30 && c <= 0xFE4F) || (c >= 0xFF00 && c <= 0xFF60)
        || (c >= 0xFFE0 && c <= 0xFFE6) || (c >= 0x20000 && c <= 0x3FFFD);
}

/// Length of the code point at @p i in UTF-16 units (2 for a surrogate pair) and its value.
int codePointAt(const QString& s, int i, char32_t* value)
{
    const QChar c = s[i];
    if (c.isHighSurrogate() && i + 1 < s.size() && s[i + 1].isLowSurrogate()) {
        *value = QChar::surrogateToUcs4(c, s[i + 1]);
        return 2;
    }
    *value = c.unicode();
    return 1;
}

/// Width in columns: 1 per character, 2 for wide ones.
int columns(const QString& s)
{
    int n = 0;
    for (int i = 0; i < s.size();) {
        char32_t cp;
        i += codePointAt(s, i, &cp);
        n += isWide(cp) ? 2 : 1;
    }
    return n;
}

bool endsWide(const QString& s)
{
    if (s.isEmpty())
        return false;
    int i = int(s.size()) - 1;
    if (s[i].isLowSurrogate() && i > 0 && s[i - 1].isHighSurrogate())
        --i;
    char32_t cp;
    codePointAt(s, i, &cp);
    return isWide(cp);
}

bool startsWide(const QString& s)
{
    char32_t cp = 0;
    if (!s.isEmpty())
        codePointAt(s, 0, &cp);
    return isWide(cp);
}

/// Joins the words of a line: a space between words, none between two wide characters.
QString joinLine(const QStringList& words)
{
    QString out;
    for (const QString& w : words) {
        if (!out.isEmpty() && !(endsWide(out) && startsWide(w)))
            out += QLatin1Char(' ');
        out += w;
    }
    return out;
}

/// No word lasts longer than a slow speaker needs for it (see limitWordLengths()).
int64_t longestWordUs(const QString& text)
{
    return 500'000 + int64_t(140'000) * columns(text);
}

/// Cuts a word longer than @p limit characters into pieces (texts without spaces).
void addWord(QVector<FlatWord>& out, const Word& w, int segment, int limit)
{
    const QString text = w.text.trimmed();
    if (text.isEmpty())
        return;
    const int64_t end = std::clamp(w.endUs, w.startUs, w.startUs + longestWordUs(text));
    if (columns(text) <= limit) {
        out.append({text, w.startUs, end, segment});
        return;
    }
    // Cut after whole characters (never inside a surrogate pair), each piece at most @p limit columns.
    QStringList parts;
    int from = 0, width = 0;
    for (int i = 0; i < text.size();) {
        char32_t cp;
        const int len = codePointAt(text, i, &cp);
        const int cw = isWide(cp) ? 2 : 1;
        if (width + cw > limit) {
            parts << text.mid(from, i - from);
            from = i;
            width = 0;
        }
        width += cw;
        i += len;
    }
    parts << text.mid(from);
    const int pieces = int(parts.size());
    for (int i = 0; i < pieces; ++i) {
        const int64_t a = w.startUs + (end - w.startUs) * i / pieces;
        const int64_t b = w.startUs + (end - w.startUs) * (i + 1) / pieces;
        out.append({parts[i], a, b, segment});
    }
}

struct Builder
{
    QVector<QStringList> lines; ///< words per line
    QVector<FlatWord> words;
    int lineLength = 0;

    bool empty() const { return words.isEmpty(); }
    void clear()
    {
        lines.clear();
        words.clear();
        lineLength = 0;
    }
};

Cue finish(const Builder& b)
{
    Cue cue;
    QStringList lines;
    for (const QStringList& l : b.lines)
        lines << joinLine(l);
    cue.text = lines.join(QLatin1Char('\n'));
    cue.startUs = b.words.first().startUs;
    cue.endUs = std::max(b.words.last().endUs, cue.startUs + 1000);
    for (const FlatWord& w : b.words) {
        const int64_t a = std::clamp<int64_t>(w.startUs - cue.startUs, 0, cue.endUs - cue.startUs);
        const int64_t e = std::clamp<int64_t>(w.endUs - cue.startUs, a, cue.endUs - cue.startUs);
        cue.words.append({w.text, a, e});
    }
    return cue;
}

} // namespace

QVector<Cue> segmentTranscript(const Transcript& transcript, const LayoutOptions& options)
{
    const int limit = std::max(4, options.maxCharsPerLine);
    const int maxLines = std::max(1, options.maxLines);
    QVector<FlatWord> flat;
    int index = 0;
    for (const Segment& s : transcript.segments) {
        const QVector<Word> words = s.words.isEmpty() ? spreadWords(s) : s.words;
        for (const Word& w : words)
            addWord(flat, w, index, limit);
        ++index;
    }

    QVector<Cue> cues;
    Builder b;
    auto flush = [&] {
        if (!b.empty())
            cues.append(finish(b));
        b.clear();
    };
    for (int i = 0; i < flat.size(); ++i) {
        const FlatWord& w = flat[i];
        if (!b.empty()) {
            const FlatWord& prev = b.words.last();
            if (w.segment != prev.segment || w.startUs - prev.endUs >= options.splitPauseUs)
                flush();
        }
        if (b.empty()) {
            b.lines.append({w.text});
            b.lineLength = columns(w.text);
        } else if (b.lineLength + 1 + columns(w.text) <= limit) {
            b.lines.last().append(w.text);
            b.lineLength += 1 + columns(w.text);
        } else if (b.lines.size() < maxLines) {
            b.lines.append({w.text});
            b.lineLength = columns(w.text);
        } else {
            flush();
            b.lines.append({w.text});
            b.lineLength = columns(w.text);
        }
        b.words.append(w);
        if (endsSentence(w.text))
            flush();
    }
    flush();

    // Times: no overlap, a minimum on-screen time where there is room.
    std::stable_sort(cues.begin(), cues.end(),
        [](const Cue& a, const Cue& c) { return a.startUs < c.startUs; });
    for (int i = 0; i < cues.size(); ++i) {
        Cue& c = cues[i];
        const int64_t next = i + 1 < cues.size() ? cues[i + 1].startUs : INT64_MAX;
        if (c.endUs - c.startUs < options.minDurationUs)
            c.endUs = std::min(c.startUs + options.minDurationUs, next);
        c.endUs = std::max(c.startUs + 1000, std::min(c.endUs, std::max(next, c.startUs + 1000)));
        for (subtitles::CaptionWord& w : c.words) {
            w.startUs = std::min(w.startUs, c.endUs - c.startUs);
            w.endUs = std::min(w.endUs, c.endUs - c.startUs);
        }
    }
    return cues;
}

QVector<ClipData> placeCaptions(
    const QVector<Cue>& cues, Rational fps, int64_t startFrame, int gapFrames)
{
    const int n = int(cues.size());
    const int64_t gap = std::max(0, gapFrames);
    auto toFrame = [&](int64_t us) {
        return int64_t(std::llround(double(us) * fps.num / (1e6 * fps.den)));
    };
    QVector<int64_t> s(n), e(n);
    for (int i = 0; i < n; ++i) {
        s[i] = startFrame + toFrame(cues[i].startUs);
        e[i] = std::max(s[i] + subtitles::kMinCaptionFrames, startFrame + toFrame(cues[i].endUs));
    }
    for (int i = 1; i < n; ++i) {
        // Shorten the earlier subtitle for the gap; if it cannot give more, the later one starts later.
        e[i - 1] = std::min(e[i - 1], std::max(s[i - 1] + subtitles::kMinCaptionFrames, s[i] - gap));
        s[i] = std::max(s[i], e[i - 1] + gap);
        e[i] = std::max(e[i], s[i] + subtitles::kMinCaptionFrames);
    }
    QVector<ClipData> out;
    out.reserve(n);
    for (int i = 0; i < n; ++i) {
        const Cue& cue = cues[i];
        ClipData clip = subtitles::makeCaption(cue.text, s[i], e[i] - s[i]);
        // Word times relative to the clip's own start (which is a whole frame), in whole ms.
        const int64_t zeroUs = framesToUs(s[i] - startFrame, fps);
        const int64_t lengthMs = (framesToUs(e[i] - s[i], fps) + 500) / 1000;
        QVector<subtitles::CaptionWord> words;
        int64_t lastStart = 0;
        for (const subtitles::CaptionWord& w : cue.words) {
            const int64_t a = std::clamp<int64_t>(
                (cue.startUs + w.startUs - zeroUs + 500) / 1000, lastStart, lengthMs);
            const int64_t b = std::clamp<int64_t>((cue.startUs + w.endUs - zeroUs + 500) / 1000, a, lengthMs);
            lastStart = a;
            words.append({w.text, a * 1000, b * 1000});
        }
        if (!words.isEmpty())
            clip.title.setStatic(subtitles::WordTimes, subtitles::formatWordTimes(words));
        out.append(clip);
    }
    return out;
}

QVector<SubtitleCue> toSubtitleCues(const QVector<Cue>& cues)
{
    QVector<SubtitleCue> out;
    for (const Cue& c : cues) {
        SubtitleCue s;
        s.startUs = c.startUs;
        s.endUs = c.endUs;
        s.text = c.text;
        out.append(s);
    }
    return out;
}

void limitWordLengths(Transcript* transcript)
{
    if (!transcript)
        return;
    for (Segment& segment : transcript->segments) {
        for (Word& w : segment.words)
            w.endUs = std::clamp(w.endUs, w.startUs, w.startUs + longestWordUs(w.text));
        if (!segment.words.isEmpty())
            segment.endUs = std::clamp(segment.endUs, segment.startUs, std::max(segment.startUs, segment.words.last().endUs));
    }
}

} // namespace kk::transcribe
