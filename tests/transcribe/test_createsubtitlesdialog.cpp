// SPDX-License-Identifier: GPL-3.0-or-later
// Create Subtitles from Audio dialog (spec 290) with a fake speech engine: no model, no download.
#include "core/EditOps.h"
#include "core/MediaPool.h"
#include "core/Project.h"
#include "core/Timeline.h"
#include "media/WavWriter.h"
#include "transcribe/WhisperModels.h"
#include "ui/dialogs/CreateSubtitlesDialog.h"

#include <QPushButton>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>
#include <QUndoStack>

#include <atomic>
#include <cmath>

using namespace kk;
using namespace kk::transcribe;

namespace {

struct Shared
{
    std::atomic<bool> block {false};
    std::atomic<int> calls {0};
};

class FakeBackend : public Backend
{
public:
    explicit FakeBackend(Shared* s)
        : m_s(s)
    {
    }
    bool transcribe(const std::vector<float>&, const BackendOptions&, const std::atomic<bool>* cancel,
        const std::function<void(double)>&, Transcript* out, QString*) override
    {
        ++m_s->calls;
        while (m_s->block && !(cancel && cancel->load()))
            QThread::msleep(5);
        if (cancel && cancel->load())
            return false;
        Segment a;
        a.startUs = 200'000;
        a.endUs = 1'200'000;
        a.text = QStringLiteral("Good morning everyone");
        out->language = QStringLiteral("en");
        out->segments = {a};
        return true;
    }

private:
    Shared* m_s;
};

bool addTone(Project& project, const QString& path, double seconds)
{
    media::WavWriter w;
    if (!w.open(path, 48000, 1, 16))
        return false;
    std::vector<float> block(48000);
    for (int i = 0; i < 48000; ++i)
        block[size_t(i)] = float(0.4 * std::sin(2.0 * M_PI * 440.0 * i / 48000.0));
    for (int s = 0; s < int(std::ceil(seconds)); ++s)
        w.write(block.data(), 48000);
    w.close();
    const ImportResult r = project.importMedia({path});
    if (r.importedIds.isEmpty())
        return false;
    const MediaItem* item = project.mediaPool()->item(r.importedIds.first());
    const Rational fps = project.timeline()->data().fps;
    ClipData clip;
    clip.kind = ClipKind::Media;
    clip.mediaId = item->id;
    clip.name = item->name;
    clip.start = 0;
    clip.duration = usToFrames(int64_t(seconds * 1e6), fps);
    clip.sourceDurationUs = item->info.durationUs;
    project.beginEdit(QStringLiteral("Audio"));
    editops::overwriteClip(project.timeline()->mutableData(), TrackRef {TrackType::Audio, 0}, clip);
    project.endEdit();
    return true;
}

} // namespace

class TestCreateSubtitlesDialog : public QObject
{
    Q_OBJECT
private slots:
    void initTestCase() { QStandardPaths::setTestModeEnabled(true); }

    void optionsRoundTrip()
    {
        Project project;
        Shared shared;
        CreateSubtitlesDialog d(&project, nullptr, [&] { return std::unique_ptr<Backend>(new FakeBackend(&shared)); });
        d.setLanguage(QStringLiteral("de"));
        QCOMPARE(d.language(), QStringLiteral("de"));
        d.setLanguage(QString());
        QCOMPARE(d.language(), QString());
        d.setMaxChars(30);
        QCOMPARE(d.maxChars(), 30);
        d.setLines(2);
        QCOMPARE(d.lines(), 2);
        d.setLines(1);
        QCOMPARE(d.lines(), 1);
        d.setGapFrames(3);
        QCOMPARE(d.gapFrames(), 3);
        d.setUseInOut(true);
        QVERIFY(d.useInOut());
        d.setUseInOut(false);
        QVERIFY(!d.useInOut());
        QVERIFY(!d.modelText().isEmpty());
    }

    void createsOneTrackInOneUndoStep()
    {
        Project project;
        QTemporaryDir dir;
        QVERIFY(addTone(project, dir.filePath(QStringLiteral("a.wav")), 3.0));
        Shared shared;
        CreateSubtitlesDialog d(&project, nullptr, [&] { return std::unique_ptr<Backend>(new FakeBackend(&shared)); });
        const int undoBefore = project.undoStack()->count();
        const size_t tracksBefore = project.timeline()->data().subtitleTracks.size();
        d.setLanguage(QStringLiteral("en"));
        d.start();
        QVERIFY(d.isRunning());
        QTRY_VERIFY_WITH_TIMEOUT(d.firstCaptionId() != 0, 20000);
        QCOMPARE(shared.calls.load(), 1);
        QCOMPARE(project.undoStack()->count(), undoBefore + 1);
        QCOMPARE(project.timeline()->data().subtitleTracks.size(), tracksBefore + 1);
        project.undoStack()->undo();
        QCOMPARE(project.timeline()->data().subtitleTracks.size(), tracksBefore);
    }

    void emptyTimelineSaysSo()
    {
        Project project;
        Shared shared;
        CreateSubtitlesDialog d(&project, nullptr, [&] { return std::unique_ptr<Backend>(new FakeBackend(&shared)); });
        d.start();
        QVERIFY(!d.isRunning());
        QVERIFY(!d.statusText().isEmpty());
        QCOMPARE(shared.calls.load(), 0);
        QCOMPARE(d.firstCaptionId(), quint64(0));
    }

    void cancelLeavesTheProjectUntouched()
    {
        Project project;
        QTemporaryDir dir;
        QVERIFY(addTone(project, dir.filePath(QStringLiteral("a.wav")), 3.0));
        Shared shared;
        shared.block = true;
        CreateSubtitlesDialog d(&project, nullptr, [&] { return std::unique_ptr<Backend>(new FakeBackend(&shared)); });
        const int undoBefore = project.undoStack()->count();
        d.start();
        QTRY_COMPARE_WITH_TIMEOUT(shared.calls.load(), 1, 20000);
        d.reject(); // Cancel while running
        QTRY_VERIFY_WITH_TIMEOUT(!d.isRunning(), 20000);
        QCOMPARE(d.firstCaptionId(), quint64(0));
        QCOMPARE(project.undoStack()->count(), undoBefore);
        QVERIFY(project.timeline()->data().subtitleTracks.empty());
    }

    void withoutAnEngineCreateIsDisabledAndExplains()
    {
        if (whisperAvailable())
            QSKIP("This build has the speech engine.");
        Project project;
        CreateSubtitlesDialog d(&project);
        auto* create = d.findChild<QPushButton*>(QStringLiteral("SubtitleCreate"));
        QVERIFY(create);
        QVERIFY(!create->isEnabled());
        QVERIFY(!d.statusText().isEmpty());
    }
};

QTEST_MAIN(TestCreateSubtitlesDialog)
#include "test_createsubtitlesdialog.moc"
