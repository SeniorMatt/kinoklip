// SPDX-License-Identifier: GPL-3.0-or-later
// Memory over a long playback (spec 379): the main window plays 50 different 1080p clips for
// KK_MEM_SECONDS (default 60), again and again, and prints the process memory and what is held
// every 30 s (lines starting with MEMLONG). Only with KK_PERF=1.
#include "../app/PerfUtil.h"
#include "../render/RenderTestUtil.h"
#include "app/MainWindow.h"
#include "core/MemoryBudget.h"
#include "core/Project.h"
#include "core/SelectionModel.h"
#include "media/MediaCache.h"
#include "playback/PlaybackEngine.h"
#include "render/Compositor.h"
#include "ui/common/ActionRegistry.h"
#include "ui/common/AppContext.h"
#include "ui/common/Resources.h"
#include "ui/common/StandardActions.h"

#include <QApplication>
#include <QSettings>
#include <QTemporaryDir>
#include <QTest>

#ifdef __GLIBC__
#include <malloc.h>
#endif

using namespace kk;

namespace {

QHash<QByteArray, double> statusMiB()
{
    QHash<QByteArray, double> out;
    QFile f(QStringLiteral("/proc/self/status"));
    if (f.open(QIODevice::ReadOnly)) {
        for (const QByteArray& line : f.readAll().split('\n')) {
            const int colon = line.indexOf(':');
            const double v = line.mid(colon + 1).simplified().split(' ').value(0).toDouble();
            out.insert(line.left(colon), line.startsWith("Threads") ? v : v / 1024.0);
        }
    }
    return out;
}

} // namespace

class TestMemoryLong : public QObject
{
    Q_OBJECT
private slots:
    void fiftyClips()
    {
        if (qEnvironmentVariableIsEmpty("KK_PERF"))
            QSKIP("measurement; set KK_PERF=1");
        QStandardPaths::setTestModeEnabled(true);
        QCoreApplication::setOrganizationName(QStringLiteral("kinoklip-tests"));
        QCoreApplication::setApplicationName(QStringLiteral("test_memorylong"));
        QSettings().clear();
        initResources();
        constexpr int kClips = 50;
        QTemporaryDir dir;
        QStringList files {dir.filePath(QStringLiteral("clip0.mp4"))};
        QVERIFY(perf::makeClip(files[0], QStringLiteral("1920x1080"), 4, QStringLiteral("libx264")));
        for (int i = 1; i < kClips; ++i) {
            files << dir.filePath(QStringLiteral("clip%1.mp4").arg(i));
            QVERIFY(QFile::copy(files[0], files[i]));
        }
        Project project;
        SelectionModel selection;
        ActionRegistry actions;
        actions.loadDefaultKeymap();
        registerStandardActions(actions);
        PlaybackEngine engine;
        engine.setMediaPool(project.mediaPool());
        engine.setTimeline(project.timeline());
        QObject::connect(&engine, &PlaybackEngine::rateChanged, &engine,
            [](double rate) { media::MediaCache::instance().setPlaybackActive(rate != 0.0); });
        AppContext ctx;
        ctx.project = &project;
        ctx.selection = &selection;
        ctx.actions = &actions;
        ctx.playback = &engine;
        const ImportResult imported = project.importMedia(files);
        QCOMPARE(imported.importedIds.size(), kClips);
        project.beginEdit(QStringLiteral("clips"));
        TimelineData& tl = project.timeline()->mutableData();
        tl = makeDefaultTimeline(QStringLiteral("t"), {30, 1}, 1920, 1080, 1, 1);
        for (int i = 0; i < kClips; ++i) {
            ClipData c = test::mediaClip(tl, imported.importedIds[i], i * 90, 90, 0, 4'000'000);
            tl.videoTracks[0].clips.push_back(c);
        }
        project.endEdit();
        MainWindowOptions options;
        options.autosave = false;
        options.restoreLayout = false;
        options.saveLayout = false;
        MainWindow window(ctx, options);
        window.resize(1600, 900);
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        media::MediaCache& cache = media::MediaCache::instance();
        const int seconds = qEnvironmentVariableIntValue("KK_MEM_SECONDS") ?: 60;
        qInfo("MEMLONG processor: %s | %s", perf::cpuName().constData(),
            qPrintable(engine.compositor()->backendDescription()));
        const auto sample = [&](int at) {
            const auto m = statusMiB();
            const render::ResourceStats s = engine.compositor()->resourceStats();
            qInfo("MEMLONG %4d s: rss %.0f (anon %.0f file %.0f shmem %.0f, peak %.0f) MiB, "
                  "threads %.0f, files %d, decoders %d+%d, tiles %d, titles %d, targets %.0f "
                  "MiB, outputs %d (%.0f MiB), frames %d",
                at, m["VmRSS"], m["RssAnon"], m["RssFile"], m["RssShmem"], m["VmHWM"],
                m["Threads"],
                int(QDir(QStringLiteral("/proc/self/fd")).entryList(QDir::NoDotAndDotDot
                                                                    | QDir::AllEntries
                                                                    | QDir::System)
                        .size()),
                s.decoders, cache.idleDecoderCount(), cache.cachedImageCount(), s.titleTextures,
                double(s.targetBytes) / 1048576.0, s.outputSlots,
                double(s.outputSlotBytes) / 1048576.0, int(RenderedFrame::aliveCount()));
        };
        const auto heap = [](int at) {
#ifdef __GLIBC__
            const struct mallinfo2 h = mallinfo2();
            qInfo("MEMLONG %4d s: heap in use %.0f MiB, free but kept %.0f MiB, mapped %.0f MiB",
                at, double(h.uordblks) / 1048576.0, double(h.fordblks) / 1048576.0,
                double(h.hblkhd) / 1048576.0);
#endif
        };
        QTest::qWait(3000);
        sample(0);
        heap(0);
        QElapsedTimer t;
        t.start();
        qint64 next = 30000;
        while (t.elapsed() < seconds * 1000LL) {
            if (!engine.isPlaying()) {
                engine.seek(0);
                project.timeline()->setPlayhead(0);
                engine.play();
            }
            QTest::qWait(250);
            if (t.elapsed() >= next) {
                sample(int(next / 1000));
                heap(int(next / 1000));
                next += 30000;
            }
        }
        engine.pause();
        QTest::qWait(20000);
        sample(seconds + 20);
        heap(seconds + 20);
    }

    void cleanupTestCase() { media::MediaCache::instance().shutdown(); }
};

int main(int argc, char** argv)
{
    kk::membudget::tuneAllocator(); // as the application does (main.cpp)
    return kk::test::glTestMain<TestMemoryLong, QApplication>(argc, argv);
}

#include "test_memorylong.moc"
