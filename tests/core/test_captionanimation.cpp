// SPDX-License-Identifier: GPL-3.0-or-later
// Animated caption styles, the data side (spec section 258): word times from a transcription or
// spread by word length, re-chunking by words per line, the style choice with old projects
// loading as None, and the ASS karaoke text.
#include "CoreTestUtils.h"
#include "core/CaptionAnimation.h"
#include "core/Serialization.h"
#include "core/Subtitles.h"

using namespace kk;
using namespace kk::test;
namespace sub = kk::subtitles;

class TestCaptionAnimation : public QObject
{
    Q_OBJECT

private slots:
    void wordTimesFromTranscription()
    {
        const auto words
            = sub::wordTimings(QStringLiteral("hello big world"), QStringLiteral("0-300 300-450 600-1000"), 1'200'000);
        QCOMPARE(words.size(), 3);
        QCOMPARE(words[0].text, QStringLiteral("hello"));
        QCOMPARE(words[0].endUs, int64_t(300'000));
        QCOMPARE(words[2].startUs, int64_t(600'000)); // the gap before the last word is kept
        QCOMPARE(words[2].endUs, int64_t(1'000'000));
        // What is stored reads back the same.
        QCOMPARE(sub::formatWordTimes(words), QStringLiteral("0-300 300-450 600-1000"));
    }

    void unusableTimesFallBackToTheSpread()
    {
        // Wrong count and going backwards are both ignored.
        for (const QString& bad : {QStringLiteral("0-100 100-200"), QStringLiteral("0-100 150-200 100-300")}) {
            const auto words = sub::wordTimings(QStringLiteral("a bb ccc"), bad, 600'000);
            QCOMPARE(words.size(), 3);
            QCOMPARE(words[0].startUs, int64_t(0));
            QCOMPARE(words.last().endUs, int64_t(600'000));
        }
    }

    void evenSpreadIsWeightedByLength()
    {
        const auto words = sub::wordTimings(QStringLiteral("a ccccccc a"), {}, 1'100'000);
        QCOMPARE(words.size(), 3);
        // Weights 2, 8, 2 of 12.
        QVERIFY(words[1].endUs - words[1].startUs > 3 * (words[0].endUs - words[0].startUs));
        QCOMPARE(words[0].endUs, words[1].startUs);
        QCOMPARE(words[1].endUs, words[2].startUs);
        QCOMPARE(words[0].startUs, int64_t(0));
        QCOMPARE(words[2].endUs, int64_t(1'100'000));
    }

    void rechunkByWordsPerLine()
    {
        const QString text = QStringLiteral("one two three four five six seven\nand eight nine");
        const auto words = sub::wordTimings(text, {}, 9'000'000);
        QCOMPARE(words.size(), 10);
        // 3 words per line, 2 lines: chunks of 6 words.
        const auto chunks = sub::chunkCaption(text, words, 3, 2, 9'000'000);
        QCOMPARE(chunks.size(), 2);
        QCOMPARE(chunks[0].text, QStringLiteral("one two three\nfour five six"));
        QCOMPARE(chunks[1].text, QStringLiteral("seven and eight\nnine"));
        QCOMPARE(chunks[0].startUs, int64_t(0));
        QCOMPARE(chunks[0].endUs, chunks[1].startUs);
        QCOMPARE(chunks[1].startUs, words[6].startUs);
        QCOMPARE(chunks[1].endUs, int64_t(9'000'000));
        // Offsets and lines point at the words.
        for (const auto& c : chunks)
            for (int i = 0; i < c.words.size(); ++i)
                QCOMPARE(c.text.mid(c.begin[i], int(c.words[i].text.size())), c.words[i].text);
        QCOMPARE(chunks[0].line, (QVector<int> {0, 0, 0, 1, 1, 1}));
        // The chunk shown is the last one that has started.
        QCOMPARE(&sub::chunkAt(chunks, 0), &chunks[0]);
        QCOMPARE(&sub::chunkAt(chunks, 8'999'999), &chunks[1]);
        // One word per line, one line: every word its own chunk.
        QCOMPARE(sub::chunkCaption(text, words, 1, 1, 9'000'000).size(), 10);
    }

    void zeroWordsPerLineKeepsTheText()
    {
        const QString text = QStringLiteral("first line\nsecond line");
        const auto words = sub::wordTimings(text, {}, 2'000'000);
        const auto chunks = sub::chunkCaption(text, words, 0, 2, 2'000'000);
        QCOMPARE(chunks.size(), 1);
        QCOMPARE(chunks[0].text, text);
        QCOMPARE(chunks[0].line, (QVector<int> {0, 0, 1, 1}));
    }

    void currentWordFollowsTime()
    {
        const auto words = sub::wordTimings(QStringLiteral("a b c"), QStringLiteral("100-200 300-400 500-600"), 1'000'000);
        const auto chunk = sub::chunkCaption(QStringLiteral("a b c"), words, 0, 1, 1'000'000).first();
        QCOMPARE(sub::currentWord(chunk, 50'000), -1);
        QCOMPARE(sub::currentWord(chunk, 100'000), 0);
        QCOMPARE(sub::currentWord(chunk, 250'000), 0); // between words: the one just said
        QCOMPARE(sub::currentWord(chunk, 550'000), 2);
    }

    void oldProjectsAreStyleNone()
    {
        // A track as saved before the animation keys existed: only the plain style.
        TrackData track = sub::makeSubtitleTrack();
        QVERIFY(!track.subtitleStyle.statics.contains(sub::AnimStyle));
        ClipData caption = sub::makeCaption(QStringLiteral("Hello"), 0, 10);
        const sub::AnimParams plain = sub::animParams(caption, &track);
        QCOMPARE(plain.anim, sub::CaptionAnim::None);
        QCOMPARE(plain.wordsPerLine, 0);
        QVERIFY(sub::assKaraokeText(caption, &track, QStringLiteral("Hello"), 400'000, Qt::white).isEmpty());

        // The same through a saved timeline.
        TimelineData tl = timeline();
        tl.subtitleTracks.push_back(track);
        tl.subtitleTracks[0].id = tl.allocateId();
        QJsonObject json = serialization::timelineToJson(tl);
        TimelineData back;
        QString error;
        QVERIFY2(serialization::timelineFromJson(json, back, &error), qPrintable(error));
        QCOMPARE(sub::animParams(caption, &back.subtitleTracks[0]).anim, sub::CaptionAnim::None);

        // A chosen style survives saving and loading, on the track and on a caption's own style.
        tl.subtitleTracks[0].subtitleStyle.setStatic(sub::AnimStyle, QStringLiteral("popIn"));
        tl.subtitleTracks[0].subtitleStyle.setStatic(sub::AnimColor, QColor(Qt::red));
        json = serialization::timelineToJson(tl);
        TimelineData again;
        QVERIFY2(serialization::timelineFromJson(json, again, &error), qPrintable(error));
        const sub::AnimParams loaded = sub::animParams(caption, &again.subtitleTracks[0]);
        QCOMPARE(loaded.anim, sub::CaptionAnim::PopIn);
        QCOMPARE(loaded.highlight, QColor(Qt::red));
        // A caption's own style overrides the track's only with Custom Style on.
        caption.title.setStatic(sub::AnimStyle, QStringLiteral("typewriter"));
        QCOMPARE(sub::animParams(caption, &again.subtitleTracks[0]).anim, sub::CaptionAnim::PopIn);
        caption.title.setStatic(sub::OwnStyle, true);
        QCOMPARE(sub::animParams(caption, &again.subtitleTracks[0]).anim, sub::CaptionAnim::Typewriter);
    }

    void everyStyleHasAStableId()
    {
        for (const QString& id : sub::captionAnimIds())
            QCOMPARE(sub::captionAnimId(sub::captionAnimFromId(id)), id);
        QCOMPARE(sub::captionAnimFromId(QStringLiteral("nonsense")), sub::CaptionAnim::None);
        QCOMPARE(sub::captionAnimIds().size(), 8);
    }

    void assKaraokeTags()
    {
        TrackData track = sub::makeSubtitleTrack();
        track.subtitleStyle.setStatic(sub::AnimStyle, QStringLiteral("karaokeFill"));
        track.subtitleStyle.setStatic(sub::AnimColor, QColor(0xFF, 0x00, 0x00));
        ClipData caption = sub::makeCaption(QStringLiteral("hi there"), 0, 25);
        caption.title.setStatic(sub::WordTimes, QStringLiteral("0-400 600-1000"));
        const QString ass = sub::assKaraokeText(caption, &track, QStringLiteral("hi there"), 1'000'000, Qt::white);
        // Highlight colour is the primary (sung) colour, the text colour the secondary.
        QVERIFY2(ass.startsWith(QStringLiteral("{\\1c&H0000FF&\\2c&HFFFFFF&}")), qPrintable(ass));
        QVERIFY2(ass.contains(QStringLiteral("{\\kf40}hi")), qPrintable(ass));
        QVERIFY2(ass.contains(QStringLiteral("{\\k20}")), qPrintable(ass)); // the gap
        QVERIFY2(ass.contains(QStringLiteral("{\\kf40}there")), qPrintable(ass));
        // Word Highlight jumps from word to word: \k, not \kf.
        track.subtitleStyle.setStatic(sub::AnimStyle, QStringLiteral("wordHighlight"));
        const QString jump = sub::assKaraokeText(caption, &track, QStringLiteral("hi there"), 1'000'000, Qt::white);
        QVERIFY2(jump.contains(QStringLiteral("{\\k40}hi")) && !jump.contains(QStringLiteral("\\kf")), qPrintable(jump));
        // The cue made for export carries it, plain text stays plain.
        TimelineData tl = timeline();
        tl.subtitleTracks.push_back(track);
        caption.id = 1;
        tl.subtitleTracks[0].clips.push_back(caption);
        const auto cues = sub::cuesFromTrack(tl.subtitleTracks[0], tl.fps, 0, 100);
        QCOMPARE(cues.size(), 1);
        QCOMPARE(cues[0].text, QStringLiteral("hi there"));
        QVERIFY(cues[0].assText.contains(QStringLiteral("\\k")));
        QVERIFY(!QString::fromUtf8(sub::write(cues, SubtitleFormat::Srt)).contains(QLatin1Char('\\')));
    }
};

QTEST_GUILESS_MAIN(TestCaptionAnimation)
#include "test_captionanimation.moc"
