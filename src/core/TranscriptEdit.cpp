// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/TranscriptEdit.h"

#include "core/MediaPool.h"
#include "core/Retime.h"

#include <QHash>
#include <QSet>

#include <algorithm>
#include <cmath>

namespace kk::textedit {

namespace {

struct ClipRef
{
    const ClipData* clip;
    TrackRef track;
};

/// Appends word @p i of @p words shown from local frame @p a to @p b of the clip.
void addWord(QVector<Token>& out, const Token& base, const ClipData& clip,
    const TranscriptWord& word, int i, double a, double b)
{
    a = std::clamp(a, 0.0, double(clip.duration));
    b = std::clamp(b, 0.0, double(clip.duration));
    Token t = base;
    t.text = word.text;
    t.wordIndex = i;
    t.start = double(clip.start) + a;
    t.end = double(clip.start) + std::max(a, b);
    out.append(t);
}

void clipWords(QVector<Token>& out, const Token& base, const ClipData& clip,
    const MediaTranscript& transcript, Rational fps)
{
    const QVector<TranscriptWord>& words = transcript.words;
    if (words.isEmpty() || clip.duration <= 0)
        return;
    const double frameUs = retime::frameUs(fps);
    const auto byStart = [](int64_t us, const TranscriptWord& w) { return us < w.startUs; };
    const int64_t loopUs = clip.loop && clip.sourceDurationUs > 0 ? clip.sourceDurationUs : 0;

    if (!retime::hasCurve(clip) && loopUs == 0) {
        const double k = clip.speed * frameUs; // source µs per timeline frame
        if (k == 0.0)
            return; // a freeze frame says nothing
        const double a = double(clip.sourceInUs);
        const double b = a + double(clip.duration) * k;
        const double lo = std::min(a, b), hi = std::max(a, b);
        // A word belongs to the clip that holds its middle, so a cut word is listed once.
        auto it = std::upper_bound(words.begin(), words.end(), int64_t(lo), byStart);
        while (it != words.begin() && (it - 1)->endUs >= int64_t(lo))
            --it;
        for (; it != words.end() && double(it->startUs) < hi; ++it) {
            const double mid = 0.5 * double(it->startUs + it->endUs);
            if (mid < lo || mid >= hi)
                continue;
            const double x = (double(it->startUs) - a) / k;
            const double y = (double(it->endUs) - a) / k;
            addWord(out, base, clip, *it, int(it - words.begin()), std::min(x, y), std::max(x, y));
        }
        return;
    }
    // Retime curve or loop: look at the middle of every frame.
    int current = -1;
    int64_t from = 0;
    for (int64_t f = 0; f <= clip.duration; ++f) {
        int word = -1;
        if (f < clip.duration) {
            int64_t us = clip.sourceInUs + retime::sourceOffsetUs(clip, 0.0, double(f) + 0.5, fps);
            if (loopUs > 0)
                us = ((us % loopUs) + loopUs) % loopUs;
            auto it = std::upper_bound(words.begin(), words.end(), us, byStart);
            if (it != words.begin() && (it - 1)->endUs > us)
                word = int(it - words.begin()) - 1;
        }
        if (word != current) {
            if (current >= 0)
                addWord(out, base, clip, words[current], current, double(from), double(f));
            current = word;
            from = f;
        }
    }
}

QSet<quint64> wordClips(const QVector<Token>& tokens)
{
    QSet<quint64> ids;
    for (const Token& t : tokens)
        if (t.kind == Token::Kind::Word)
            ids.insert(t.clipId);
    return ids;
}

} // namespace

QVector<Token> timelineTokens(
    const TimelineData& data, const ItemLookup& items, const Options& options)
{
    const Rational fps = data.fps;
    QVector<Token> raw;
    QSet<QString> seen;
    QHash<QString, qint64> modified;
    for (int ti = 0; ti < int(data.audioTracks.size()); ++ti) {
        const TrackData& track = data.audioTracks[size_t(ti)];
        if (track.muted)
            continue;
        for (const ClipData& clip : track.clips) {
            if (!clip.enabled || clip.kind != ClipKind::Media)
                continue;
            const MediaItem* item = items(clip.mediaId);
            if (!item || item->kind != MediaItemKind::File || !item->info.hasAudio)
                continue;
            const QString key = QStringLiteral("%1|%2|%3|%4|%5")
                                    .arg(clip.mediaId)
                                    .arg(clip.start)
                                    .arg(clip.duration)
                                    .arg(clip.sourceInUs)
                                    .arg(clip.speed);
            if (seen.contains(key))
                continue;
            seen.insert(key);
            Token base;
            base.clipId = clip.id;
            base.track = TrackRef {TrackType::Audio, ti};
            base.mediaId = clip.mediaId;
            base.stream = std::max(0, clip.audioStream);
            const MediaTranscript* t = item->transcript(base.stream);
            bool stale = false;
            if (t) {
                auto it = modified.find(item->id);
                if (it == modified.end())
                    it = modified.insert(item->id, MediaPool::modifiedMsOf(item->path));
                stale = transcripts::isStale(*t, it.value(), item->info.durationUs);
            }
            if (!t || stale) {
                Token m = base;
                m.kind = Token::Kind::Missing;
                m.text = clip.name.isEmpty() ? item->name : clip.name;
                m.start = double(clip.start);
                m.end = double(clip.end());
                m.stale = stale;
                raw.append(m);
                continue;
            }
            clipWords(raw, base, clip, *t, fps);
        }
    }
    std::stable_sort(raw.begin(), raw.end(),
        [](const Token& a, const Token& b) { return a.start < b.start; });

    const double pause = options.pauseSeconds * fps.toDouble();
    QVector<Token> out;
    out.reserve(raw.size() + raw.size() / 8);
    double end = -1.0; // where the speech so far ends
    quint64 clip = 0;
    for (Token t : std::as_const(raw)) {
        bool paragraph = out.isEmpty() || t.clipId != clip || t.kind == Token::Kind::Missing;
        if (t.kind == Token::Kind::Word && end >= 0.0 && pause > 0.0 && t.start - end >= pause) {
            Token p = t;
            p.kind = Token::Kind::Pause;
            p.text.clear();
            p.wordIndex = -1;
            p.start = end;
            p.end = t.start;
            p.paragraph = paragraph;
            out.append(p);
            paragraph = true;
        }
        t.paragraph = paragraph;
        out.append(t);
        end = std::max(end, t.end);
        clip = t.clipId;
    }
    return out;
}

Range cutRange(const TimelineData& data, const QVector<Token>& tokens, int first, int last)
{
    Range r;
    r.first = first;
    r.last = last;
    if (first < 0 || last < first || last >= tokens.size())
        return r;
    const double margin = kCutMarginSeconds * data.fps.toDouble();
    constexpr double kSliver = 2.5; // frames: less than this is not worth keeping at a clip edge
    const Token& a = tokens[first];
    const Token& b = tokens[last];

    // The start.
    if (a.kind == Token::Kind::Missing) {
        r.in = int64_t(std::llround(a.start));
    } else if (a.kind == Token::Kind::Pause) {
        r.in = int64_t(std::ceil(a.start + std::min(margin, (a.end - a.start) / 2) - 1e-6));
    } else {
        const ClipData* clip = editops::clipById(data, a.clipId);
        double prevEnd = clip ? double(clip->start) : a.start;
        bool hasPrev = false;
        for (int i = first - 1; i >= 0; --i) {
            if (tokens[i].kind == Token::Kind::Word && tokens[i].clipId == a.clipId) {
                prevEnd = tokens[i].end;
                hasPrev = true;
                break;
            }
        }
        bool restStays = false; // words of this clip after the range
        for (int i = last + 1; i < tokens.size() && !restStays; ++i)
            restStays = tokens[i].kind == Token::Kind::Word && tokens[i].clipId == a.clipId;
        const double gap = std::max(0.0, a.start - prevEnd);
        double in = a.start - std::min(margin, gap / 2);
        if (clip && !hasPrev && (!restStays || in - double(clip->start) < kSliver))
            in = double(clip->start);
        r.in = int64_t(std::llround(in));
        const auto lo = int64_t(std::ceil(prevEnd - 1e-6));
        const auto hi = int64_t(std::floor(a.start + 1e-6));
        if (lo <= hi)
            r.in = std::clamp(r.in, lo, hi);
    }

    // The end.
    if (b.kind == Token::Kind::Missing) {
        r.out = int64_t(std::llround(b.end));
    } else if (b.kind == Token::Kind::Pause) {
        r.out = int64_t(std::floor(b.end - std::min(margin, (b.end - b.start) / 2) + 1e-6));
    } else {
        const ClipData* clip = editops::clipById(data, b.clipId);
        double nextStart = clip ? double(clip->end()) : b.end;
        bool hasNext = false;
        for (int i = last + 1; i < tokens.size(); ++i) {
            if (tokens[i].kind == Token::Kind::Word && tokens[i].clipId == b.clipId) {
                nextStart = tokens[i].start;
                hasNext = true;
                break;
            }
        }
        bool restStays = false; // words of this clip before the range
        for (int i = first - 1; i >= 0 && !restStays; --i)
            restStays = tokens[i].kind == Token::Kind::Word && tokens[i].clipId == b.clipId;
        const double gap = std::max(0.0, nextStart - b.end);
        double out = hasNext ? nextStart - std::min(margin, gap / 2)
                             : b.end + std::min(margin, gap / 2);
        if (clip && !hasNext && (!restStays || double(clip->end()) - out < kSliver))
            out = double(clip->end());
        r.out = int64_t(std::llround(out));
        const auto lo = int64_t(std::ceil(b.end - 1e-6));
        const auto hi = int64_t(std::floor(nextStart + 1e-6));
        if (lo <= hi)
            r.out = std::clamp(r.out, lo, hi);
    }
    r.in = std::max<int64_t>(0, r.in);
    r.out = std::max(r.out, r.in + 1);
    return r;
}

bool rangeTracks(const TimelineData& data, const QVector<Token>& tokens, const Range& range,
    std::vector<TrackRef>* tracks)
{
    std::vector<TrackRef> set;
    for (int i = std::max(0, range.first); i <= range.last && i < tokens.size(); ++i) {
        const TrackRef ref = tokens[i].track;
        if (std::find(set.begin(), set.end(), ref) == set.end())
            set.push_back(ref);
    }
    set = editops::tracksWithLinkedPartners(data, set, range.in, range.out);
    for (const TrackRef& ref : set) {
        const TrackData* t = data.track(ref);
        if (!t || t->locked)
            return false;
    }
    if (tracks)
        *tracks = std::move(set);
    return true;
}

int removeRanges(TimelineData& data, const QVector<Token>& tokens, QVector<Range> ranges)
{
    std::sort(ranges.begin(), ranges.end(),
        [](const Range& a, const Range& b) { return a.in < b.in; });
    QVector<Range> joined;
    for (const Range& r : std::as_const(ranges)) {
        if (r.out <= r.in)
            continue;
        if (!joined.isEmpty() && r.in <= joined.last().out) {
            Range& j = joined.last();
            j.out = std::max(j.out, r.out);
            j.first = std::min(j.first, r.first);
            j.last = std::max(j.last, r.last);
        } else {
            joined.append(r);
        }
    }
    int cuts = 0;
    for (auto it = joined.crbegin(); it != joined.crend(); ++it) {
        std::vector<TrackRef> tracks;
        if (!rangeTracks(data, tokens, *it, &tracks))
            continue;
        if (editops::extractRangeSynced(data, it->in, it->out, editops::trackSetFilter(tracks)))
            ++cuts;
    }
    return cuts;
}

editops::Clipboard copyTokens(
    const TimelineData& data, const QVector<Token>& tokens, const Range& range)
{
    std::vector<TrackRef> tracks;
    if (!rangeTracks(data, tokens, range, &tracks))
        return {};
    const editops::TrackFilter own = editops::trackSetFilter(tracks);
    return editops::copyRange(data, range.in, range.out, [own](TrackRef ref, const TrackData& t) {
        return !t.locked && (t.syncLock || own(ref, t));
    });
}

QString normalizedWord(const QString& word)
{
    QString out;
    out.reserve(word.size());
    for (const QChar c : word)
        if (c.isLetterOrNumber() || c.isMark() || c == QLatin1Char(' '))
            out.append(c.toLower());
    return out.simplified();
}

QVector<std::pair<int, int>> fillerRuns(const QVector<Token>& tokens, const QStringList& fillers)
{
    QVector<QStringList> phrases;
    for (const QString& f : fillers) {
        const QString n = normalizedWord(f);
        if (!n.isEmpty())
            phrases.append(n.split(QLatin1Char(' ')));
    }
    QStringList words;
    words.reserve(tokens.size());
    for (const Token& t : tokens)
        words.append(t.kind == Token::Kind::Word ? normalizedWord(t.text) : QString());
    QVector<std::pair<int, int>> runs;
    for (int i = 0; i < tokens.size(); ++i) {
        int length = 0;
        for (const QStringList& p : std::as_const(phrases)) {
            if (p.size() <= length || i + p.size() > tokens.size())
                continue;
            bool match = true;
            for (int k = 0; match && k < p.size(); ++k)
                match = words[i + k] == p[k] && tokens[i + k].clipId == tokens[i].clipId;
            if (match)
                length = int(p.size());
        }
        if (length == 0)
            continue;
        if (!runs.isEmpty() && runs.last().second == i - 1
            && tokens[runs.last().first].clipId == tokens[i].clipId)
            runs.last().second = i + length - 1;
        else
            runs.append({i, i + length - 1});
        i += length - 1;
    }
    return runs;
}

QStringList defaultFillers(const QString& language)
{
    static const QHash<QString, QString> lists {
        {QStringLiteral("en"), QStringLiteral("um, umm, uh, uhh, uhm, erm, er, hmm, mm, mhm")},
        {QStringLiteral("de"), QStringLiteral("äh, ähm, öh, öhm, hm, hmm, mhm")},
        {QStringLiteral("es"), QStringLiteral("eh, em, mm, hmm")},
        {QStringLiteral("fr"), QStringLiteral("euh, heu, hum, hmm")},
        {QStringLiteral("ru"), QStringLiteral("э, ээ, эм, эмм, мм, хм")},
        {QStringLiteral("uk"), QStringLiteral("е, ее, ем, емм, мм, хм")},
    };
    const QString list
        = lists.value(language.left(2).toLower(), lists.value(QStringLiteral("en")));
    return list.split(QStringLiteral(", "));
}

QVector<Range> pauseRanges(const TimelineData& data, const QVector<Token>& tokens, double seconds)
{
    const double fps = data.fps.toDouble();
    const double minimum = seconds * fps;
    const double margin = std::min(kCutMarginSeconds * fps, minimum / 2);
    const QSet<quint64> spoken = wordClips(tokens);
    QVector<Range> out;
    const auto add = [&](double from, double to, int first, int last) {
        Range r {int64_t(std::ceil(from - 1e-6)), int64_t(std::floor(to + 1e-6)), first, last};
        if (r.out > r.in)
            out.append(r);
    };
    int prev = -1; // the word that ends last so far
    for (int i = 0; i < tokens.size(); ++i) {
        if (tokens[i].kind != Token::Kind::Word)
            continue;
        const Token& t = tokens[i];
        if (prev >= 0 && t.start - tokens[prev].end > minimum && spoken.contains(t.clipId)) {
            const Token& p = tokens[prev];
            const double from = p.end + margin;
            const double to = t.start - margin;
            if (p.clipId == t.clipId) {
                add(from, to, prev, i);
            } else {
                const ClipData* a = editops::clipById(data, p.clipId);
                const ClipData* b = editops::clipById(data, t.clipId);
                if (a && b && a->end() == b->start) {
                    add(from, to, prev, i);
                } else if (a && b) {
                    add(from, std::min(to, double(a->end())), prev, prev);
                    add(std::max(from, double(b->start)), to, i, i);
                }
            }
        }
        if (prev < 0 || t.end > tokens[prev].end)
            prev = i;
    }
    return out;
}

} // namespace kk::textedit
