// SPDX-License-Identifier: GPL-3.0-or-later
// Idle cost (spec 379): a project open, playback paused. For every page: processor time per
// thread over KK_IDLE_SECONDS (default 20), and the paint and timer events of the interface
// thread by class. Prints lines starting with IDLE; never fails on speed. Only with KK_PERF=1.
#include "../render/RenderTestUtil.h"
#include "PerfUtil.h"
#include "app/MainWindow.h"
#include "app/Theme.h"
#include "core/Project.h"
#include "core/SelectionModel.h"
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

using namespace kk;

class EventCounter : public QObject
{
public:
    QHash<QString, int> paints, timers;
    bool eventFilter(QObject* watched, QEvent* event) override
    {
        const auto name = [watched] {
            QString n = QString::fromLatin1(watched->metaObject()->className());
            if (!watched->objectName().isEmpty())
                n += u':' + watched->objectName();
            else if (watched->parent())
                n += u'<' + QString::fromLatin1(watched->parent()->metaObject()->className());
            return n;
        };
        if (event->type() == QEvent::Paint)
            ++paints[name()];
        else if (event->type() == QEvent::Timer)
            ++timers[name()];
        return false;
    }
};

class TestIdlePerf : public QObject
{
    Q_OBJECT
private slots:
    void initTestCase()
    {
        if (qEnvironmentVariableIsEmpty("KK_PERF"))
            QSKIP("measurement; set KK_PERF=1");
        QStandardPaths::setTestModeEnabled(true);
        QCoreApplication::setOrganizationName(QStringLiteral("kinoklip-tests"));
        QCoreApplication::setApplicationName(QStringLiteral("test_idleperf"));
        QSettings().clear();
        initResources();
        theme::apply(*qApp);
    }

    void idle()
    {
        QTemporaryDir dir;
        const QString clip = dir.filePath(QStringLiteral("idle.mp4"));
        QVERIFY(perf::makeClip(clip, QStringLiteral("1920x1080"), 8, QStringLiteral("libx264")));
        Project project;
        SelectionModel selection;
        ActionRegistry actions;
        actions.loadDefaultKeymap();
        registerStandardActions(actions);
        PlaybackEngine engine;
        engine.setMediaPool(project.mediaPool());
        engine.setTimeline(project.timeline());
        AppContext ctx;
        ctx.project = &project;
        ctx.selection = &selection;
        ctx.actions = &actions;
        ctx.playback = &engine;
        const QString media = project.importMedia({clip}).importedIds.value(0);
        QVERIFY(!media.isEmpty());
        project.beginEdit(QStringLiteral("clips"));
        TimelineData& tl = project.timeline()->mutableData();
        for (int i = 0; i < 4; ++i) {
            ClipData c = test::mediaClip(tl, media, i * 100, 100, 0, 8'000'000);
            test::addClip(tl, TrackType::Video, i % 2, c);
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
        window.activateWindow();
        const int seconds = qEnvironmentVariableIntValue("KK_IDLE_SECONDS") ?: 20;
        qInfo("IDLE processor: %s | %s", perf::cpuName().constData(),
            qPrintable(engine.compositor()->backendDescription()));
        for (const char* page : {"media", "cut", "edit", "compositing", "color", "audio", "deliver"}) {
            QVERIFY(window.setCurrentPage(QLatin1String(page)));
            engine.play();
            QTest::qWait(1000);
            engine.pause();
            QTest::qWait(5000);
            EventCounter counter;
            qApp->installEventFilter(&counter);
            const QHash<QString, double> before = perf::threadCpuMs();
            QTest::qWait(seconds * 1000);
            const QHash<QString, double> after = perf::threadCpuMs();
            qApp->removeEventFilter(&counter);
            double total = 0;
            QString threads;
            for (auto it = after.begin(); it != after.end(); ++it) {
                const double used = it.value() - before.value(it.key());
                total += used;
                if (used >= 20)
                    threads += QStringLiteral(" %1=%2").arg(it.key()).arg(used, 0, 'f', 0);
            }
            const auto list = [](const QHash<QString, int>& counts) {
                QString s;
                for (auto it = counts.begin(); it != counts.end(); ++it)
                    s += QStringLiteral(" %1=%2").arg(it.key()).arg(it.value());
                return s;
            };
            qInfo("IDLE %-11s %5.2f %% of one core over %d s; threads(ms):%s", page,
                total / (seconds * 10.0), seconds, qPrintable(threads));
            qInfo("IDLE %-11s paints:%s | timers:%s", page, qPrintable(list(counter.paints)),
                qPrintable(list(counter.timers)));
        }
    }
};

int main(int argc, char** argv)
{
    return kk::test::glTestMain<TestIdlePerf, QApplication>(argc, argv);
}

#include "test_idleperf.moc"
