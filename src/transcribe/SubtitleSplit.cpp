// SPDX-License-Identifier: GPL-3.0-or-later
#include "transcribe/SubtitleSplit.h"

#include <algorithm>

namespace kk::transcribe {

QStringList wrapLines(const QString& text, int charsPerLine)
{
    QStringList lines;
    const int limit = std::max(8, charsPerLine);
    QString current;
    for (const QString& word : text.simplified().split(QLatin1Char(' '), Qt::SkipEmptyParts)) {
        if (current.isEmpty()) {
            current = word;
        } else if (current.size() + 1 + word.size() <= limit) {
            current += QLatin1Char(' ') + word;
        } else {
            lines << current;
            current = word;
        }
    }
    if (!current.isEmpty())
        lines << current;
    return lines;
}

namespace {

bool endsSentence(const QString& word)
{
    if (word.isEmpty())
        return false;
    const QChar c = word.at(word.size() - 1);
    return c == QLatin1Char('.') || c == QLatin1Char('!') || c == QLatin1Char('?')
        || c == QChar(0x3002) || c == QChar(0x2026);
}

/// Splits @p words into groups, each wrapping into at most @p lines lines of @p chars characters
/// and at most @p maxChars... the groups end at a sentence end when one lies in the last third.
QVector<QStringList> groupWords(const QStringList& words, int chars, int lines, int maxCharsForTime)
{
    QVector<QStringList> groups;
    const int budget = std::max(8, chars) * std::max(1, lines);
    QStringList current;
    int size = 0;
    auto flush = [&] {
        if (!current.isEmpty())
            groups.push_back(current);
        current.clear();
        size = 0;
    };
    for (int i = 0; i < words.size(); ++i) {
        const QString& w = words[i];
        // Wrapped text needs a little more room than the plain sum; keep a margin of one
        // word per extra line so wrapLines() never produces more than `lines` lines.
        const int need = size + (current.isEmpty() ? 0 : 1) + int(w.size());
        const int margin = (lines - 1) * 6;
        if (!current.isEmpty() && (need > budget - margin || size >= maxCharsForTime))
            flush();
        current << w;
        size += (current.size() > 1 ? 1 : 0) + int(w.size());
        if (endsSentence(w) && size >= budget / 3)
            flush();
    }
    flush();
    // A group that wraps into too many lines is split again until it fits.
    QVector<QStringList> fitted;
    for (const QStringList& g : groups) {
        QStringList rest = g;
        while (!rest.isEmpty()) {
            QStringList part;
            for (int i = 0; i < rest.size(); ++i) {
                part = rest.mid(0, i + 1);
                if (wrapLines(part.join(QLatin1Char(' ')), chars).size() > lines && i > 0) {
                    part = rest.mid(0, i);
                    break;
                }
            }
            fitted.push_back(part);
            rest = rest.mid(part.size());
        }
    }
    return fitted;
}

} // namespace

QVector<SubtitleCue> splitIntoCues(const QVector<Segment>& segments, const SplitOptions& o)
{
    QVector<SubtitleCue> cues;
    for (const Segment& s : segments) {
        const QStringList words = s.text.simplified().split(QLatin1Char(' '), Qt::SkipEmptyParts);
        if (words.isEmpty() || s.endUs <= s.startUs)
            continue;
        const int64_t length = s.endUs - s.startUs;
        // Characters that fit in the longest caption, at the segment's own speaking rate.
        const int totalChars = int(s.text.simplified().size());
        const int maxByTime = o.maxDurationUs > 0 && length > 0
            ? std::max<int>(8, int(double(totalChars) * double(o.maxDurationUs) / double(length)))
            : totalChars;
        const QVector<QStringList> groups = groupWords(words, o.charsPerLine, o.lines, maxByTime);
        int done = 0;
        for (const QStringList& g : groups) {
            const QString joined = g.join(QLatin1Char(' '));
            SubtitleCue cue;
            cue.startUs = s.startUs + length * done / std::max(1, totalChars);
            done += int(joined.size()) + 1;
            cue.endUs = s.startUs + length * std::min(done, totalChars) / std::max(1, totalChars);
            cue.text = wrapLines(joined, o.charsPerLine).join(QLatin1Char('\n'));
            cues.push_back(cue);
        }
    }
    // Order, no overlaps, a gap, and a caption that is not gone before it can be read.
    std::stable_sort(cues.begin(), cues.end(),
        [](const SubtitleCue& a, const SubtitleCue& b) { return a.startUs < b.startUs; });
    for (int i = 0; i < cues.size(); ++i) {
        SubtitleCue& c = cues[i];
        if (i + 1 < cues.size()) {
            const int64_t limit = cues[i + 1].startUs - o.gapUs;
            // Too short: give it time up to the next one.
            if (c.endUs - c.startUs < o.minDurationUs)
                c.endUs = std::min(c.startUs + o.minDurationUs, std::max(limit, c.endUs));
            if (c.endUs > limit)
                c.endUs = std::max(c.startUs + 1, limit);
        }
    }
    return cues;
}

QVector<Language> languages()
{
    // Whisper's multilingual model understands about a hundred languages; these are the ones
    // people ask for most. The code is what whisper.cpp takes.
    static const char* const kCodes[][2] = {{"ar", "Arabic"}, {"zh", "Chinese"}, {"cs", "Czech"},
        {"da", "Danish"}, {"nl", "Dutch"}, {"en", "English"}, {"fi", "Finnish"}, {"fr", "French"},
        {"de", "German"}, {"el", "Greek"}, {"he", "Hebrew"}, {"hi", "Hindi"}, {"hu", "Hungarian"},
        {"id", "Indonesian"}, {"it", "Italian"}, {"ja", "Japanese"}, {"ko", "Korean"},
        {"no", "Norwegian"}, {"fa", "Persian"}, {"pl", "Polish"}, {"pt", "Portuguese"},
        {"ro", "Romanian"}, {"ru", "Russian"}, {"es", "Spanish"}, {"sv", "Swedish"}, {"th", "Thai"},
        {"tr", "Turkish"}, {"uk", "Ukrainian"}, {"vi", "Vietnamese"}};
    QVector<Language> out;
    out.push_back({QStringLiteral("auto"), QStringLiteral("Auto-detect")});
    for (const auto& c : kCodes)
        out.push_back({QString::fromLatin1(c[0]), QString::fromLatin1(c[1])});
    return out;
}

} // namespace kk::transcribe
