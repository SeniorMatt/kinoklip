// SPDX-License-Identifier: GPL-3.0-or-later
// Subtitles from Audio (spec 290): turning recognised words into subtitle lines and placing them
// on the timeline (line length, one or two lines, pauses, gaps, frame rates, trimmed range).
#include "core/CaptionAnimation.h"
#include "core/Subtitles.h"
#include "transcribe/Segmenter.h"

#include <QTest>

using namespace kk;
using namespace kk::transcribe;

namespace {

/// One segment of words, each 400 ms long, with @p gapUs between them, starting at @p startUs.
Transcript speech(const QStringList& words, int64_t startUs = 0, int64_t gapUs = 0)
{
    Segment seg;
    seg.startUs = startUs;
    int64_t t = startUs;
    for (const QString& w : words) {
        seg.words.push_back({w, t, t + 400'000});
        t += 400'000 + gapUs;
    }
    seg.endUs = seg.words.isEmpty() ? startUs : seg.words.last().endUs;
    seg.text = words.join(QLatin1Char(' '));
    Transcript tr;
    tr.segments.push_back(seg);
    tr.language = QStringLiteral("en");
    return tr;
}

int maxLineLength(const QVector<Cue>& cues)
{
    int longest = 0;
    for (const Cue& c : cues)
        for (const QString& line : c.text.split(QLatin1Char('\n')))
            longest = std::max<int>(longest, int(line.size()));
    return longest;
}

} // namespace

class TestTranscribeSegmenter : public QObject
{
    Q_OBJECT
private slots:
    void emptyTranscriptGivesNoCues()
    {
        QVERIFY(segmentTranscript(Transcript {}, LayoutOptions {}).isEmpty());
    }

    void shortSpeechIsOneCue()
    {
        const QVector<Cue> cues = segmentTranscript(speech({"Hello", "there", "friend"}), {});
        QCOMPARE(cues.size(), 1);
        QCOMPARE(cues[0].text, QStringLiteral("Hello there friend"));
        QCOMPARE(cues[0].words.size(), 3);
        QCOMPARE(cues[0].startUs, int64_t(0));
    }

    void lineLengthLimitIsKept()
    {
        QStringList words;
        for (int i = 0; i < 40; ++i)
            words << QStringLiteral("word%1").arg(i);
        for (const int limit : {15, 25, 42, 80}) {
            LayoutOptions o;
            o.maxCharsPerLine = limit;
            const QVector<Cue> cues = segmentTranscript(speech(words), o);
            QVERIFY(cues.size() > 1 || limit == 80);
            QVERIFY2(maxLineLength(cues) <= limit, qPrintable(QString::number(limit)));
        }
    }

    void singleLineNeverBreaksInsideACue()
    {
        QStringList words;
        for (int i = 0; i < 20; ++i)
            words << QStringLiteral("alpha");
        LayoutOptions o;
        o.maxCharsPerLine = 20;
        o.maxLines = 1;
        const QVector<Cue> cues = segmentTranscript(speech(words), o);
        QVERIFY(cues.size() > 1);
        for (const Cue& c : cues)
            QVERIFY(!c.text.contains(QLatin1Char('\n')));
    }

    void doubleLineUsesTwoLinesBeforeStartingANewCue()
    {
        QStringList words;
        for (int i = 0; i < 12; ++i)
            words << QStringLiteral("alpha");
        LayoutOptions o;
        o.maxCharsPerLine = 20;
        o.maxLines = 2;
        const QVector<Cue> cues = segmentTranscript(speech(words), o);
        QVERIFY(cues.size() >= 2);
        QVERIFY(cues[0].text.contains(QLatin1Char('\n')));
        for (const Cue& c : cues)
            QVERIFY(c.text.count(QLatin1Char('\n')) <= 1);
    }

    void aLongPauseEndsTheCue()
    {
        Transcript tr = speech({"One", "two"});
        const Transcript later = speech({"Three", "four"}, 6'000'000);
        tr.segments += later.segments;
        const QVector<Cue> cues = segmentTranscript(tr, {});
        QCOMPARE(cues.size(), 2);
        QCOMPARE(cues[0].text, QStringLiteral("One two"));
        QCOMPARE(cues[1].text, QStringLiteral("Three four"));
        QVERIFY(cues[1].startUs >= 6'000'000 - 1);
    }

    // As whisper.cpp gave it for a real recording: "country." ran on to the end of the silence after it.
    void aWordDoesNotLastThroughTheSilenceAfterIt()
    {
        Transcript tr = speech({"for", "your", "country."});
        tr.segments[0].words[2].endUs = tr.segments[0].endUs = 10'000'000;
        tr.segments += speech({"And", "so"}, 10'100'000).segments;
        const QVector<Cue> cues = segmentTranscript(tr, {});
        QCOMPARE(cues.size(), 2);
        QCOMPARE(cues[0].text, QStringLiteral("for your country."));
        QVERIFY2(cues[0].endUs < 3'000'000, qPrintable(QString::number(cues[0].endUs)));
        QVERIFY(cues[0].words[2].endUs < 3'000'000);
        QVERIFY(cues[1].startUs >= 10'000'000);
    }

    // The transcript itself too: deleting "country." in the Transcript panel must not cut the silence.
    void limitWordLengthsFreesTheSilence()
    {
        Transcript tr = speech({"for", "your", "country."});
        tr.segments[0].words[2].endUs = tr.segments[0].endUs = 10'000'000;
        const Word first = tr.segments[0].words[0];
        limitWordLengths(&tr);
        QVERIFY(tr.segments[0].words[2].endUs < 3'000'000);
        QCOMPARE(tr.segments[0].endUs, tr.segments[0].words[2].endUs);
        QCOMPARE(tr.segments[0].words[0], first);
    }

    void cuesNeverOverlapAndKeepOrder()
    {
        QStringList words;
        for (int i = 0; i < 60; ++i)
            words << QStringLiteral("speech%1").arg(i);
        const QVector<Cue> cues = segmentTranscript(speech(words, 0, 100'000), {});
        QVERIFY(cues.size() > 3);
        for (int i = 1; i < cues.size(); ++i)
            QVERIFY(cues[i].startUs >= cues[i - 1].endUs);
        for (const Cue& c : cues)
            QVERIFY(c.endUs > c.startUs);
    }

    void everyWordKeepsItsTimeRelativeToTheCue()
    {
        const QVector<Cue> cues = segmentTranscript(speech({"a", "b", "c"}, 2'000'000), {});
        QCOMPARE(cues.size(), 1);
        QCOMPARE(cues[0].words.size(), 3);
        for (int i = 1; i < cues[0].words.size(); ++i)
            QVERIFY(cues[0].words[i].startUs >= cues[0].words[i - 1].startUs);
    }

    void segmentWithoutWordsSpreadsTheWords()
    {
        Segment seg;
        seg.startUs = 1'000'000;
        seg.endUs = 4'000'000;
        seg.text = QStringLiteral("no word times here");
        Transcript tr;
        tr.segments.push_back(seg);
        const QVector<Cue> cues = segmentTranscript(tr, {});
        QCOMPARE(cues.size(), 1);
        QCOMPARE(cues[0].words.size(), 4);
    }

    void placingUsesTheFrameRate()
    {
        const QVector<Cue> cues = segmentTranscript(speech({"Hello", "world"}, 2'000'000), {});
        QCOMPARE(cues.size(), 1);
        for (const Rational fps : {Rational {24, 1}, Rational {25, 1}, Rational {30000, 1001},
                 Rational {60, 1}}) {
            const QVector<ClipData> clips = placeCaptions(cues, fps, 0, 0);
            QCOMPARE(clips.size(), 1);
            QVERIFY(std::abs(clips[0].start - cues[0].startUs * fps.num / (1'000'000.0 * fps.den)) <= 1.0);
            QVERIFY(clips[0].duration >= 1);
            QCOMPARE(subtitles::captionText(clips[0]), QStringLiteral("Hello world"));
        }
    }

    void placingStartsAtTheRangeStart()
    {
        // A range that starts at frame 100: the speech time 0 is frame 100 of the timeline.
        const QVector<Cue> cues = segmentTranscript(speech({"Hello", "world"}, 0), {});
        const QVector<ClipData> clips = placeCaptions(cues, Rational {25, 1}, 100, 0);
        QCOMPARE(clips.size(), 1);
        QCOMPARE(clips[0].start, int64_t(100));
        const QVector<ClipData> later = placeCaptions(
            segmentTranscript(speech({"Hello", "world"}, 1'000'000), {}), Rational {25, 1}, 100, 0);
        QCOMPARE(later[0].start, int64_t(125));
    }

    void gapBetweenSubtitlesIsKept()
    {
        QStringList words;
        for (int i = 0; i < 30; ++i)
            words << QStringLiteral("speech%1").arg(i);
        LayoutOptions o;
        o.maxCharsPerLine = 12;
        o.maxLines = 1;
        const QVector<Cue> cues = segmentTranscript(speech(words), o);
        QVERIFY(cues.size() > 2);
        for (const int gap : {0, 2, 5}) {
            const QVector<ClipData> clips = placeCaptions(cues, Rational {25, 1}, 0, gap);
            QCOMPARE(clips.size(), cues.size());
            for (int i = 1; i < clips.size(); ++i) {
                const int64_t between = clips[i].start - (clips[i - 1].start + clips[i - 1].duration);
                QVERIFY2(between >= gap, qPrintable(QStringLiteral("gap %1 got %2").arg(gap).arg(between)));
                QVERIFY(clips[i - 1].duration >= 1);
            }
        }
    }

    void wordTimesAreStoredOnTheCaption()
    {
        const QVector<Cue> cues = segmentTranscript(speech({"Hello", "big", "world"}), {});
        const QVector<ClipData> clips = placeCaptions(cues, Rational {25, 1}, 0, 0);
        QCOMPARE(clips.size(), 1);
        const QString spec = clips[0].title.staticValue(subtitles::WordTimes).toString();
        const auto pairs = subtitles::parseWordTimes(spec);
        QCOMPARE(pairs.size(), 3);
        QCOMPARE(pairs[0].first, int64_t(0));
        QVERIFY(pairs[2].second > pairs[1].second);
    }

    void chineseTextHasNoSpacesAndHalfTheCharacters()
    {
        // One long "word" like the engine gives for Chinese: 30 characters, 60 columns.
        QString text;
        for (int i = 0; i < 30; ++i)
            text += QChar(0x4e00 + i);
        LayoutOptions opt;
        opt.maxLines = 2;
        const QVector<Cue> cues = segmentTranscript(speech({text}), opt);
        QVERIFY(!cues.isEmpty());
        QString all;
        for (const Cue& c : cues) {
            QVERIFY2(!c.text.contains(QLatin1Char(' ')), qPrintable(c.text));
            for (const QString& line : c.text.split(QLatin1Char('\n')))
                QVERIFY2(line.size() * 2 <= opt.maxCharsPerLine, qPrintable(line));
            all += c.text;
        }
        QCOMPARE(all.remove(QLatin1Char('\n')), text);
    }

    void longWordIsNeverCutInsideASurrogatePair()
    {
        QString text;
        for (int i = 0; i < 20; ++i)
            text += QStringLiteral("\U0001F600"); // 2 UTF-16 units each
        LayoutOptions opt;
        opt.maxCharsPerLine = 5; // odd: a cut by UTF-16 units would fall inside a pair
        opt.maxLines = 1;
        const QVector<Cue> cues = segmentTranscript(speech({text}), opt);
        QString all;
        for (const Cue& c : cues) {
            for (int i = 0; i < c.text.size(); ++i) {
                if (c.text[i].isHighSurrogate())
                    QVERIFY(i + 1 < c.text.size() && c.text[i + 1].isLowSurrogate());
                if (c.text[i].isLowSurrogate())
                    QVERIFY(i > 0 && c.text[i - 1].isHighSurrogate());
            }
            all += c.text;
        }
        QCOMPARE(all.remove(QLatin1Char('\n')), text);
    }

    void subtitleCuesMatchTheCues()
    {
        const QVector<Cue> cues = segmentTranscript(speech({"Hello", "world"}), {});
        const QVector<SubtitleCue> out = toSubtitleCues(cues);
        QCOMPARE(out.size(), cues.size());
        QCOMPARE(out[0].text, cues[0].text);
        QCOMPARE(out[0].startUs, cues[0].startUs);
    }
};

QTEST_APPLESS_MAIN(TestTranscribeSegmenter)
#include "test_transcribesegmenter.moc"
