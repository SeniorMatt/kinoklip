// SPDX-License-Identifier: GPL-3.0-or-later
// Tests of Create Subtitles from Audio without a model (spec 227): wrapping and splitting the
// recognised speech into captions, the downmix to 16 kHz, the model catalogue and the download
// rules, a missing model file, and the whole job with a stand-in recogniser (mix, recognise,
// split, place on subtitle tracks, undo).
#include "../render/RenderTestUtil.h"
#include "core/EditOps.h"
#include "core/MediaPool.h"
#include "core/Project.h"
#include "core/Timeline.h"
#include "transcribe/SpeechModels.h"
#include "transcribe/SubtitleSplit.h"
#include "transcribe/TimelineSpeech.h"

#include <QTest>
#include <QUndoStack>

#include <cmath>

using namespace kk;
using namespace kk::test;
using namespace kk::transcribe;

namespace {

/// Answers fixed segments; counts the samples it was given.
class FakeRecognizer final : public SpeechRecognizer
{
public:
    bool recognize(const std::vector<float>& pcm, const RecognizeOptions& options,
        const std::function<void(int)>& progress, const std::atomic<bool>*, RecognizeResult* result,
        QString*) override
    {
        samples = pcm.size();
        language = options.language;
        if (progress) {
            progress(50);
            progress(100);
        }
        result->segments = segments;
        result->detectedLanguage = QStringLiteral("en");
        return true;
    }
    QVector<Segment> segments;
    size_t samples = 0;
    QString language;
};

} // namespace

class TestTranscribe : public QObject
{
    Q_OBJECT
    QString m_skip;

private slots:
    void initTestCase()
    {
        if (!ensureFixtures(&m_skip))
            qWarning("%s", qPrintable(m_skip));
    }

    void wrapsAtWordBoundaries()
    {
        const QStringList lines = wrapLines(QStringLiteral("one two three four five six"), 12);
        QCOMPARE(lines,
            (QStringList {QStringLiteral("one two"), QStringLiteral("three four"),
                QStringLiteral("five six")}));
        // A word longer than a line stays whole; newlines and runs of spaces are joined.
        const QStringList longWord
            = wrapLines(QStringLiteral("a\nsupercalifragilisticexpialidocious   b"), 10);
        QCOMPARE(longWord.size(), 3);
        QCOMPARE(longWord[1], QStringLiteral("supercalifragilisticexpialidocious"));
        QVERIFY(wrapLines(QString(), 20).isEmpty());
    }

    void shortSegmentStaysOneCaption()
    {
        QVector<Segment> s {{1'000'000, 3'000'000, QStringLiteral("Hello there.")}};
        const auto cues = splitIntoCues(s, SplitOptions {});
        QCOMPARE(cues.size(), 1);
        QCOMPARE(cues[0].text, QStringLiteral("Hello there."));
        QCOMPARE(cues[0].startUs, int64_t(1'000'000));
        QVERIFY(cues[0].endUs <= 3'000'000 && cues[0].endUs > 2'000'000);
    }

    void longSegmentIsSplitByCharactersAndTime()
    {
        const QString text = QStringLiteral(
            "This is the first sentence of a long stretch of speech. Here comes the second one, "
            "which is a little longer than the first. And the third closes it.");
        QVector<Segment> s {{0, 12'000'000, text}};
        SplitOptions o;
        o.charsPerLine = 30;
        o.lines = 2;
        o.maxDurationUs = 5'000'000;
        const auto cues = splitIntoCues(s, o);
        QVERIFY(cues.size() >= 3);
        QString joined;
        for (int i = 0; i < cues.size(); ++i) {
            const SubtitleCue& c = cues[i];
            const QStringList lines = c.text.split(QLatin1Char('\n'));
            QVERIFY2(lines.size() <= 2, qPrintable(c.text));
            for (const QString& l : lines)
                QVERIFY2(l.size() <= 30, qPrintable(l));
            QVERIFY(c.endUs > c.startUs);
            QVERIFY2(c.endUs - c.startUs <= 6'000'000, "about the longest caption");
            if (i > 0)
                QVERIFY2(c.startUs >= cues[i - 1].endUs, "no overlaps");
            joined += (i ? QStringLiteral(" ") : QString()) + c.text.simplified();
        }
        QCOMPARE(joined, text); // every word is kept, in order
        QCOMPARE(cues.first().startUs, int64_t(0));
        QVERIFY(cues.last().endUs <= 12'000'000);
    }

    void singleLineOptionNeverMakesTwoLines()
    {
        QVector<Segment> s {{0, 8'000'000,
            QStringLiteral("alpha beta gamma delta epsilon zeta eta theta iota kappa lambda mu")}};
        SplitOptions o;
        o.charsPerLine = 20;
        o.lines = 1;
        for (const auto& c : splitIntoCues(s, o))
            QVERIFY2(!c.text.contains(QLatin1Char('\n')), qPrintable(c.text));
    }

    void overlapsAreRemovedAndAGapIsKept()
    {
        QVector<Segment> s {{0, 2'000'000, QStringLiteral("First.")},
            {1'500'000, 3'000'000, QStringLiteral("Second.")},
            {3'000'000, 3'200'000, QStringLiteral("Third.")}};
        SplitOptions o;
        o.gapUs = 40'000;
        const auto cues = splitIntoCues(s, o);
        QCOMPARE(cues.size(), 3);
        QVERIFY(cues[0].endUs <= cues[1].startUs - 40'000);
        QVERIFY(cues[1].endUs <= cues[2].startUs - 40'000);
        QVERIFY(cues[2].endUs > cues[2].startUs);
        QVERIFY(splitIntoCues({{0, 1'000'000, QStringLiteral("   ")}}, o).isEmpty());
    }

    void languagesStartWithAuto()
    {
        const auto l = languages();
        QCOMPARE(l.first().code, QStringLiteral("auto"));
        bool en = false, ru = false;
        for (const Language& x : l) {
            en |= x.code == QLatin1String("en");
            ru |= x.code == QLatin1String("ru");
        }
        QVERIFY(en && ru);
    }

    void downmixKeepsASpeechTone()
    {
        // 1 kHz stereo sine at 48 kHz: after the downmix a 1 kHz sine at 16 kHz, near full level.
        const int frames = 48000;
        std::vector<float> st(size_t(frames) * 2);
        for (int i = 0; i < frames; ++i)
            st[size_t(2 * i)] = st[size_t(2 * i + 1)]
                = 0.8f * std::sin(2.0 * M_PI * 1000.0 * i / 48000.0);
        const auto mono = downmixTo16kMono(st.data(), frames);
        QVERIFY(std::abs(int(mono.size()) - 16000) <= 1);
        float peak = 0;
        for (size_t i = 100; i < mono.size() - 100; ++i)
            peak = std::max(peak, std::abs(mono[i]));
        QVERIFY2(peak > 0.7f && peak <= 0.81f, qPrintable(QString::number(peak)));
    }

    void modelCatalogue()
    {
        QCOMPARE(speechModels().size(), 3);
        for (const auto* m : speechModels()) {
            QVERIFY(matting::isAllowedDownloadUrl(m->url));
            QCOMPARE(m->sha256.size(), 64);
            QVERIFY(m->sizeBytes > 10'000'000);
            QVERIFY(m->licence.contains(QLatin1String("MIT")));
            QVERIFY(m->fileName.endsWith(QLatin1String(".bin")));
        }
        QCOMPARE(
            speechModel(QStringLiteral("whisper-small")).name, QStringLiteral("Whisper Small"));
        QCOMPARE(speechModel(QStringLiteral("nonsense")).id, defaultSpeechModelId());
    }

    void aMissingModelFailsCleanly()
    {
        QString why;
        QVERIFY(!createWhisperRecognizer(QStringLiteral("/nonexistent/ggml.bin"), &why));
        QVERIFY(!why.isEmpty());
    }

    void wholeJobWithAStandIn()
    {
        if (!m_skip.isEmpty())
            QSKIP(qPrintable(m_skip));
        Project project;
        const ImportResult imported = project.importMedia({fixture("mono_ramp_48k.wav")});
        QVERIFY(imported.importedIds.size() == 1);
        project.beginEdit(QStringLiteral("fill"));
        TimelineData& tl = project.timeline()->mutableData();
        ClipData a = mediaClip(tl, imported.importedIds.first(), 0, 50, 0, 5'000'000);
        QVERIFY(editops::overwriteClip(tl, TrackRef {TrackType::Audio, 0}, a));
        project.endEdit();

        FakeRecognizer rec;
        rec.segments = {{200'000, 1'800'000, QStringLiteral("Hello and welcome.")},
            {2'000'000, 4'000'000, QStringLiteral("This is the second caption.")}};
        SubtitleRequest request;
        request.recognize.language = QStringLiteral("auto");
        std::vector<int> progress;
        const SubtitleOutcome outcome
            = makeCues(project, rec, request, nullptr, [&](int p) { progress.push_back(p); });
        QVERIFY2(outcome.ok, qPrintable(outcome.error));
        QVERIFY(!outcome.noSpeech);
        QCOMPARE(outcome.cues.size(), 2);
        QCOMPARE(outcome.language, QStringLiteral("en"));
        QCOMPARE(rec.language, QStringLiteral("auto"));
        // The 50 frames of audio reach the recogniser as 16 kHz samples.
        const double seconds = double(framesToUs(50, project.timeline()->data().fps)) / 1e6;
        QVERIFY(std::abs(double(rec.samples) - seconds * 16000.0) < 800.0);
        QVERIFY(!progress.empty() && progress.front() <= 30 && progress.back() == 100);

        const int steps = project.undoStack()->count();
        QVERIFY(project.timeline()->data().subtitleTracks.empty());
        QCOMPARE(placeCaptions(project, outcome, request), 2);
        QCOMPARE(project.undoStack()->count(), steps + 1); // one undo step
        const TimelineData& d = project.timeline()->data();
        QCOMPARE(int(d.subtitleTracks.size()), 1);
        QCOMPARE(int(d.subtitleTracks[0].clips.size()), 2);
        QCOMPARE(subtitles::captionText(d.subtitleTracks[0].clips[0]),
            QStringLiteral("Hello and welcome."));
        project.undoStack()->undo();
        QVERIFY(project.timeline()->data().subtitleTracks.empty()
            || project.timeline()->data().subtitleTracks[0].clips.empty());
    }

    void silenceIsNotRecognised()
    {
        if (!m_skip.isEmpty())
            QSKIP(qPrintable(m_skip));
        Project project;
        project.beginEdit(QStringLiteral("fill"));
        TimelineData& tl = project.timeline()->mutableData();
        // A solid colour clip only: no sound anywhere.
        ClipData c;
        c.kind = ClipKind::Solid;
        c.solidColor = Qt::red;
        c.start = 0;
        c.duration = 50;
        editops::overwriteClip(tl, TrackRef {TrackType::Video, 0}, c);
        project.endEdit();
        FakeRecognizer rec;
        rec.segments = {{0, 1'000'000, QStringLiteral("hallucinated words")}};
        const SubtitleOutcome outcome = makeCues(project, rec, SubtitleRequest {}, nullptr, {});
        QVERIFY(outcome.ok || !outcome.error.isEmpty());
        if (outcome.ok) {
            QVERIFY(outcome.noSpeech);
            QVERIFY(outcome.cues.isEmpty());
            QCOMPARE(rec.samples, size_t(0)); // never asked
        }
    }
};

QTEST_MAIN(TestTranscribe)
#include "test_transcribe.moc"
