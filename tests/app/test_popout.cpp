// SPDX-License-Identifier: GPL-3.0-or-later
// Floating panels (spec section 320, issue 87): every panel out and back on every page, restart,
// a missing screen, layout presets, look switch, drag and drop, dual screen, no leaks.
#include "../core/ClassicTimeline.h"
#include "../media/MediaTestUtil.h"
#include "app/MainWindow.h"
#include "app/Theme.h"
#include "app/pages/EditPage.h"
#include "core/Project.h"
#include "core/SelectionModel.h"
#include "core/Timeline.h"
#include "ui/common/ActionRegistry.h"
#include "ui/common/AppContext.h"
#include "ui/common/DragMime.h"
#include "ui/common/Page.h"
#include "ui/common/PopOut.h"
#include "ui/common/Resources.h"
#include "ui/common/StandardActions.h"
#include "ui/common/StyleTokens.h"
#include "ui/mediapool/MediaPoolPanel.h"
#include "ui/timeline/TimelinePanel.h"
#include "ui/timeline/TimelineWidget.h"
#include "ui/viewer/CleanFeed.h"
#include "ui/viewer/GlViewerSurface.h"
#include "ui/viewer/ViewerPanel.h"

#include <QAbstractButton>
#include <QAction>
#include <QDragEnterEvent>
#include <QMenu>
#include <QMenuBar>
#include <QMimeData>
#include <QOpenGLContext>
#include <QScreen>
#include <QSettings>
#include <QSignalSpy>
#include <QSplitter>
#include <QStandardPaths>
#include <QTest>
#include <QVBoxLayout>

#include <memory>

using namespace kk;
using kk::test::ensureFixtures;
using kk::test::fixture;

namespace {

const QStringList kPages {QStringLiteral("media"), QStringLiteral("cut"), QStringLiteral("edit"),
    QStringLiteral("compositing"), QStringLiteral("color"), QStringLiteral("audio"),
    QStringLiteral("deliver")};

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
        ctx.project = &project;
        ctx.selection = &selection;
        ctx.actions = &actions;
        MainWindowOptions options;
        options.autosave = false;
        window = std::make_unique<MainWindow>(ctx, options);
        window->resize(1600, 900);
        window->show();
        QVERIFY2(QTest::qWaitForWindowExposed(window.get()), "main window");
    }

    PopOut* edit(const char* key) const
    {
        return window->editPage()->popOut(QLatin1String(key));
    }
};

QStringList visibleTopLevels()
{
    QStringList names;
    for (QWidget* w : QApplication::topLevelWidgets()) {
        if (w->isVisible())
            names << w->objectName();
    }
    return names;
}

/// The extent of @p panel along its splitter.
int extent(QWidget* panel)
{
    auto* splitter = qobject_cast<QSplitter*>(panel->parentWidget());
    if (!splitter)
        return 0;
    return splitter->orientation() == Qt::Horizontal ? panel->width() : panel->height();
}

} // namespace

class TestPopOut : public QObject
{
    Q_OBJECT
private slots:
    void initTestCase()
    {
        QStandardPaths::setTestModeEnabled(true);
        QCoreApplication::setOrganizationName(QStringLiteral("kinoklip-tests"));
        QCoreApplication::setApplicationName(QStringLiteral("test_popout"));
        initResources();
        theme::apply(*qApp);
    }
    void init() { QSettings().clear(); }

    void everyPanelOutAndBackOnEveryPage()
    {
        Fixture f;
        for (const QString& id : kPages) {
            QVERIFY(f.window->setCurrentPage(id));
            QCoreApplication::processEvents();
            Page* page = f.window->page(id);
            QVERIFY2(!page->popOuts().isEmpty(), qPrintable(id));
            for (PopOut* popOut : page->popOuts()) {
                const QByteArray what = (id + u' ' + popOut->key()).toUtf8();
                QWidget* panel = popOut->panel();
                const bool shown = panel->isVisible();
                // Once out and back first: a column the page hides or shows for this panel has
                // settled then, and only the round trip below is measured.
                popOut->toggleAction()->trigger();
                popOut->toggleAction()->trigger();
                QTest::qWait(100);
                QVERIFY2(panel->isVisible(), what);
                const int before = extent(panel);
                popOut->toggleAction()->trigger();
                QVERIFY2(popOut->isFloating(), what);
                QVERIFY2(panel->window() == popOut->window(), what);
                QTRY_VERIFY2(popOut->window()->isVisible(), what);
                QVERIFY2(panel->isVisible(), what);
                popOut->toggleAction()->trigger();
                QCoreApplication::processEvents();
                QVERIFY2(!popOut->isFloating(), what);
                QVERIFY2(panel->window() == f.window.get(), what);
                QVERIFY2(!popOut->window()->isVisible(), what);
                if (before > 0) {
                    for (int i = 0; i < 50 && std::abs(extent(panel) - before) > 2; ++i)
                        QTest::qWait(20); // the splitter lays out in its own time
                    QStringList sizes;
                    if (auto* splitter = qobject_cast<QSplitter*>(panel->parentWidget())) {
                        for (int size : splitter->sizes())
                            sizes << QString::number(size);
                    }
                    QVERIFY2(std::abs(extent(panel) - before) <= 2,
                        qPrintable(QStringLiteral("%1: %2 before, %3 after; splitter %4")
                                .arg(QString::fromUtf8(what))
                                .arg(before)
                                .arg(extent(panel))
                                .arg(sizes.join(u' '))));
                }
                if (!shown)
                    panel->hide();
                QCoreApplication::processEvents(); // the splitter lays out before the next one
            }
        }
    }

    void closingTheWindowDocks()
    {
        Fixture f;
        PopOut* pool = f.edit("mediaPool");
        pool->setFloating(true);
        QTRY_VERIFY(pool->window()->isVisible());
        pool->window()->close();
        QTRY_VERIFY(!pool->isFloating());
        QVERIFY(pool->panel()->isVisible());
    }

    void otherPageHidesAndClosingTheMainWindowClosesAll()
    {
        Fixture f;
        PopOut* pool = f.edit("mediaPool");
        pool->setFloating(true);
        f.edit("timeline")->setFloating(true);
        QVERIFY(f.window->setCurrentPage(QStringLiteral("color")));
        QVERIFY(!pool->window()->isVisible());
        QVERIFY(f.window->setCurrentPage(QStringLiteral("edit")));
        QTRY_VERIFY(pool->window()->isVisible());
        f.window->close();
        QCoreApplication::processEvents();
        QVERIFY2(visibleTopLevels().isEmpty(), qPrintable(visibleTopLevels().join(u' ')));
    }

    void restartKeepsFloatingPanelsAndTheirSize()
    {
        {
            Fixture f;
            f.edit("mediaPool")->setFloating(true);
            f.edit("mediaPool")->window()->resize(520, 430);
            f.edit("timelineViewer")->setFloating(true);
            QCoreApplication::processEvents();
            f.window->close();
        }
        Fixture f;
        QVERIFY(f.edit("mediaPool")->isFloating());
        QVERIFY(f.edit("timelineViewer")->isFloating());
        QVERIFY(!f.edit("inspector")->isFloating());
        QTRY_VERIFY(f.edit("mediaPool")->window()->isVisible());
        QCOMPARE(f.edit("mediaPool")->window()->size(), QSize(520, 430));
        f.edit("mediaPool")->setFloating(false);
        QVERIFY(f.edit("mediaPool")->panel()->isVisible());
        QVERIFY(f.edit("mediaPool")->panel()->width() > 50);
    }

    void aWindowNeverOpensOffScreen()
    {
        const QList<QRect> screens {QRect(0, 0, 1920, 1080)};
        const QRect inside(100, 100, 600, 400);
        QCOMPARE(PopOut::fitToScreens(inside, screens), inside);
        const QRect lost = PopOut::fitToScreens(QRect(4000, 200, 600, 400), screens);
        QVERIFY(screens.first().contains(lost));
        QCOMPARE(lost.size(), QSize(600, 400));
        QVERIFY(screens.first().contains(
            PopOut::fitToScreens(QRect(0, -900, 3000, 2000), screens)));
        {
            QSettings settings;
            Fixture f;
            f.edit("mediaPool")->setFloating(true);
            f.window->close();
        }
        // The stored screen is gone and the place is far outside.
        QSettings settings;
        for (const QString& key : settings.allKeys()) {
            if (key.endsWith(QLatin1String("popout/mediaPool/screen")))
                settings.setValue(key, QStringLiteral("unplugged"));
            if (key.endsWith(QLatin1String("popout/mediaPool/geometry")))
                settings.setValue(key, QRect(9000, 9000, 500, 400));
        }
        settings.sync();
        Fixture f;
        QWidget* window = f.edit("mediaPool")->window();
        QTRY_VERIFY(window->isVisible());
        QVERIFY(window->screen()->availableGeometry().intersects(window->geometry()));
    }

    void layoutPresetsKeepFloatingPanels()
    {
        Fixture f;
        QVERIFY(f.window->saveLayoutPreset(QStringLiteral("docked")));
        f.edit("mediaPool")->setFloating(true);
        QVERIFY(f.window->saveLayoutPreset(QStringLiteral("floating")));
        QVERIFY(f.window->loadLayoutPreset(QStringLiteral("docked")));
        QVERIFY(!f.edit("mediaPool")->isFloating());
        QVERIFY(f.window->loadLayoutPreset(QStringLiteral("floating")));
        QVERIFY(f.edit("mediaPool")->isFloating());
    }

    void lookSwitchRebuildsWithFloatingPanels()
    {
        const bool before = style::resolveLook();
        Fixture f;
        f.edit("mediaPool")->setFloating(true);
        QSignalSpy rebuilt(f.window.get(), &MainWindow::looksRebuilt);
        theme::setResolveLook(!before);
        QVERIFY(rebuilt.wait(10000));
        QVERIFY(f.edit("mediaPool")->isFloating());
        QTRY_VERIFY(f.edit("mediaPool")->window()->isVisible());
        theme::setResolveLook(before);
        QVERIFY(rebuilt.wait(10000));
        f.edit("mediaPool")->setFloating(false);
        QVERIFY(f.edit("mediaPool")->panel()->isVisible());
    }

    void dragFromAFloatingPoolToTheTimeline()
    {
        QString skip;
        if (!ensureFixtures(&skip))
            QSKIP(qPrintable(skip));
        Fixture f;
        kk::test::useClassicTimeline(f.project);
        const ImportResult imported = f.project.importMedia({fixture("h264_25fps.mp4")});
        QCOMPARE(imported.importedIds.size(), 1);
        PopOut* pool = f.edit("mediaPool");
        pool->setFloating(true);
        QTRY_VERIFY(pool->window()->isVisible());
        QMimeData mime;
        mime.setData(QLatin1String(mime::MediaItems), imported.importedIds.front().toUtf8());
        QWidget* view = f.window->editPage()->timeline()->timelineWidget()->viewport();
        const QPointF at(view->width() / 2.0, view->height() * 0.6);
        QDragEnterEvent enter(at.toPoint(), Qt::CopyAction, &mime, Qt::LeftButton, {});
        QCoreApplication::sendEvent(view, &enter);
        QDragMoveEvent move(at.toPoint(), Qt::CopyAction, &mime, Qt::LeftButton, {});
        QCoreApplication::sendEvent(view, &move);
        QDropEvent drop(at, Qt::CopyAction, &mime, Qt::LeftButton, {});
        QCoreApplication::sendEvent(view, &drop);
        QVERIFY(drop.isAccepted());
        int clips = 0;
        for (const auto& track : f.project.timeline()->data().videoTracks)
            clips += int(track.clips.size());
        QVERIFY(clips > 0);
    }

    void dualScreenFloatsViewersAndScopes()
    {
        Fixture f;
        f.window->setDualScreen(true);
        QVERIFY(f.edit("sourceViewer")->isFloating());
        QVERIFY(f.edit("timelineViewer")->isFloating());
        QVERIFY(!f.edit("mediaPool")->isFloating());
        QVERIFY(!f.edit("timeline")->isFloating());
        QVERIFY(f.window->page(QStringLiteral("color"))->popOut(QStringLiteral("scopes"))->isFloating());
        f.window->swapScreens(); // one screen: nothing to swap
        f.window->setDualScreen(false);
        QVERIFY(!f.edit("sourceViewer")->isFloating());
    }

    /// Workspace > Video Clean Feed: the picture alone on a chosen screen, None closes it.
    void cleanFeedShowsOnlyThePicture()
    {
        Fixture f;
        auto* menu = f.window->menuBar()->findChild<QMenu*>(QStringLiteral("menu:view.clean_feed"));
        QVERIFY(menu);
        Q_EMIT menu->aboutToShow();
        auto* none = menu->findChild<QAction*>(QStringLiteral("feed:none"));
        QVERIFY(none && none->isChecked());
        QVERIFY(!f.window->cleanFeed());
        QScreen* screen = QGuiApplication::primaryScreen();
        auto* entry = menu->findChild<QAction*>(QStringLiteral("feed:") + screen->name());
        QVERIFY(entry && !entry->isChecked());
        entry->trigger();
        CleanFeed* feed = f.window->cleanFeed();
        QVERIFY(feed && feed->isVisible() && feed->isFullScreen());
        QCOMPARE(feed->screen(), screen);
        // Nothing but the picture: no viewer with its handles and buttons.
        QVERIFY(feed->findChildren<ViewerPanel*>().isEmpty());
        QVERIFY(feed->findChildren<QAbstractButton*>().isEmpty());
        Q_EMIT menu->aboutToShow();
        entry = menu->findChild<QAction*>(QStringLiteral("feed:") + screen->name());
        QVERIFY(entry && entry->isChecked());
        f.window->setCleanFeed(nullptr);
        QVERIFY(!feed->isVisible());
        // Opened again it is the same window; a double-click closes it.
        f.window->setCleanFeed(screen);
        QCOMPARE(f.window->cleanFeed(), feed);
        QTest::mouseDClick(feed, Qt::LeftButton);
        QVERIFY(!feed->isVisible());
        // It belongs to the main window: closing that one ends it too.
        f.window->setCleanFeed(screen);
        QPointer<CleanFeed> watch = feed;
        f.window.reset();
        QVERIFY(!watch);
    }

    void fiftyCyclesLeaveNothingBehind()
    {
        Fixture f;
        PopOut* viewer = f.edit("timelineViewer");
        viewer->setFloating(true);
        viewer->setFloating(false);
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        const auto count = f.window->findChildren<QObject*>().size();
        for (int i = 0; i < 50; ++i) {
            viewer->setFloating(true);
            QCoreApplication::processEvents();
            viewer->setFloating(false);
            QCoreApplication::processEvents();
        }
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QCOMPARE(f.window->findChildren<QObject*>().size(), count);
    }

    /// The picture survives the move to another window (a new GL context).
    void thePictureSurvivesAMove()
    {
        QWidget first;
        QWidget second;
        auto* surface = new GlViewerSurface;
        (new QVBoxLayout(&first))->addWidget(surface);
        new QVBoxLayout(&second);
        first.resize(320, 180);
        second.resize(480, 270);
        first.show();
        QVERIFY(QTest::qWaitForWindowExposed(&first));
        if (!surface->context() || !surface->isValid())
            QSKIP("no OpenGL here");
        QImage red(320, 180, QImage::Format_ARGB32);
        red.fill(Qt::red);
        surface->setAspect(red.size());
        surface->setFrame(red);
        const auto centre = [surface] {
            const QImage grab = surface->grabFramebuffer();
            return grab.pixelColor(grab.width() / 2, grab.height() / 2);
        };
        QCOMPARE(centre(), QColor(Qt::red));
        second.show();
        second.layout()->addWidget(surface);
        QVERIFY(QTest::qWaitForWindowExposed(&second));
        QCOMPARE(centre(), QColor(Qt::red));
        first.layout()->addWidget(surface);
        QCoreApplication::processEvents();
        QCOMPARE(centre(), QColor(Qt::red));
    }
};

QTEST_MAIN(TestPopOut)
#include "test_popout.moc"
