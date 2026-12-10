// SPDX-License-Identifier: GPL-3.0-or-later
// CaptionAnimation — word timing, chunking and ASS karaoke text of animated captions.
// The ASS karaoke tags follow libass / the ASS specification (\k, \kf; ISC licensed libass).
#include "core/CaptionAnimation.h"

#include "core/Subtitles.h"

#include <QRegularExpression>

#include <algorithm>
#include <cmath>

namespace kk::subtitles {

namespace {

const QStringList kIds = {QStringLiteral("none"), QStringLiteral("wordHighlight"),
    QStringLiteral("wordByWord"), QStringLiteral("popIn"), QStringLiteral("typewriter"),
    QStringLiteral("bounce"), QStringLiteral("fadeUp"), QStringLiteral("karaokeFill")};

/// Value of a style key through caption (own style) -> track; @p fallback when neither has it.
QVariant lookup(const ClipData& caption, const TrackData* track, const QString& key)
{
    if (hasOwnStyle(caption)) {
        if (const auto it = caption.title.statics.constFind(key); it != caption.title.statics.constEnd())
            return *it;
        if (const auto it = caption.title.values.constFind(key); it != caption.title.values.constEnd())
            return it->valueAt(0);
    }
    if (track) {
        if (const auto it = track->subtitleStyle.statics.constFind(key);
            it != track->subtitleStyle.statics.constEnd())
            return *it;
        if (const auto it = track->subtitleStyle.values.constFind(key);
            it != track->subtitleStyle.values.constEnd())
            return it->valueAt(0);
    }
    return {};
}

struct Span
{
    int begin = 0;
    int end = 0;
};

QVector<Span> wordSpans(const QString& text)
{
    QVector<Span> spans;
    int i = 0;
    const int n = int(text.size());
    while (i < n) {
        while (i < n && text[i].isSpace())
            ++i;
        if (i >= n)
            break;
        int j = i;
        while (j < n && !text[j].isSpace())
            ++j;
        spans.append({i, j});
        i = j;
    }
    return spans;
}

} // namespace

QString captionAnimId(CaptionAnim anim)
{
    return kIds.value(int(anim));
}

CaptionAnim captionAnimFromId(const QString& id)
{
    const int i = kIds.indexOf(id);
    return i < 0 ? CaptionAnim::None : CaptionAnim(i);
}

QStringList captionAnimIds()
{
    return kIds;
}

AnimParams animParams(const ClipData& caption, const TrackData* track)
{
    AnimParams p;
    p.anim = captionAnimFromId(lookup(caption, track, AnimStyle).toString());
    if (const QColor c = lookup(caption, track, AnimColor).value<QColor>(); c.isValid())
        p.highlight = c;
    p.box = lookup(caption, track, AnimBox).toBool();
    if (const QVariant v = lookup(caption, track, AnimScale); v.isValid())
        p.scalePercent = std::clamp(v.toDouble(), 50.0, 300.0);
    if (const QString e = lookup(caption, track, AnimEase).toString(); !e.isEmpty())
        p.ease = e;
    p.wordsPerLine = std::clamp(int(std::lround(lookup(caption, track, WordsPerLine).toDouble())), 0, 30);
    if (const QVariant v = lookup(caption, track, MaxLines); v.isValid())
        p.maxLines = std::clamp(int(std::lround(v.toDouble())), 1, 6);
    return p;
}

QVector<std::pair<int64_t, int64_t>> parseWordTimes(const QString& spec)
{
    QVector<std::pair<int64_t, int64_t>> out;
    const QStringList parts = spec.split(QRegularExpression(QStringLiteral("\\s+")), Qt::SkipEmptyParts);
    int64_t last = 0;
    for (const QString& part : parts) {
        const int dash = int(part.indexOf(QLatin1Char('-')));
        bool okA = false;
        bool okB = false;
        const int64_t a = dash > 0 ? part.left(dash).toLongLong(&okA) : 0;
        const int64_t b = dash > 0 ? part.mid(dash + 1).toLongLong(&okB) : 0;
        if (!okA || !okB || a < last || b < a)
            return {};
        out.append({a * 1000, b * 1000});
        last = a;
    }
    return out;
}

QString formatWordTimes(const QVector<CaptionWord>& words)
{
    QStringList parts;
    for (const CaptionWord& w : words)
        parts << QStringLiteral("%1-%2").arg((w.startUs + 500) / 1000).arg((w.endUs + 500) / 1000);
    return parts.join(QLatin1Char(' '));
}

QVector<CaptionWord> wordTimings(
    const QString& text, const QString& wordTimes, int64_t durationUs)
{
    const QVector<Span> spans = wordSpans(text);
    QVector<CaptionWord> words;
    words.reserve(spans.size());
    for (const Span& s : spans)
        words.append({text.mid(s.begin, s.end - s.begin), 0, 0});
    if (words.isEmpty())
        return words;
    const auto given = parseWordTimes(wordTimes);
    if (given.size() == words.size()) {
        for (int i = 0; i < words.size(); ++i) {
            words[i].startUs = given[i].first;
            words[i].endUs = std::max(given[i].second, given[i].first);
        }
        return words;
    }
    // Even spread, weighted by length: a long word takes longer to say than a short one.
    double total = 0;
    for (const CaptionWord& w : std::as_const(words))
        total += double(w.text.size() + 1);
    double at = 0;
    for (CaptionWord& w : words) {
        const double share = double(w.text.size() + 1) / total;
        w.startUs = int64_t(std::llround(at * double(durationUs)));
        at += share;
        w.endUs = int64_t(std::llround(at * double(durationUs)));
    }
    words.back().endUs = durationUs;
    return words;
}

QVector<CaptionChunk> chunkCaption(const QString& text, const QVector<CaptionWord>& words,
    int wordsPerLine, int maxLines, int64_t durationUs)
{
    QVector<CaptionChunk> chunks;
    if (words.isEmpty()) {
        CaptionChunk c;
        c.text = text;
        c.endUs = durationUs;
        return {c};
    }
    if (wordsPerLine <= 0) {
        CaptionChunk c;
        c.text = text;
        c.words = words;
        c.endUs = durationUs;
        int from = 0;
        for (const CaptionWord& w : words) {
            const int at = int(text.indexOf(w.text, from));
            c.begin.append(at < 0 ? from : at);
            from = (at < 0 ? from : at) + int(w.text.size());
            c.line.append(int(text.left(c.begin.last()).count(QLatin1Char('\n'))));
        }
        return {c};
    }
    maxLines = std::max(1, maxLines);
    const int perChunk = wordsPerLine * maxLines;
    for (int first = 0; first < words.size(); first += perChunk) {
        CaptionChunk c;
        const int last = std::min(int(words.size()), first + perChunk);
        QStringList lines;
        for (int lineFirst = first; lineFirst < last; lineFirst += wordsPerLine) {
            QString line;
            for (int i = lineFirst; i < std::min(last, lineFirst + wordsPerLine); ++i) {
                if (!line.isEmpty())
                    line += QLatin1Char(' ');
                c.words.append(words[i]);
                c.begin.append(int(lines.join(QLatin1Char('\n')).size()) + (lines.isEmpty() ? 0 : 1)
                    + int(line.size()));
                c.line.append(int(lines.size()));
                line += words[i].text;
            }
            lines << line;
        }
        c.text = lines.join(QLatin1Char('\n'));
        c.startUs = chunks.isEmpty() ? 0 : std::max(chunks.last().startUs, words[first].startUs);
        chunks.append(c);
    }
    for (int i = 0; i + 1 < chunks.size(); ++i)
        chunks[i].endUs = chunks[i + 1].startUs;
    chunks.last().endUs = durationUs;
    return chunks;
}

const CaptionChunk& chunkAt(const QVector<CaptionChunk>& chunks, int64_t timeUs)
{
    int at = 0;
    for (int i = 0; i < chunks.size(); ++i)
        if (chunks[i].startUs <= timeUs)
            at = i;
    return chunks[at];
}

int currentWord(const CaptionChunk& chunk, int64_t timeUs)
{
    int at = -1;
    for (int i = 0; i < chunk.words.size(); ++i)
        if (chunk.words[i].startUs <= timeUs)
            at = i;
    return at;
}

double ease(const QString& kind, double p)
{
    p = std::clamp(p, 0.0, 1.0);
    if (kind == QLatin1String("easeIn"))
        return p * p;
    if (kind == QLatin1String("easeOut"))
        return 1.0 - (1.0 - p) * (1.0 - p);
    if (kind == QLatin1String("easeInOut"))
        return p * p * (3.0 - 2.0 * p);
    return p;
}

namespace {

QString assColor(const QColor& c)
{
    return QStringLiteral("&H%1%2%3&")
        .arg(c.blue(), 2, 16, QLatin1Char('0'))
        .arg(c.green(), 2, 16, QLatin1Char('0'))
        .arg(c.red(), 2, 16, QLatin1Char('0'))
        .toUpper();
}

} // namespace

QString assKaraokeText(const ClipData& caption, const TrackData* track, const QString& text,
    int64_t durationUs, const QColor& base)
{
    const AnimParams p = animParams(caption, track);
    if (p.anim != CaptionAnim::KaraokeFill && p.anim != CaptionAnim::WordHighlight)
        return {};
    const QVector<CaptionWord> words
        = wordTimings(text, caption.title.staticValue(WordTimes).toString(), durationUs);
    if (words.isEmpty())
        return {};
    const bool sweep = p.anim == CaptionAnim::KaraokeFill;
    const CaptionChunk asWritten = chunkCaption(text, words, 0, 1, durationUs).first();
    QString out = QStringLiteral("{\\1c%1\\2c%2}").arg(assColor(p.highlight), assColor(base));
    int64_t at = 0;
    for (int i = 0; i < words.size(); ++i) {
        const CaptionWord& w = words[i];
        const int gap = int(std::max<int64_t>(0, w.startUs - at) / 10000);
        if (gap > 0)
            out += QStringLiteral("{\\k%1}").arg(gap);
        const int len = std::max(1, int((std::max<int64_t>(w.endUs, w.startUs) - w.startUs) / 10000));
        QString word = w.text;
        word.replace(QLatin1Char('{'), QLatin1Char('(')).replace(QLatin1Char('}'), QLatin1Char(')'));
        out += QStringLiteral("{\\%1%2}%3").arg(sweep ? QStringLiteral("kf") : QStringLiteral("k")).arg(len).arg(word);
        if (i + 1 < words.size()) {
            const bool newLine = p.wordsPerLine > 0 ? (i + 1) % p.wordsPerLine == 0
                : asWritten.line.value(i + 1) != asWritten.line.value(i);
            out += newLine ? QStringLiteral("\\N") : QStringLiteral(" ");
        }
        at = std::max(at, w.endUs);
    }
    return out;
}

} // namespace kk::subtitles
