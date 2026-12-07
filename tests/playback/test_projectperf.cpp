// SPDX-License-Identifier: GPL-3.0-or-later
// Measurement: plays an existing project (KK_PROJECT=/path/x.kkproj) for a while with the
// PlaybackEngine and a fake sound card, and prints fps, dropped frames and the time per stage.
// Never fails on speed; skipped without KK_PROJECT.
//   KK_START=<first frame> KK_SECONDS=<seconds, default 6> KK_VIEWER=<WxH, default 1000x562>
//   KK_PERF_QUALITY=auto|full|half|quarter (default full)  KK_PERF_HW=1 allows hardware decoding
#include "PlaybackTestUtil.h"
#include "core/Project.h"
#include "playback/PlaybackEngine.h"
#include "render/Compositor.h"

#include <QGuiApplication>
#include <QTest>

using namespace kk;

class TestProjectPerf : public QObject
{
    Q_OBJECT
private Q_SLOTS:
    void play()
    {
        const QString path = qEnvironmentVariable("KK_PROJECT");
        if (path.isEmpty())
            QSKIP("measurement; set KK_PROJECT=/path/to/project.kkproj");
        Project project;
        QString error;
        QVERIFY2(project.load(path, &error), qPrintable(error));
        auto fake = std::make_unique<test::FakeAudioOutput>(10, 40);
        PlaybackEngine::Options options;
        options.audio = std::move(fake);
        PlaybackEngine engine(std::move(options));
        engine.setMediaPool(project.mediaPool());
        engine.setTimeline(project.timeline());
        int client = 0;
        QSize viewer(1000, 562);
        const QStringList wh = qEnvironmentVariable("KK_VIEWER").split(QLatin1Char('x'));
        if (wh.size() == 2)
            viewer = QSize(wh[0].toInt(), wh[1].toInt());
        engine.setOutputClient(&client, viewer, engine.compositor()->isGpu());
        const QStringList modes {QStringLiteral("auto"), QStringLiteral("full"),
            QStringLiteral("half"), QStringLiteral("quarter")};
        engine.setQualityMode(PlaybackEngine::QualityMode(
            std::max<qsizetype>(0, modes.indexOf(qEnvironmentVariable("KK_PERF_QUALITY", modes[1])))));
        project.timeline()->setPlayhead(qEnvironmentVariableIntValue("KK_START"));
        QVERIFY(QTest::qWaitFor([&] { return engine.currentFrame() != nullptr; }, 20000));
        engine.play();
        QTest::qWait(700);
        engine.resetStats();
        const int seconds = std::max(1, qEnvironmentVariableIntValue("KK_SECONDS") ?: 6);
        QTest::qWait(seconds * 1000);
        const PlaybackEngine::Stats s = engine.stats();
        engine.pause();
        qInfo("%s | %s | %.2f fps (%lld presented), %lld dropped, render %.1f ms/frame [decode %.1f "
              "upload %.1f composite %.1f output %.1f], quality %.2f at %dx%d",
            qPrintable(engine.compositor()->backendDescription()),
            qPrintable(QFileInfo(path).baseName()), s.fps(), qlonglong(s.presented),
            qlonglong(s.dropped), s.averageRenderMs, s.averageDecodeMs, s.averageUploadMs,
            s.averageCompositeMs, s.averageOutputMs, qualityFactor(engine.currentQuality()),
            engine.renderSize().width(), engine.renderSize().height());
    }
};

int main(int argc, char** argv)
{
    QCoreApplication::setAttribute(Qt::AA_ShareOpenGLContexts);
    QGuiApplication app(argc, argv);
    TestProjectPerf test;
    return QTest::qExec(&test, argc, argv);
}

#include "test_projectperf.moc"
