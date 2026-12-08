// SPDX-License-Identifier: GPL-3.0-or-later
// Render Queue speed: the same project rendered (a) the way the CLI does it (ExportJob on the
// calling thread) and (b) through the Deliver page's RenderQueue (worker thread, progress hand
// over to the event loop). Prints both frame rates; asserts that both succeed and that the queue
// is not much slower than the direct render (a loose bound: speed depends on the machine).
#include "../panels/PanelTestUtils.h"
#include "ExportTestUtil.h"
#include "app/MainWindow.h"
#include "ui/common/StandardActions.h"
#include "ui/common/ActionRegistry.h"
#include "core/SelectionModel.h"
#include "ui/common/AppContext.h"
#include "ui/deliver/DeliverPage.h"
#include "ui/deliver/RenderSettingsPanel.h"
#include "ui/common/Resources.h"
#include "export/ExportJob.h"
#include "export/RenderQueue.h"
#include "render/Compositor.h"

#include <QSignalSpy>
#include <QStandardPaths>
#include <QApplication>

using namespace kk;
using namespace kk::test;

namespace {
constexpr int kFrames = 100;
} // namespace

class TestRenderQueuePerf : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void initTestCase()
    {
        QStandardPaths::setTestModeEnabled(true);
        initResources();
    }

    void queueIsAsFastAsTheDirectRender()
    {
        QString why;
        if (!ensureFixtures(&why))
            QSKIP(qPrintable(why));
        PanelFixture fx;
        Project& project = fx.project;
        const ImportResult imported
            = project.importMedia({fixture("perf_1080p.mp4"), fixture("h264_25fps.mp4")});
        QCOMPARE(imported.importedIds.size(), 2);
        project.beginEdit(QStringLiteral("perf"));
        TimelineData& tl = project.timeline()->mutableData();
        tl.width = 1920;
        tl.height = 1080;
        tl.fps = {25, 1};
        addClip(tl, TrackType::Video, 0,
            mediaClip(tl, imported.importedIds[0], 0, kFrames, 0, 10'000'000));
        addClip(tl, TrackType::Audio, 0,
            mediaClip(tl, imported.importedIds[1], 0, kFrames, 0, 10'000'000));
        project.endEdit();
        const auto snapshot = project.timeline()->snapshot();
        const auto media = makeMediaPathMap(project.mediaPool()->state());
        QTemporaryDir dir;
        ExportSettings s;
        s.container = QStringLiteral("mp4");
        s.video.codec = QStringLiteral("h264");
        s.video.quality = 20;

        double direct = 0;
        {
            s.outputPath = dir.filePath(QStringLiteral("direct.mp4"));
            Compositor compositor;
            ExportJob job(s, snapshot, media);
            job.setCompositor(&compositor);
            const ExportResult result = job.run();
            QVERIFY2(result.ok, qPrintable(result.error));
            direct = result.averageFps();
        }
        double queued = 0;
        {
            s.outputPath = dir.filePath(QStringLiteral("queued.mp4"));
            RenderQueue queue;
            queue.addJob(QStringLiteral("perf"), s, snapshot, media);
            QSignalSpy finished(&queue, &RenderQueue::jobFinished);
            queue.startAll();
            QVERIFY(finished.wait(120000));
            QVERIFY(finished.first().at(1).toBool());
            queued = queue.job(finished.first().at(0).toULongLong())->result.averageFps();
        }
        // (c) the Deliver page as in the window: viewer, preview compositor, queue panel.
        double page = 0;
        {
            DeliverPage deliver(fx.ctx);
            deliver.resize(1600, 900);
            deliver.show();
            QTest::qWait(300);
            const quint64 id = deliver.addCurrentToQueue(false);
            QVERIFY(id != 0);
            RenderQueue* queue = deliver.renderQueue();
            queue->startAll();
            QVERIFY(queue->waitForIdle(120000));
            QVERIFY2(queue->job(id)->status == RenderQueue::Status::Done,
                qPrintable(queue->job(id)->result.error));
            page = queue->job(id)->result.averageFps();
        }
        std::printf("RENDER QUEUE SPEED direct %.1f fps | queue %.1f fps | Deliver page %.1f fps\n",
            direct, queued, page);
        std::fflush(stdout);
        QVERIFY2(queued > direct * 0.7, "the queue render is much slower than the direct one");
        QVERIFY2(page > direct * 0.7, "the Deliver page render is much slower than the direct one");
    }

    /// The whole window (all pages, viewers, playback engine) around the Deliver page.
    void mainWindowDeliverRender()
    {
        QString why;
        if (!ensureFixtures(&why))
            QSKIP(qPrintable(why));
        Project project;
        SelectionModel selection;
        ActionRegistry actions;
        AppContext ctx;
        actions.loadDefaultKeymap();
        registerStandardActions(actions);
        ctx.project = &project;
        ctx.selection = &selection;
        ctx.actions = &actions;
        const ImportResult imported
            = project.importMedia({fixture("perf_1080p.mp4"), fixture("h264_25fps.mp4")});
        QCOMPARE(imported.importedIds.size(), 2);
        project.beginEdit(QStringLiteral("perf"));
        TimelineData& tl = project.timeline()->mutableData();
        tl.width = 1920;
        tl.height = 1080;
        tl.fps = {25, 1};
        addClip(tl, TrackType::Video, 0,
            mediaClip(tl, imported.importedIds[0], 0, kFrames, 0, 10'000'000));
        addClip(tl, TrackType::Audio, 0,
            mediaClip(tl, imported.importedIds[1], 0, kFrames, 0, 10'000'000));
        project.endEdit();
        MainWindowOptions options;
        options.autosave = false;
        options.restoreLayout = false;
        options.saveLayout = false;
        MainWindow window(ctx, options);
        window.resize(1920, 1080);
        window.show();
        QTest::qWaitForWindowExposed(&window);
        window.setCurrentPage(QStringLiteral("deliver"));
        QTest::qWait(500);
        DeliverPage* deliver = window.deliverPage();
        QVERIFY(deliver);
        const quint64 id = deliver->addCurrentToQueue(false);
        QVERIFY(id != 0);
        RenderQueue* queue = deliver->renderQueue();
        queue->startAll();
        QVERIFY(queue->waitForIdle(120000));
        QVERIFY2(queue->job(id)->status == RenderQueue::Status::Done,
            qPrintable(queue->job(id)->result.error));
        std::printf("RENDER QUEUE SPEED main window %.1f fps\n",
            queue->job(id)->result.averageFps());
        std::fflush(stdout);
    }
};

int main(int argc, char** argv)
{
    QApplication app(argc, argv);
    TestRenderQueuePerf test;
    return QTest::qExec(&test, argc, argv);
}

#include "test_renderqueueperf.moc"
