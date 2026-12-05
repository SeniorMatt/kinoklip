// SPDX-License-Identifier: GPL-3.0-or-later
// Create Subtitles from Audio dialog (spec 227) with a stand-in recogniser: the controls and their
// request, the missing-model state, the run with progress, the captions on the subtitle track as
// one undo step, Cancel, and a clean answer when there is no audio.
#include "../render/RenderTestUtil.h"
#include "core/EditOps.h"
#include "core/MediaPool.h"
#include "core/Project.h"
#include "core/Timeline.h"
#include "transcribe/SpeechModels.h"
#include "ui/dialogs/CreateSubtitlesDialog.h"

#include <QComboBox>
#include <QProgressBar>
#include <QPushButton>
#include <QSpinBox>
#include <QTest>
#include <QThread>
#include <QUndoStack>

using namespace kk;
using namespace kk::test;
using namespace kk::transcribe;

namespace {

class Fake final : public SpeechRecognizer
{
public:
    bool recognize(const std::vector<float>&, const RecognizeOptions&,
        const std::function<void(int)>& progress, const std::atomic<bool>* cancel,
        RecognizeResult* result, QString*) override
    {
        if (progress)
            progress(40);
        for (int i = 0; i < 100 && wait && !(cancel && cancel->load()); ++i)
            QThread::msleep(20);
        if (progress)
            progress(100);
        result->segments = {{100'000, 1'500'000, QStringLiteral("First caption.")},
            {1'600'000, 3'000'000, QStringLiteral("Second caption.")}};
        return true;
    }
    bool wait = false;
};

} // namespace

class TestCreateSubtitles : public QObject
{
    Q_OBJECT
    QString m_skip;

    void withAudio(Project& project)
    {
        const ImportResult imported = project.importMedia({fixture("mono_ramp_48k.wav")});
        QVERIFY(imported.importedIds.size() == 1);
        project.beginEdit(QStringLiteral("fill"));
        TimelineData& tl = project.timeline()->mutableData();
        ClipData a = mediaClip(tl, imported.importedIds.first(), 0, 50, 0, 5'000'000);
        QVERIFY(editops::overwriteClip(tl, TrackRef {TrackType::Audio, 0}, a));
        project.endEdit();
    }

private slots:
    void initTestCase()
    {
        if (!ensureFixtures(&m_skip))
            qWarning("%s", qPrintable(m_skip));
    }

    void controlsAndRequest()
    {
        Project project;
        CreateSubtitlesDialog d(&project);
        QCOMPARE(d.languageBox()->currentData().toString(), QStringLiteral("auto"));
        QCOMPARE(d.modelBox()->count(), 3);
        QCOMPARE(d.modelBox()->currentData().toString(), defaultSpeechModelId());
        d.setLanguage(QStringLiteral("ru"));
        d.setCharsPerLine(30);
        d.setLines(1);
        d.durationBox()->setValue(4);
        d.gapBox()->setValue(2);
        const SubtitleRequest r = d.request();
        QCOMPARE(r.recognize.language, QStringLiteral("ru"));
        QCOMPARE(r.split.charsPerLine, 30);
        QCOMPARE(r.split.lines, 1);
        QCOMPARE(r.split.maxDurationUs, int64_t(4'000'000));
        QVERIFY(r.split.gapUs > 0);
        // No subtitle track yet: the track box offers a new one.
        QCOMPARE(d.trackBox()->count(), 1);
        QCOMPARE(d.trackBox()->currentText(), QStringLiteral("New subtitle track"));
    }

    void withoutTheModelNothingStarts()
    {
        if (!m_skip.isEmpty())
            QSKIP(qPrintable(m_skip));
        Project project;
        withAudio(project);
        CreateSubtitlesDialog d(&project);
        if (matting::isInstalled(speechModel(defaultSpeechModelId())))
            QSKIP("the default model is installed on this machine");
        QVERIFY(!d.createButton()->isEnabled());
        QVERIFY(!d.start());
        QVERIFY(!d.status().isEmpty());
        if (runtimeCompiledIn())
            QVERIFY(d.downloadButton()->isVisibleTo(&d));
    }

    void createsCaptionsAsOneUndoStep()
    {
        if (!m_skip.isEmpty())
            QSKIP(qPrintable(m_skip));
        Project project;
        withAudio(project);
        CreateSubtitlesDialog d(&project);
        d.setRecognizerFactory([](QString*) { return std::make_unique<Fake>(); });
        QVERIFY(d.createButton()->isEnabled());
        const int steps = project.undoStack()->count();
        QVERIFY(d.start());
        QVERIFY(d.isRunning());
        QVERIFY(!d.createButton()->isEnabled());
        QTRY_VERIFY_WITH_TIMEOUT(!d.isRunning(), 20000);
        QCOMPARE(d.captionsAdded(), 2);
        QCOMPARE(project.undoStack()->count(), steps + 1);
        const TimelineData& t = project.timeline()->data();
        QCOMPARE(int(t.subtitleTracks.size()), 1);
        QCOMPARE(int(t.subtitleTracks[0].clips.size()), 2);
        QCOMPARE(d.result(), int(QDialog::Accepted));
        project.undoStack()->undo();
        QVERIFY(project.timeline()->data().subtitleTracks.empty()
            || project.timeline()->data().subtitleTracks[0].clips.empty());
    }

    void cancelStopsTheRun()
    {
        if (!m_skip.isEmpty())
            QSKIP(qPrintable(m_skip));
        Project project;
        withAudio(project);
        CreateSubtitlesDialog d(&project);
        d.setRecognizerFactory([](QString*) {
            auto f = std::make_unique<Fake>();
            f->wait = true;
            return f;
        });
        QVERIFY(d.start());
        QTest::qWait(200);
        d.reject(); // Cancel while running: stops, the dialog stays until the worker reports
        QTRY_VERIFY_WITH_TIMEOUT(!d.isRunning(), 20000);
    }

    void noAudioSaysSo()
    {
        Project project; // an empty timeline
        CreateSubtitlesDialog d(&project);
        d.setRecognizerFactory([](QString*) { return std::make_unique<Fake>(); });
        QVERIFY(!d.createButton()->isEnabled());
    }
};

QTEST_MAIN(TestCreateSubtitles)
#include "test_createsubtitles.moc"
