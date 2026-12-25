// SPDX-License-Identifier: GPL-3.0-or-later
// Edit by text, the logic (spec 292): the words of a timeline, the cuts their removal makes, and
// the transcripts in the project file.
#include "core/EditOps.h"
#include "core/MediaItem.h"
#include "core/MediaPool.h"
#include "core/Project.h"
#include "core/Retime.h"
#include "core/ScriptMatch.h"
#include "core/Serialization.h"
#include "core/TranscriptEdit.h"
#include "media/WavWriter.h"

#include <QElapsedTimer>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QTest>

#include <cmath>
#include <random>

using namespace kk;
using textedit::Token;

namespace {

/// A media item that exists only in memory, with words every @p step µs, each 0.6 step long.
MediaItem spoken(const QString& id, int words, int64_t step = 500'000)
{
    MediaItem item;
    item.id = id;
    item.name = id;
    item.info.hasAudio = true;
    item.info.durationUs = int64_t(words + 1) * step;
    MediaTranscript t;
    t.mediaDurationUs = item.info.durationUs;
    t.language = QStringLiteral("en");
    for (int i = 0; i < words; ++i) {
        const int64_t a = 200'000 + i * step;
        t.words.append({QStringLiteral("w%1").arg(i), a, a + step * 6 / 10});
    }
    item.transcripts = {t};
    return item;
}

ClipData makeClip(TimelineData& d, const MediaItem& item, int64_t start, int64_t duration,
    int64_t sourceInUs = 0)
{
    ClipData c;
    c.id = d.nextId++;
    c.mediaId = item.id;
    c.start = start;
    c.duration = duration;
    c.sourceInUs = sourceInUs;
    c.sourceDurationUs = item.info.durationUs;
    return c;
}

textedit::ItemLookup lookup(const QVector<MediaItem>& items)
{
    return [items](const QString& id) -> const MediaItem* {
        for (const MediaItem& m : items)
            if (m.id == id)
                return &m;
        return nullptr;
    };
}

QStringList texts(const QVector<Token>& tokens)
{
    QStringList out;
    for (const Token& t : tokens)
        if (t.kind == Token::Kind::Word)
            out.append(t.text);
    return out;
}

int indexOf(const QVector<Token>& tokens, const QString& word)
{
    for (int i = 0; i < tokens.size(); ++i)
        if (tokens[i].text == word)
            return i;
    return -1;
}

/// V1 + A1 linked clips of one item, music on A2.
TimelineData linkedTimeline(const MediaItem& item, const MediaItem& music)
{
    TimelineData d = makeDefaultTimeline(QStringLiteral("t"), {25, 1}, 1920, 1080, 1, 2);
    ClipData v = makeClip(d, item, 0, 250);
    ClipData a = makeClip(d, item, 0, 250);
    v.linkGroup = a.linkGroup = 500;
    d.videoTracks[0].clips = {v};
    d.audioTracks[0].clips = {a};
    d.audioTracks[1].clips = {makeClip(d, music, 0, 400)};
    d.nextId = 1000;
    return d;
}

} // namespace

class TestTextEdit : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void wordsFollowTrimAndSpeed_data()
    {
        QTest::addColumn<int>("num");
        QTest::addColumn<int>("den");
        QTest::newRow("25") << 25 << 1;
        QTest::newRow("23.976") << 24000 << 1001;
        QTest::newRow("29.97") << 30000 << 1001;
    }

    void wordsFollowTrimAndSpeed()
    {
        QFETCH(int, num);
        QFETCH(int, den);
        const Rational fps {num, den};
        const double rate = fps.toDouble();
        const MediaItem item = spoken(QStringLiteral("a"), 20);
        TimelineData d = makeDefaultTimeline(QStringLiteral("t"), fps);
        // Trimmed: from 2 s for 3 s.
        d.audioTracks[0].clips = {makeClip(d, item, 100, std::llround(3 * rate), 2'000'000)};
        auto tokens = textedit::timelineTokens(d, lookup({item}));
        QCOMPARE(texts(tokens), QStringList({"w4", "w5", "w6", "w7", "w8", "w9"}));
        QVERIFY(std::abs(tokens[0].start - (100 + 0.2 * rate)) < 0.01);

        // Twice as fast: the same source takes half the frames.
        d.audioTracks[0].clips[0].speed = 2.0;
        d.audioTracks[0].clips[0].duration = std::llround(1.5 * rate);
        tokens = textedit::timelineTokens(d, lookup({item}));
        QCOMPARE(texts(tokens).size(), 6);
        QVERIFY(std::abs(tokens[0].start - (100 + 0.1 * rate)) < 0.01);

        // Reverse from 5 s: the words come in the opposite order.
        d.audioTracks[0].clips[0].speed = -1.0;
        d.audioTracks[0].clips[0].sourceInUs = 5'000'000;
        d.audioTracks[0].clips[0].duration = std::llround(3 * rate);
        tokens = textedit::timelineTokens(d, lookup({item}));
        QCOMPARE(texts(tokens), QStringList({"w9", "w8", "w7", "w6", "w5", "w4"}));

        // Two clips of the same media, the later part first.
        d.audioTracks[0].clips = {makeClip(d, item, 0, std::llround(rate), 4'000'000),
            makeClip(d, item, std::llround(rate), std::llround(rate), 0)};
        tokens = textedit::timelineTokens(d, lookup({item}));
        QCOMPARE(texts(tokens), QStringList({"w8", "w9", "w0", "w1"}));
        QVERIFY(tokens[0].paragraph && tokens[2].paragraph && !tokens[1].paragraph);
    }

    void missingAndStaleTranscripts()
    {
        MediaItem item = spoken(QStringLiteral("a"), 4);
        MediaItem bare = item;
        bare.id = QStringLiteral("b");
        bare.transcripts.clear();
        TimelineData d = makeDefaultTimeline(QStringLiteral("t"), {25, 1});
        d.audioTracks[0].clips = {makeClip(d, item, 0, 50), makeClip(d, bare, 50, 50)};
        auto tokens = textedit::timelineTokens(d, lookup({item, bare}));
        QCOMPARE(tokens.last().kind, Token::Kind::Missing);
        QVERIFY(!tokens.last().stale);
        // The file is longer now: the words are not used any more.
        item.info.durationUs += 1'000'000;
        tokens = textedit::timelineTokens(d, lookup({item, bare}));
        QCOMPARE(tokens.first().kind, Token::Kind::Missing);
        QVERIFY(tokens.first().stale);

        // A changed file on disk (modification time).
        MediaTranscript t;
        t.fileModifiedMs = 1'000'000;
        QVERIFY(!transcripts::isStale(t, 1'001'000, 0));
        QVERIFY(transcripts::isStale(t, 1'010'000, 0));
        QVERIFY(!transcripts::isStale(t, 0, 0)); // offline
    }

    void deleteCutsLinkedAndSyncLockedTracks()
    {
        const MediaItem item = spoken(QStringLiteral("a"), 18);
        MediaItem music = spoken(QStringLiteral("m"), 0);
        music.info.durationUs = 60'000'000;
        TimelineData d = linkedTimeline(item, music);
        auto tokens = textedit::timelineTokens(d, lookup({item, music}));
        const int i = indexOf(tokens, QStringLiteral("w4"));
        const auto range = textedit::cutRange(d, tokens, i, i + 1); // w4 w5
        // In the silence before w4 and before w6, on frames.
        QVERIFY(range.in >= std::llround(2.0 * 25) && range.in <= std::llround(2.2 * 25));
        QVERIFY(range.out >= std::llround(3.0 * 25) && range.out <= std::llround(3.2 * 25));
        const int64_t length = range.out - range.in;
        QCOMPARE(textedit::removeRanges(d, tokens, {range}), 1);
        QString why;
        QVERIFY2(editops::checkInvariants(d, &why), qPrintable(why));
        for (const auto* list : {&d.videoTracks, &d.audioTracks}) {
            QCOMPARE((*list)[0].clips.size(), size_t(2));
            QCOMPARE((*list)[0].clips.back().end(), int64_t(250) - length);
        }
        QCOMPARE(d.audioTracks[1].clips.back().end(), int64_t(400) - length);
        tokens = textedit::timelineTokens(d, lookup({item, music}));
        QCOMPARE(texts(tokens).size(), 16);
        QVERIFY(indexOf(tokens, QStringLiteral("w4")) < 0);
        QVERIFY(indexOf(tokens, QStringLiteral("w5")) < 0);
        QVERIFY(indexOf(tokens, QStringLiteral("w3")) >= 0);
        QVERIFY(indexOf(tokens, QStringLiteral("w6")) >= 0);
    }

    void lockedTracksAreRespected()
    {
        const MediaItem item = spoken(QStringLiteral("a"), 18);
        const MediaItem music = spoken(QStringLiteral("m"), 0);
        TimelineData d = linkedTimeline(item, music);
        auto tokens = textedit::timelineTokens(d, lookup({item, music}));
        const auto range = textedit::cutRange(d, tokens, 3, 3);
        // The linked picture is locked: nothing may change.
        d.videoTracks[0].locked = true;
        const TimelineData before = d;
        QCOMPARE(textedit::removeRanges(d, tokens, {range}), 0);
        QVERIFY(d == before);
        // A locked music track stays; the rest is cut.
        d.videoTracks[0].locked = false;
        d.audioTracks[1].locked = true;
        QCOMPARE(textedit::removeRanges(d, tokens, {range}), 1);
        QCOMPARE(d.audioTracks[1].clips.back().end(), int64_t(400));
    }

    void wholeClipGoesWithAllItsWords()
    {
        const MediaItem item = spoken(QStringLiteral("a"), 4);
        TimelineData d = makeDefaultTimeline(QStringLiteral("t"), {25, 1});
        d.audioTracks[0].clips = {makeClip(d, item, 0, 60), makeClip(d, item, 60, 60)};
        const auto tokens = textedit::timelineTokens(d, lookup({item}));
        const auto range = textedit::cutRange(d, tokens, 0, 3);
        QCOMPARE(range.in, int64_t(0));
        QCOMPARE(range.out, int64_t(60));
    }

    void randomDeletesKeepInvariants_data()
    {
        QTest::addColumn<int>("seed");
        for (int s = 1; s <= 8; ++s)
            QTest::newRow(qPrintable(QString::number(s))) << s;
    }

    void randomDeletesKeepInvariants()
    {
        QFETCH(int, seed);
        std::mt19937 rng {uint32_t(seed)};
        const auto pick = [&rng](int n) { return int(rng() % uint32_t(n)); };
        const Rational fps = seed % 2 ? Rational {30000, 1001} : Rational {24000, 1001};
        const MediaItem item = spoken(QStringLiteral("a"), 80, 300'000);
        const MediaItem music = spoken(QStringLiteral("m"), 0);
        TimelineData d = makeDefaultTimeline(QStringLiteral("t"), fps, 1920, 1080, 1, 2);
        int64_t at = 0;
        for (int i = 0; i < 6; ++i) {
            ClipData c = makeClip(d, item, at, 40 + pick(200), pick(8) * 1'000'000);
            c.speed = i == 3 ? 1.5 : i == 4 ? -1.0 : 1.0;
            if (c.speed < 0)
                c.sourceInUs = 20'000'000;
            d.audioTracks[0].clips.push_back(c);
            at = c.end() + (pick(3) == 0 ? pick(20) : 0);
        }
        d.audioTracks[1].clips = {makeClip(d, music, 0, at)};
        d.nextId = 1000;
        for (int round = 0; round < 40; ++round) {
            const auto tokens = textedit::timelineTokens(d, lookup({item, music}), {0.3});
            if (tokens.isEmpty())
                break;
            const int a = pick(int(tokens.size()));
            const int b = std::min(int(tokens.size()) - 1, a + pick(6));
            const auto range = textedit::cutRange(d, tokens, a, b);
            QVERIFY(range.out > range.in);
            const int64_t before = d.duration();
            textedit::removeRanges(d, tokens, {range});
            QString why;
            QVERIFY2(editops::checkInvariants(d, &why), qPrintable(why));
            QVERIFY(d.duration() < before);
        }
    }

    void fillersAndPauses()
    {
        MediaItem item = spoken(QStringLiteral("a"), 10);
        auto& words = item.transcripts[0].words;
        words[1].text = QStringLiteral("Um,");
        words[2].text = QStringLiteral("uh");
        words[5].text = QStringLiteral("you");
        words[6].text = QStringLiteral("Know.");
        for (int i = 8; i < words.size(); ++i) { // a long silence before w8
            words[i].startUs += 3'000'000;
            words[i].endUs += 3'000'000;
        }
        item.info.durationUs = item.transcripts[0].mediaDurationUs = 9'000'000;
        TimelineData d = makeDefaultTimeline(QStringLiteral("t"), {25, 1});
        d.audioTracks[0].clips = {makeClip(d, item, 0, 225)};
        d.nextId = 100;
        auto tokens = textedit::timelineTokens(d, lookup({item}));
        const auto runs
            = textedit::fillerRuns(tokens, textedit::defaultFillers("en") << "you know");
        QCOMPARE(runs.size(), 2);
        QCOMPARE(runs[0], std::make_pair(1, 2));
        QCOMPARE(runs[1], std::make_pair(5, 6));
        QVERIFY(std::any_of(tokens.begin(), tokens.end(),
            [](const Token& t) { return t.kind == Token::Kind::Pause; }));
        QVector<textedit::Range> ranges;
        for (const auto& [a, b] : runs)
            ranges.append(textedit::cutRange(d, tokens, a, b));
        QCOMPARE(textedit::removeRanges(d, tokens, ranges), 2);
        tokens = textedit::timelineTokens(d, lookup({item}));
        QCOMPARE(texts(tokens), QStringList({"w0", "w3", "w4", "w7", "w8", "w9"}));

        const auto pauses = textedit::pauseRanges(d, tokens, 1.0);
        QCOMPARE(pauses.size(), 1);
        const int64_t before = d.duration();
        QCOMPARE(textedit::removeRanges(d, tokens, pauses), 1);
        QVERIFY(before - d.duration() > 70); // about 3 s
        tokens = textedit::timelineTokens(d, lookup({item}));
        QCOMPARE(texts(tokens).size(), 6);
        QVERIFY(textedit::pauseRanges(d, tokens, 1.0).isEmpty());
    }

    void saveAndLoad()
    {
        QTemporaryDir dir;
        const QString wav = dir.filePath(QStringLiteral("a.wav"));
        media::WavWriter w;
        QVERIFY(w.open(wav, 48000, 1, 16));
        std::vector<float> second(48000, 0.1f);
        w.write(second.data(), 48000);
        w.close();
        Project p;
        const ImportResult r = p.importMedia({wav});
        QCOMPARE(r.importedIds.size(), 1);
        MediaTranscript t;
        t.audioStream = 0;
        t.language = QStringLiteral("de");
        t.fileModifiedMs = MediaPool::modifiedMsOf(wav);
        t.mediaDurationUs = 1'000'000;
        t.words = {{QStringLiteral("Grüß"), 100'000, 300'000},
            {QStringLiteral("dich"), 400'000, 700'000}};
        p.beginEdit(QStringLiteral("t"));
        QVERIFY(p.mediaPool()->setTranscript(r.importedIds[0], t));
        p.endEdit();
        const QString path = dir.filePath(QStringLiteral("p.kinoklip"));
        QString error;
        QVERIFY2(p.save(path, &error), qPrintable(error));
        Project loaded;
        QVERIFY2(loaded.load(path, &error), qPrintable(error));
        const MediaItem* item = loaded.mediaPool()->item(r.importedIds[0]);
        QVERIFY(item && item->transcript(0));
        QVERIFY(*item->transcript(0) == t);
        // An older project has no such key.
        QJsonObject json = serialization::mediaPoolToJson(p.mediaPool()->state(), QDir(dir.path()));
        QString text = QString::fromUtf8(QJsonDocument(json).toJson());
        QVERIFY(text.contains(QLatin1String("transcripts")));
        p.undo();
        json = serialization::mediaPoolToJson(p.mediaPool()->state(), QDir(dir.path()));
        QVERIFY(!QString::fromUtf8(QJsonDocument(json).toJson())
                     .contains(QLatin1String("transcripts")));
    }

    void twentyThousandWordsStayFast()
    {
        const MediaItem item = spoken(QStringLiteral("a"), 20000, 360'000); // two hours
        TimelineData d = makeDefaultTimeline(QStringLiteral("t"), {25, 1});
        d.audioTracks[0].clips = {makeClip(d, item, 0, 2 * 3600 * 25 + 500)};
        d.nextId = 100;
        const auto find = lookup({item});
        QElapsedTimer timer;
        timer.start();
        auto tokens = textedit::timelineTokens(d, find);
        for (int i = 0; i < 20; ++i) {
            const auto range = textedit::cutRange(d, tokens, 5000 + i * 100, 5000 + i * 100 + 3);
            textedit::removeRanges(d, tokens, {range});
            tokens = textedit::timelineTokens(d, find);
        }
        QVERIFY(texts(tokens).size() < 20000);
        qInfo() << "20 edits of 20,000 words:" << timer.elapsed() << "ms";
        QVERIFY(timer.elapsed() < 6000);
    }
    void scriptIsSplitIntoSpokenLines()
    {
        QCOMPARE(script::parseScript(QStringLiteral("One two three. Four five six!\r\n\r\nSeven eight"), QStringLiteral("txt")),
            (QStringList {QStringLiteral("One two three."), QStringLiteral("Four five six!"), QStringLiteral("Seven eight")}));
        // A short sentence stays with its neighbour.
        QCOMPARE(script::parseScript(QStringLiteral("Hi. We are back again. Good."), {}),
            (QStringList {QStringLiteral("Hi. We are back again. Good.")}));
        const QString fountain = QStringLiteral("Title: Test\n\nINT. ROOM - DAY\n\nShe sits down.\n\n"
                                                "ANNA\n(quietly)\nI told you *never* to come.\n\nCUT TO:\n\n"
                                                "BEN\nBut here I am. [[note]]\n");
        QCOMPARE(script::parseScript(fountain, QStringLiteral("fountain")),
            (QStringList {QStringLiteral("I told you never to come."), QStringLiteral("But here I am.")}));
        const QString srt = QStringLiteral("1\n00:00:01,000 --> 00:00:02,000\n<i>This sentence runs</i>\n\n"
                                           "2\n00:00:02,000 --> 00:00:03,000\nover two cues.\n");
        QCOMPARE(script::parseScript(srt, QStringLiteral("srt")),
            (QStringList {QStringLiteral("This sentence runs over two cues.")}));
        QCOMPARE(script::decodeScript(QByteArray("Gr\xfc\xdf")), QString::fromUtf8("Grüß"));
    }

    void scriptLinesFindTheirTakes()
    {
        // One word per half second.
        const auto say = [](const QString& id, const QString& text) {
            script::Source src;
            src.mediaId = id;
            src.name = id;
            src.hasVideo = true;
            int64_t at = 1'000'000;
            for (const QString& w : text.split(QLatin1Char(' '))) {
                src.words.append({w, at, at + 400'000});
                at += 500'000;
            }
            src.durationUs = at + 1'000'000;
            return src;
        };
        const QVector<script::Source> sources {
            // 0-6 a take with a wrong word, then a flub, then a clean take.
            say(QStringLiteral("a"), QString::fromUtf8("Welcome back to the wood shop everybody um today we "
                "build today we build a small shelf")),
            // German with a misheard umlaut, Russian with other punctuation and ё.
            say(QStringLiteral("b"), QString::fromUtf8("welcome back to the workshop, everybody. Wir bauen heute ein "
                "kleines Regal fur die Strasse. Все еще, впереди - много работы")),
        };
        const QStringList lines {
            QStringLiteral("Welcome back to the workshop, everybody!"),
            QStringLiteral("Today we build a small shelf."),
            QStringLiteral("This line was never recorded at all."),
            QString::fromUtf8("Wir bauen heute ein kleines Regal für die Straße."),
            QString::fromUtf8("Всё ещё впереди много работы…"),
        };
        const auto takes = script::matchTakes(lines, sources);
        QCOMPARE(takes.size(), 5);
        // The exact take of "b" wins over "a" ("wood shop").
        QCOMPARE(takes[0].size(), 2);
        QCOMPARE(takes[0][0].source, 1);
        QCOMPARE(takes[0][0].firstWord, 0);
        QCOMPARE(takes[0][0].lastWord, 5);
        QCOMPARE(takes[0][1].source, 0);
        QCOMPARE(takes[0][1].firstWord, 0);
        // The clean repeat is best.
        QVERIFY(!takes[1].isEmpty());
        QCOMPARE(takes[1][0].source, 0);
        QCOMPARE(sources[0].words[takes[1][0].firstWord].text, QStringLiteral("today"));
        QCOMPARE(takes[1][0].firstWord, 11);
        QCOMPARE(takes[1][0].lastWord, 16);
        QVERIFY(takes[2].isEmpty());
        QCOMPARE(takes[3].size(), 1);
        QCOMPARE(takes[3][0].source, 1);
        QCOMPARE(takes[3][0].firstWord, 6);
        QCOMPARE(takes[3][0].lastWord, 14);
        QCOMPARE(takes[4].size(), 1);
        QCOMPARE(takes[4][0].firstWord, 15);

        script::BuildOptions options;
        options.name = QStringLiteral("Script");
        options.missingName = QStringLiteral("Missing line");
        const TimelineData tl = script::buildTimeline(lines, takes, sources, options);
        const auto& best = tl.videoTracks[0].clips;
        QCOMPARE(int(best.size()), 4);
        QCOMPARE(best[0].mediaId, QStringLiteral("b"));
        QCOMPARE(best[0].start, 0);
        QCOMPARE(best[1].start, best[0].end());
        for (const ClipData& c : best)
            QVERIFY(c.enabled);
        QVERIFY(tl.videoTracks.size() >= 2);
        QCOMPARE(tl.videoTracks.size(), tl.audioTracks.size());
        for (size_t t = 1; t < tl.videoTracks.size(); ++t) {
            for (const ClipData& c : tl.videoTracks[t].clips)
                QVERIFY(!c.enabled);
        }
        QCOMPARE(tl.videoTracks[1].clips.front().start, 0);
        QCOMPARE(int(tl.audioTracks[0].clips.size()), 4);
        QCOMPARE(tl.markers.size(), 1);
        QCOMPARE(tl.markers[0].note, lines[2]);
        QCOMPARE(tl.markers[0].frame, best[1].end());
        QCOMPARE(best[2].start, tl.markers[0].frame + tl.markers[0].duration);
        options.gaps = false;
        const TimelineData tight = script::buildTimeline(lines, takes, sources, options);
        QCOMPARE(tight.videoTracks[0].clips[2].start, tight.videoTracks[0].clips[1].end());
    }

    void longScriptsMatchQuickly()
    {
        std::mt19937 random(7);
        const auto word = [&random] {
            QString w;
            for (int i = 0, n = 3 + int(random() % 6); i < n; ++i)
                w += QChar(u'a' + int(random() % 26));
            return w;
        };
        script::Source src;
        src.mediaId = QStringLiteral("a");
        QStringList lines;
        for (int l = 0; l < 300; ++l) {
            QStringList line;
            for (int i = 0; i < 12; ++i)
                line.append(word());
            lines.append(line.join(QLatin1Char(' ')));
            for (int take = 0; take < 3; ++take) {
                for (int i = 0; i < 12; ++i) {
                    // Every take has one wrong word.
                    const int64_t at = src.words.size() * 400'000;
                    src.words.append({i == take + 2 ? word() : line[i], at, at + 300'000});
                }
            }
        }
        QElapsedTimer timer;
        timer.start();
        const auto takes = script::matchTakes(lines, {src});
        qInfo() << "300 lines against 10,800 words:" << timer.elapsed() << "ms";
        for (int l = 0; l < lines.size(); ++l) {
            QCOMPARE(takes[l].size(), 3);
            QCOMPARE(takes[l][0].firstWord, l * 36 + 24);
        }
        QVERIFY(timer.elapsed() < 20000);
    }
};

QTEST_GUILESS_MAIN(TestTextEdit)
#include "test_textedit.moc"
