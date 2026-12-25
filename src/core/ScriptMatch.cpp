// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/ScriptMatch.h"

#include <QHash>
#include <QRegularExpression>
#include <QStringDecoder>

#include <algorithm>
#include <cmath>
#include <numeric>
#include <vector>

namespace kk::script {

namespace {

constexpr int64_t kHandleBeforeUs = 150'000;
constexpr int64_t kHandleAfterUs = 250'000;
/// Speaking speed assumed for the gap of a missing line.
constexpr double kWordsPerSecond = 2.5;

/// Splits a paragraph into sentences; very short ones stay with a neighbour.
void addSentences(const QString& paragraph, QStringList* lines)
{
    static const QRegularExpression end(QStringLiteral("(?<=[.!?…])[\"'”»“)\\]]*\\s+"));
    QString pending;
    const int before = int(lines->size());
    for (const QString& part : paragraph.simplified().split(end, Qt::SkipEmptyParts)) {
        pending += (pending.isEmpty() ? QString() : QStringLiteral(" ")) + part;
        if (matchWords(pending).size() >= 3) {
            lines->append(pending);
            pending.clear();
        }
    }
    if (matchWords(pending).isEmpty())
        return;
    if (lines->size() > before)
        lines->last() += QLatin1Char(' ') + pending;
    else
        lines->append(pending);
}

QStringList srtParagraphs(const QString& content)
{
    static const QRegularExpression tags(QStringLiteral("<[^>]*>|\\{[^}]*\\}"));
    QStringList out;
    QString cue;
    bool inCue = false;
    for (const QString& raw : content.split(QLatin1Char('\n'))) {
        const QString line = raw.trimmed();
        if (line.contains(QLatin1String("-->"))) {
            inCue = true;
        } else if (line.isEmpty()) {
            // A sentence may run over several cues: keep it until it ends.
            static const QRegularExpression ended(QStringLiteral("[.!?…][\"'”»“)\\]]*$"));
            if (ended.match(cue).hasMatch()) {
                out.append(cue);
                cue.clear();
            }
            inCue = false;
        } else if (inCue) {
            cue += (cue.isEmpty() ? QString() : QStringLiteral(" ")) + QString(line).remove(tags);
        }
    }
    out.append(cue);
    return out;
}

/// The dialogue of a Fountain screenplay (fountain.io); of a script without dialogue (a narration)
/// every line that is not markup.
QStringList fountainParagraphs(QString content)
{
    static const QRegularExpression hidden(
        QStringLiteral("/\\*.*?\\*/|\\[\\[.*?\\]\\]"), QRegularExpression::DotMatchesEverythingOption);
    static const QRegularExpression heading(
        QStringLiteral("^(INT|EXT|EST|I/E)[./ ]|^\\.[^.]|^[#=>~]|^===|TO:$"));
    static const QRegularExpression titleKey(QStringLiteral("^[A-Za-z ]+:(\\s|$)"));
    static const QRegularExpression emphasis(QStringLiteral("[*_]+"));
    content.remove(hidden);
    QStringList dialogue;
    QStringList other;
    const QStringList rows = content.split(QLatin1Char('\n'));
    int i = 0;
    // The title page: "Key: value" rows up to the first empty one.
    if (!rows.isEmpty() && titleKey.match(rows.first()).hasMatch()) {
        while (i < rows.size() && !rows[i].trimmed().isEmpty())
            ++i;
    }
    bool speaking = false;
    for (; i < rows.size(); ++i) {
        QString row = rows[i].trimmed();
        row.remove(emphasis);
        if (row.isEmpty()) {
            speaking = false;
            continue;
        }
        if (speaking) {
            if (!row.startsWith(QLatin1Char('(')))
                dialogue.append(row);
            continue;
        }
        // A character cue: capitals (or "@Name") after an empty line, dialogue right below.
        const bool cue = (row.startsWith(QLatin1Char('@')) || row == row.toUpper())
            && (i == 0 || rows[i - 1].trimmed().isEmpty()) && i + 1 < rows.size()
            && !rows[i + 1].trimmed().isEmpty() && !heading.match(row).hasMatch()
            && std::any_of(row.cbegin(), row.cend(), [](QChar c) { return c.isLetter(); });
        if (cue)
            speaking = true;
        else if (!heading.match(row).hasMatch())
            other.append(row);
    }
    return dialogue.isEmpty() ? other : dialogue;
}

/// 0 = the same word, 1 = a different one; between for a misheard or misspelt word.
double wordCost(const QString& a, const QString& b)
{
    if (a == b)
        return 0.0;
    const int n = int(a.size());
    const int m = int(b.size());
    const int longest = std::max(n, m);
    if (std::min(n, m) < 3 || std::abs(n - m) * 2 > longest)
        return 1.0;
    std::vector<int> row(size_t(m) + 1);
    std::iota(row.begin(), row.end(), 0);
    for (int i = 1; i <= n; ++i) {
        int diagonal = row[0];
        row[0] = i;
        for (int j = 1; j <= m; ++j) {
            const int above = row[size_t(j)];
            row[size_t(j)] = std::min(
                {above + 1, row[size_t(j) - 1] + 1, diagonal + (a[i - 1] == b[j - 1] ? 0 : 1)});
            diagonal = above;
        }
    }
    const double cost = double(row[size_t(m)]) / longest;
    return cost <= 0.5 ? cost : 1.0;
}

/// The words of one source, split like the script's, each with the transcript word it came from.
struct Stream
{
    std::vector<int> ids; ///< into the vocabulary
    std::vector<int> word; ///< index into Source::words
};

struct Candidate
{
    int line = 0;
    Take take;
    int first = 0; ///< into Stream::ids
    int last = 0;
};

/// The places in @p stream where @p query is said, not overlapping each other (approximate
/// substring matching, Sellers 1980, on words).
void findTakes(const std::vector<int>& query, const Stream& stream,
    const std::vector<std::vector<float>>& costs, const std::vector<int>& costRow,
    std::vector<Candidate>* out, int line, int source)
{
    const int m = int(query.size());
    const int n = int(stream.ids.size());
    // Short lines must be said almost as written.
    const double allowed = m <= 2 ? 0.26 * m : m <= 4 ? 0.35 * m : 0.4 * m;
    std::vector<double> d(size_t(m) + 1);
    std::vector<int> from(size_t(m) + 1, 0);
    for (int i = 0; i <= m; ++i)
        d[size_t(i)] = i;
    struct End
    {
        double cost;
        int first;
        int last;
    };
    std::vector<End> ends;
    for (int j = 0; j < n; ++j) {
        double diagonal = d[0];
        int diagonalFrom = j;
        d[0] = 0.0;
        from[0] = j + 1;
        const int id = stream.ids[size_t(j)];
        for (int i = 1; i <= m; ++i) {
            const double left = d[size_t(i)];
            const int leftFrom = from[size_t(i)];
            double best = diagonal + costs[size_t(costRow[size_t(query[size_t(i) - 1])])][size_t(id)];
            int start = diagonalFrom;
            if (left + 1.0 < best) { // an extra word was said
                best = left + 1.0;
                start = leftFrom;
            }
            if (d[size_t(i) - 1] + 1.0 < best) { // a word of the line was left out
                best = d[size_t(i) - 1] + 1.0;
                start = from[size_t(i) - 1];
            }
            diagonal = left;
            diagonalFrom = leftFrom;
            d[size_t(i)] = best;
            from[size_t(i)] = start;
        }
        if (d[size_t(m)] <= allowed + 1e-9 && from[size_t(m)] <= j)
            ends.push_back({d[size_t(m)], from[size_t(m)], j});
    }
    std::stable_sort(ends.begin(), ends.end(), [m](const End& a, const End& b) {
        if (std::abs(a.cost - b.cost) > 1e-9)
            return a.cost < b.cost;
        return std::abs(a.last - a.first + 1 - m) < std::abs(b.last - b.first + 1 - m);
    });
    std::vector<bool> used(size_t(n), false);
    for (const End& e : ends) {
        bool free = true;
        for (int j = e.first; j <= e.last && free; ++j)
            free = !used[size_t(j)];
        if (!free)
            continue;
        for (int j = e.first; j <= e.last; ++j)
            used[size_t(j)] = true;
        const Take take {source, stream.word[size_t(e.first)], stream.word[size_t(e.last)],
            std::clamp(1.0 - e.cost / m, 0.0, 1.0)};
        out->push_back({line, take, e.first, e.last});
    }
}

} // namespace

QString decodeScript(const QByteArray& bytes)
{
    const auto encoding = QStringConverter::encodingForData(bytes);
    QStringDecoder decoder(encoding.value_or(QStringConverter::Utf8));
    QString text = decoder.decode(bytes);
    if (decoder.hasError())
        text = QString::fromLatin1(bytes);
    return text;
}

QStringList matchWords(const QString& text)
{
    QStringList out;
    QString word;
    const auto flush = [&] {
        if (!word.isEmpty())
            out.append(word);
        word.clear();
    };
    const QString composed = text.normalized(QString::NormalizationForm_C);
    for (const QChar c : composed) {
        if (c == QChar(0x00df) || c == QChar(0x1e9e)) // ß
            word += QLatin1String("ss");
        else if (c.toLower() == QChar(0x0451)) // Russian ё is often written е
            word += QChar(0x0435);
        else if (c.isLetterOrNumber() || c.isMark() || c.isSurrogate())
            word += c.toCaseFolded();
        else if (c != QLatin1Char('\'') && c != QChar(0x2019))
            flush();
    }
    flush();
    return out;
}

QStringList parseScript(const QString& content, const QString& suffix)
{
    QString text = content;
    text.remove(QLatin1Char('\r'));
    const QString format = suffix.toLower();
    const QStringList paragraphs = format == QLatin1String("srt") ? srtParagraphs(text)
        : format == QLatin1String("fountain")                    ? fountainParagraphs(text)
                                              : text.split(QLatin1Char('\n'));
    QStringList lines;
    for (const QString& p : paragraphs)
        addSentences(p, &lines);
    return lines;
}

QVector<QVector<Take>> matchTakes(const QStringList& lines, const QVector<Source>& sources)
{
    QHash<QString, int> vocabulary;
    QStringList words;
    const auto idOf = [&](const QString& word) {
        const auto it = vocabulary.constFind(word);
        if (it != vocabulary.constEnd())
            return it.value();
        const int id = int(words.size());
        vocabulary.insert(word, id);
        words.append(word);
        return id;
    };

    std::vector<Stream> streams(size_t(sources.size()));
    for (int s = 0; s < sources.size(); ++s) {
        for (int w = 0; w < sources[s].words.size(); ++w) {
            for (const QString& part : matchWords(sources[s].words[w].text)) {
                streams[size_t(s)].ids.push_back(idOf(part));
                streams[size_t(s)].word.push_back(w);
            }
        }
    }

    // Lines with the same words are searched once.
    std::vector<std::vector<int>> queries(size_t(lines.size()));
    QVector<int> sameAs(lines.size(), -1);
    QHash<QString, int> firstWith;
    for (int i = 0; i < lines.size(); ++i) {
        const QStringList parts = matchWords(lines[i]);
        const QString key = parts.join(QLatin1Char(' '));
        sameAs[i] = firstWith.value(key, i);
        firstWith.insert(key, sameAs[i]);
        if (sameAs[i] != i)
            continue;
        for (const QString& part : parts)
            queries[size_t(i)].push_back(idOf(part));
    }

    // Each script word against each word of the vocabulary, once.
    std::vector<int> costRow(size_t(words.size()), -1);
    std::vector<std::vector<float>> costs;
    for (const auto& query : queries) {
        for (const int id : query) {
            if (costRow[size_t(id)] >= 0)
                continue;
            costRow[size_t(id)] = int(costs.size());
            std::vector<float> row(size_t(words.size()));
            for (int other = 0; other < words.size(); ++other)
                row[size_t(other)] = float(wordCost(words[id], words[other]));
            costs.push_back(std::move(row));
        }
    }

    std::vector<Candidate> candidates;
    for (int i = 0; i < lines.size(); ++i) {
        if (queries[size_t(i)].empty())
            continue;
        for (int s = 0; s < sources.size(); ++s)
            findTakes(queries[size_t(i)], streams[size_t(s)], costs, costRow, &candidates, i, s);
    }

    // Where two lines claim the same words, the longer and more exact match keeps them.
    const auto weight = [&](const Candidate& c) {
        return double(queries[size_t(c.line)].size()) * (c.take.score - 0.4);
    };
    std::stable_sort(candidates.begin(), candidates.end(),
        [&](const Candidate& a, const Candidate& b) { return weight(a) > weight(b); });
    std::vector<std::vector<bool>> used;
    for (const Stream& s : streams)
        used.emplace_back(s.ids.size(), false);
    QVector<QVector<Take>> takes(lines.size());
    for (const Candidate& c : candidates) {
        std::vector<bool>& taken = used[size_t(c.take.source)];
        int overlap = 0;
        for (int j = c.first; j <= c.last; ++j)
            overlap += taken[size_t(j)] ? 1 : 0;
        if (overlap * 3 > c.last - c.first + 1)
            continue;
        for (int j = c.first; j <= c.last; ++j)
            taken[size_t(j)] = true;
        takes[c.line].append(c.take);
    }
    for (int i = 0; i < lines.size(); ++i) {
        std::sort(takes[i].begin(), takes[i].end(), [](const Take& a, const Take& b) {
            const int sa = int(std::lround(a.score * 20));
            const int sb = int(std::lround(b.score * 20));
            if (sa != sb)
                return sa > sb;
            return a.source != b.source ? a.source > b.source : a.firstWord > b.firstWord;
        });
        if (sameAs[i] != i)
            takes[i] = takes[sameAs[i]];
    }
    return takes;
}

TimelineData buildTimeline(const QStringList& lines, const QVector<QVector<Take>>& takes,
    const QVector<Source>& sources, const BuildOptions& options)
{
    TimelineData tl;
    tl.name = options.name;
    tl.fps = options.fps;
    tl.width = std::max(1, options.width);
    tl.height = std::max(1, options.height);
    const auto addLane = [&tl] {
        tl.videoTracks.emplace_back();
        tl.videoTracks.back().id = tl.allocateId();
        tl.videoTracks.back().type = TrackType::Video;
        tl.audioTracks.emplace_back();
        tl.audioTracks.back().id = tl.allocateId();
        tl.audioTracks.back().type = TrackType::Audio;
    };
    addLane();
    std::vector<int64_t> laneEnd {0};

    int64_t pos = 0;
    quint64 group = 0;
    for (int i = 0; i < lines.size(); ++i) {
        const QVector<Take> found = takes.value(i);
        if (found.isEmpty()) {
            const double seconds = std::max(1.0, matchWords(lines[i]).size() / kWordsPerSecond);
            const int64_t length
                = std::max<int64_t>(1, std::llround(seconds * options.fps.toDouble()));
            if (!tl.markers.isEmpty() && tl.markers.last().frame == pos) {
                tl.markers.last().note += QLatin1Char('\n') + lines[i];
            } else {
                Marker m;
                m.frame = pos;
                m.name = options.missingName;
                m.note = lines[i];
                m.color = QColor(0xd9, 0x4a, 0x4a);
                m.duration = options.gaps ? length : 1;
                tl.markers.append(m);
            }
            if (options.gaps)
                pos += length;
            continue;
        }
        int64_t advance = 0;
        for (int t = 0; t < found.size(); ++t) {
            const Take& take = found[t];
            const Source& src = sources[take.source];
            const TranscriptWord& first = src.words[take.firstWord];
            const TranscriptWord& last = src.words[take.lastWord];
            // A little air around the words, but none of the neighbouring ones.
            int64_t in = std::max<int64_t>(0, first.startUs - kHandleBeforeUs);
            if (take.firstWord > 0)
                in = std::max(in, std::min(first.startUs, src.words[take.firstWord - 1].endUs));
            int64_t out = last.endUs + kHandleAfterUs;
            if (take.lastWord + 1 < src.words.size())
                out = std::min(out, std::max(last.endUs, src.words[take.lastWord + 1].startUs));
            if (src.durationUs > 0)
                out = std::min(out, src.durationUs);

            ClipData clip;
            clip.kind = ClipKind::Media;
            clip.mediaId = src.mediaId;
            clip.name = src.name;
            clip.start = pos;
            clip.duration = std::max<int64_t>(1, usToFramesCeil(out - in, options.fps));
            clip.sourceInUs = in;
            clip.sourceDurationUs = src.durationUs;
            clip.linkGroup = ++group;
            clip.enabled = t == 0;
            if (t == 0)
                advance = clip.duration;

            // The best take on the first track; the others on the first one above that is free.
            size_t lane = 0;
            if (t > 0) {
                lane = 1;
                while (lane < laneEnd.size() && laneEnd[lane] > pos)
                    ++lane;
                if (lane == laneEnd.size()) {
                    addLane();
                    laneEnd.push_back(0);
                }
            }
            laneEnd[lane] = pos + clip.duration;
            if (src.hasVideo) {
                clip.id = tl.allocateId();
                tl.videoTracks[lane].clips.push_back(clip);
            }
            if (src.hasAudio) {
                clip.id = tl.allocateId();
                clip.audioStream = src.audioStream > 0 ? src.audioStream : -1;
                tl.audioTracks[lane].clips.push_back(clip);
            }
        }
        pos += advance;
    }
    return tl;
}

} // namespace kk::script
