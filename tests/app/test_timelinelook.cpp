// SPDX-License-Identifier: GPL-3.0-or-later
// Switching the look live (View > Look, Preferences) must leave the Edit page timeline exactly as a
// fresh start in that look would draw it: the same row rectangles, header width, ruler height and
// the same picture.
#include "app/MainWindow.h"
#include "app/Theme.h"
#include "app/pages/EditPage.h"
#include "core/EditOps.h"
#include "core/Project.h"
#include "core/SelectionModel.h"
#include "core/Timeline.h"
#include "ui/common/ActionRegistry.h"
#include "ui/common/AppContext.h"
#include "ui/common/Resources.h"
#include "ui/common/StandardActions.h"
#include "ui/common/StyleTokens.h"
#include "ui/timeline/TimelinePanel.h"
#include "ui/timeline/TimelineLayout.h"
#include "ui/timeline/TimelineWidget.h"

#include <QApplication>
#include <QInputDialog>
#include <QSettings>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTest>

#include <memory>

using namespace kk;

namespace {

struct Fixture
{
    Project project;
    SelectionModel selection;
    ActionRegistry actions;
    AppContext ctx;
    std::unique_ptr<MainWindow> window;

    Fixture()
    {
        actions.loadDefaultKeymap();
        registerStandardActions(actions);
        theme::registerActions(actions);
        ctx.project = &project;
        ctx.selection = &selection;
        ctx.actions = &actions;
        project.beginEdit(QStringLiteral("setup"));
        for (int i = 0; i < 3; ++i) {
            ClipData c;
            c.kind = ClipKind::Solid;
            c.name = QStringLiteral("clip %1").arg(i);
            c.start = i * 60;
            c.duration = 50;
            editops::overwriteClip(project.timeline()->mutableData(), {TrackType::Video, 0}, c);
            editops::overwriteClip(project.timeline()->mutableData(), {TrackType::Audio, 0}, c);
        }
        project.endEdit();
        MainWindowOptions options;
        options.autosave = false;
        options.restoreLayout = false;
        options.saveLayout = false;
        window = std::make_unique<MainWindow>(ctx, options);
        window->resize(1500, 900);
        window->show();
    }
    TimelineWidget* timeline() const { return window->editPage()->timeline()->timelineWidget(); }
};

struct Snapshot
{
    int headerWidth = 0;
    int rulerHeight = 0;
    int scrollY = 0;
    QVector<QRect> rows;
    QSize viewport;
    QImage image;
    QImage panel; ///< the whole timeline panel: tool bar, tabs, scroll bars
};

Snapshot snapshot(Fixture& f)
{
    QTest::qWait(300); // layout, deferred pages, animations settle
    QApplication::processEvents();
    TimelineWidget* w = f.timeline();
    // The panel sizes (splitters) are not the subject here: the same view size for every shot.
    w->setFixedSize(1400, 330);
    w->setPixelsPerFrame(3.0, w->layout().headerWidth()); // fit-to-width depends on the first size
    w->scrollToFrame(0);
    QTest::qWait(100);
    const TimelineLayout& L = w->layout();
    Snapshot s;
    s.headerWidth = L.headerWidth();
    s.rulerHeight = timelinemetrics::rulerHeight();
    s.scrollY = L.scrollY();
    s.viewport = w->viewport()->size();
    for (int i = 0; i < int(L.rows().size()); ++i)
        s.rows << L.rowRect(i);
    s.image = w->viewport()->grab().toImage();
    QWidget* panel = f.window->editPage()->timeline();
    panel->setFixedSize(1450, 420);
    QTest::qWait(200);
    s.panel = panel->grab().toImage();
    panel->setMinimumSize(0, 0);
    panel->setMaximumSize(QWIDGETSIZE_MAX, QWIDGETSIZE_MAX);
    return s;
}

void compare(const Snapshot& a, const Snapshot& b, const QString& what)
{
    QVERIFY2(a.viewport == b.viewport,
        qPrintable(QStringLiteral("%1: the view sizes differ: %2x%3 vs %4x%5").arg(what).arg(a.viewport.width()).arg(a.viewport.height()).arg(b.viewport.width()).arg(b.viewport.height())));
    QVERIFY2(a.headerWidth == b.headerWidth,
        qPrintable(QStringLiteral("%1: header width %2 vs %3").arg(what).arg(a.headerWidth).arg(b.headerWidth)));
    QVERIFY2(a.rulerHeight == b.rulerHeight, qPrintable(what + ": ruler height"));
    QVERIFY2(a.rows == b.rows, qPrintable(what + ": the row rectangles differ"));
    if (a.image != b.image && qEnvironmentVariableIsSet("KK_LOOK_DUMP")) {
        a.image.save(qEnvironmentVariable("KK_LOOK_DUMP") + QStringLiteral("/live.png"));
        b.image.save(qEnvironmentVariable("KK_LOOK_DUMP") + QStringLiteral("/fresh.png"));
    }
    if (a.panel != b.panel && qEnvironmentVariableIsSet("KK_LOOK_DUMP")) {
        a.panel.save(qEnvironmentVariable("KK_LOOK_DUMP") + QStringLiteral("/livepanel.png"));
        b.panel.save(qEnvironmentVariable("KK_LOOK_DUMP") + QStringLiteral("/freshpanel.png"));
    }
    QVERIFY2(a.panel == b.panel, qPrintable(what + ": the timeline panel differs"));
    QVERIFY2(a.image == b.image, qPrintable(what + ": the picture differs"));
}

} // namespace

class TestTimelineLook : public QObject
{
    Q_OBJECT
private slots:
    void initTestCase()
    {
        QStandardPaths::setTestModeEnabled(true);
        QCoreApplication::setOrganizationName(QStringLiteral("kinoklip-tests"));
        QCoreApplication::setApplicationName(QStringLiteral("test_timelinelook"));
        QSettings().clear();
        initResources();
        theme::setResolveLook(false);
        theme::setStyle(QStringLiteral("Fusion"));
        theme::setColorScheme(QStringLiteral("BreezeLight"));
        theme::apply(*qApp);
    }

    void aLiveSwitchLooksLikeAFreshStart()
    {
        // Fresh starts in each look
        Snapshot freshOff, freshOn;
        {
            Fixture f;
            QVERIFY(QTest::qWaitForWindowExposed(f.window.get()));
            freshOff = snapshot(f);
        }
        theme::setResolveLook(true);
        {
            Fixture f;
            QVERIFY(QTest::qWaitForWindowExposed(f.window.get()));
            freshOn = snapshot(f);
        }
        // Live: off -> on -> off
        theme::setResolveLook(false);
        Fixture f;
        QVERIFY(QTest::qWaitForWindowExposed(f.window.get()));
        QSignalSpy rebuilt(f.window.get(), &MainWindow::looksRebuilt);
        theme::setResolveLook(true);
        QVERIFY(rebuilt.wait(5000));
        compare(snapshot(f), freshOn, QStringLiteral("off to on"));
        theme::setResolveLook(false);
        QVERIFY(rebuilt.wait(5000));
        compare(snapshot(f), freshOff, QStringLiteral("on to off"));
        // A colour scheme change in the running look (Preferences) reaches the timeline too: it
        // looks like a fresh start with that scheme
        theme::setColorScheme(QStringLiteral("BreezeDark"));
        theme::apply(*qApp);
        const Snapshot live = snapshot(f);
        QVERIFY(live.image != freshOff.image); // it did change
        Snapshot freshDark;
        {
            Fixture g;
            QVERIFY(QTest::qWaitForWindowExposed(g.window.get()));
            freshDark = snapshot(g);
        }
        compare(live, freshDark, QStringLiteral("scheme change"));
        // ... and a widget style change
        theme::setStyle(QStringLiteral("Windows"));
        const Snapshot windows = snapshot(f);
        Snapshot freshWindows;
        {
            Fixture g;
            QVERIFY(QTest::qWaitForWindowExposed(g.window.get()));
            freshWindows = snapshot(g);
        }
        compare(windows, freshWindows, QStringLiteral("style change"));
    }

    // Pictures for the review (KK_SHOT_DIR=dir): the divider moved up, and the audio tracks hidden,
    // in the Resolve look and with the user's own style in a light and a dark scheme.
    void viewOptionPictures()
    {
        if (!qEnvironmentVariableIsSet("KK_SHOT_DIR"))
            QSKIP("set KK_SHOT_DIR to write the pictures");
        const QString dir = qEnvironmentVariable("KK_SHOT_DIR");
        struct Case { const char* name; bool resolve; const char* scheme; };
        for (const Case c : {Case {"resolve", true, "Kinoklip"}, Case {"dark", false, "BreezeDark"},
                 Case {"light", false, "BreezeLight"}}) {
            theme::setResolveLook(c.resolve);
            theme::setColorScheme(QString::fromLatin1(c.scheme));
            theme::apply(*qApp);
            Fixture f;
            QVERIFY(QTest::qWaitForWindowExposed(f.window.get()));
            snapshot(f);
            TimelineWidget* w = f.timeline();
            QWidget* panel = f.window->editPage()->timeline();
            panel->setFixedSize(1450, 420);
            w->setAudioTracksHidden(false);
            QTest::qWait(200);
            panel->grab().save(QStringLiteral("%1/%2-default.png").arg(dir, c.name));
            QTest::mousePress(w->viewport(), Qt::LeftButton, {}, QPoint(100, w->layout().dividerY() + 1));
            QTest::mouseMove(w->viewport(), QPoint(100, w->layout().dividerY() - 30));
            QTest::mouseRelease(w->viewport(), Qt::LeftButton, {}, QPoint(100, w->layout().dividerY()));
            QTest::qWait(200);
            panel->grab().save(QStringLiteral("%1/%2-divider-up.png").arg(dir, c.name));
            QInputDialog ask;
            ask.setInputMode(QInputDialog::DoubleInput);
            ask.setWindowTitle(QStringLiteral("Detect Scene Cuts"));
            ask.setLabelText(QStringLiteral("Sensitivity (a lower number finds more cuts):"));
            ask.setDoubleRange(0.05, 0.95);
            ask.setDoubleDecimals(2);
            ask.setDoubleValue(0.3);
            ask.setDoubleStep(0.05);
            ask.show();
            QVERIFY(QTest::qWaitForWindowExposed(&ask));
            ask.grab().save(QStringLiteral("%1/%2-scenecut-dialog.png").arg(dir, c.name));
            ask.close();
            w->setAudioTracksHidden(true);
            QTest::qWait(200);
            panel->grab().save(QStringLiteral("%1/%2-audio-hidden.png").arg(dir, c.name));
        }
    }
};

QTEST_MAIN(TestTimelineLook)
#include "test_timelinelook.moc"
