// SPDX-License-Identifier: GPL-3.0-or-later
// Page switch timing (start-up work): the first switch to each page (the page is built when it
// was not yet) and a later one, each with the page drawn. Prints the times (qInfo) and fails only
// when a switch takes seconds: the offscreen raster path is no measure of a real GPU, but a page
// that suddenly costs ten times more shows up here.
#include "app/MainWindow.h"
#include "app/Theme.h"
#include "core/Project.h"
#include "core/SelectionModel.h"
#include "ui/common/ActionRegistry.h"
#include "ui/common/AppContext.h"
#include "ui/common/Resources.h"
#include "ui/common/StandardActions.h"

#include <QApplication>
#include <QElapsedTimer>
#include <QSettings>
#include <QStandardPaths>
#include <QTest>

using namespace kk;

class TestPageSwitchTiming : public QObject
{
    Q_OBJECT
private slots:
    void initTestCase()
    {
        QStandardPaths::setTestModeEnabled(true);
        QCoreApplication::setOrganizationName(QStringLiteral("kinoklip-tests"));
        QCoreApplication::setApplicationName(QStringLiteral("test_pageswitchtiming"));
        QSettings().clear();
        initResources();
        theme::apply(*qApp);
    }

    void switchesAreQuick()
    {
        Project project;
        SelectionModel selection;
        ActionRegistry actions;
        actions.loadDefaultKeymap();
        registerStandardActions(actions);
        AppContext ctx;
        ctx.project = &project;
        ctx.selection = &selection;
        ctx.actions = &actions;
        MainWindowOptions options;
        options.autosave = false;
        options.lazyPages = true;
        MainWindow window(ctx, options);
        window.resize(1600, 900);
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        QTest::qWait(100);
        const auto timeSwitch = [&](const QString& id) -> qint64 {
            QElapsedTimer timer;
            timer.start();
            if (!window.setCurrentPage(id))
                return qint64(-1);
            window.repaint(); // the page drawn
            QCoreApplication::processEvents();
            return timer.elapsed();
        };
        for (const char* page : {"color", "audio", "compositing", "deliver", "cut", "media", "edit"}) {
            const QString id = QLatin1String(page);
            const qint64 first = timeSwitch(id);
            const qint64 other = timeSwitch(id == QLatin1String("edit") ? QStringLiteral("cut")
                                                                           : QStringLiteral("edit"));
            const qint64 later = timeSwitch(id);
            qInfo().noquote() << "page switch" << id << "first" << first << "ms, later" << later
                              << "ms (back" << other << "ms)";
            QVERIFY2(first >= 0 && first < 5000, qPrintable(id));
            QVERIFY2(later < 3000, qPrintable(id));
        }
    }
};

QTEST_MAIN(TestPageSwitchTiming)
#include "test_pageswitchtiming.moc"
