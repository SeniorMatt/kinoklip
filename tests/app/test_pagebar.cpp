// SPDX-License-Identifier: GPL-3.0-or-later
// The page navigation (docs/behavior-spec.md section 227, GitHub issue 23): icons and labels or
// icons only, hidden altogether (Workspace > Show Page Navigation), or a drop-down switcher at
// the right end of the menu bar. Each mode gives the pages the height of what it removes, the
// page shortcuts and Vim mode keep working, the choice is stored and survives the Resolve look
// switch.
#include "app/MainWindow.h"
#include "ui/common/VimOptions.h"
#include "app/PageBar.h"
#include "app/Theme.h"
#include "app/pages/EditPage.h"
#include "core/Project.h"
#include "core/SelectionModel.h"
#include "ui/common/ActionRegistry.h"
#include "ui/common/AppContext.h"
#include "ui/common/Resources.h"
#include "ui/common/StandardActions.h"
#include "ui/common/StyleTokens.h"

#include <QAction>
#include <QApplication>
#include <QLabel>
#include <QMenu>
#include <QMenuBar>
#include <QSettings>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QStyle>
#include <QStyleOptionToolButton>
#include <QToolButton>
#include <QTest>
#include <QTimer>
#include <QToolButton>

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
        MainWindowOptions options;
        options.autosave = false;
        options.restoreLayout = false;
        options.saveLayout = false;
        window = std::make_unique<MainWindow>(ctx, options);
        window->resize(1366, 768);
        window->show();
        QTest::qWaitForWindowExposed(window.get());
        settle();
    }

    static void settle()
    {
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QCoreApplication::processEvents();
    }
    QAction* action(const char* id) const { return actions.action(QLatin1String(id)); }
    void trigger(const char* id)
    {
        action(id)->trigger();
        settle();
    }
    /// Height of the Edit page: what the timeline can use.
    int pageHeight() const { return window->editPage()->height(); }
    QToolButton* switcher() const { return window->pageBar()->switcherButton(); }
};

} // namespace

class TestPageBar : public QObject
{
    Q_OBJECT
private slots:
    void initTestCase()
    {
        QStandardPaths::setTestModeEnabled(true);
        QCoreApplication::setOrganizationName(QStringLiteral("kinoklip-tests"));
        QCoreApplication::setApplicationName(QStringLiteral("test_pagebar"));
        initResources();
    }
    void init() { QSettings().clear(); }

    void default_is_the_bottom_bar_with_labels()
    {
        Fixture f;
        PageBar* bar = f.window->pageBar();
        QVERIFY(bar->isVisible());
        QVERIFY(!bar->iconsOnly());
        QVERIFY(bar->pagesVisible());
        QVERIFY(f.action("view.show_page_navigation")->isChecked());
        QVERIFY(f.action("view.page_bar_labels")->isChecked());
        QVERIFY(f.action("view.page_bar_bottom")->isChecked());
        QVERIFY(!f.switcher()->isVisible());
    }

    void a_long_page_label_widens_its_button_instead_of_being_elided()
    {
        Fixture f;
        QAction* cut = f.action("view.page_cut");
        QVERIFY(cut);
        const QString longText = QStringLiteral("Быстрый монтаж и ещё длиннее");
        cut->setIconText(longText);
        Fixture::settle();
        QToolButton* button = nullptr;
        for (QToolButton* b : f.window->pageBar()->findChildren<QToolButton*>())
            if (b->defaultAction() == cut)
                button = b;
        QVERIFY(button);
        QVERIFY2(button->width() >= button->fontMetrics().horizontalAdvance(longText),
            qPrintable(QString::number(button->width())));
    }

    // Half a screen with the Vim mode line: the page names ran into each other.
    void a_narrow_window_never_lets_the_pages_overlap()
    {
        Fixture f;
        f.window->show();
        const auto check = [&](int width) {
            PageBar* bar = f.window->pageBar();
            f.window->resize(width, 900); // the window may have a larger smallest width
            Fixture::settle();
            QRect last;
            for (QToolButton* b : bar->findChildren<QToolButton*>()) {
                if (!b->property("kkPage").isValid() || !b->isVisible())
                    continue;
                const QRect r(b->mapTo(bar, QPoint(0, 0)), b->size());
                if (last.isValid() && r.left() <= last.right())
                    return QStringLiteral("%1 px: %2 overlaps").arg(width).arg(b->text());
                if (b->width() < b->minimumWidth() || r.right() > bar->width())
                    return QStringLiteral("%1 px: %2 is squeezed").arg(width).arg(b->text());
                last = r;
            }
            return last.isValid() ? QString() : QStringLiteral("no pages");
        };
        for (const bool vim : {false, true}) {
            f.actions.action(QLatin1String(vimopts::kActionId))->setChecked(vim);
            for (const int width : {1600, 1280, 1024, 900}) {
                const QString wrong = check(width);
                QVERIFY2(wrong.isEmpty(), qPrintable(wrong));
            }
        }
        f.window->resize(1600, 900);
        Fixture::settle();
        QToolButton* page = nullptr;
        for (QToolButton* b : f.window->pageBar()->findChildren<QToolButton*>()) {
            if (b->property("kkPage").isValid())
                page = b;
        }
        QVERIFY(page && page->toolButtonStyle() != Qt::ToolButtonIconOnly); // the names are back
        f.actions.action(QLatin1String(vimopts::kActionId))->setChecked(false);
    }

    // The first start in a small window: the media pool was a sliver, and the Deliver viewer's large
    // timecode lay over the transport buttons.
    void a_small_window_keeps_the_media_pool_and_the_timecode_apart()
    {
        Fixture f;
        f.window->resize(1100, 700);
        f.window->show();
        Fixture::settle();
        auto* pool = f.window->findChild<QWidget*>(QStringLiteral("EditLeftColumn"));
        QVERIFY(pool && pool->isVisible());
        if (f.window->width() >= 1100)
            QVERIFY2(pool->width() >= 180, qPrintable(QString::number(pool->width())));
        f.window->setCurrentPage(QStringLiteral("deliver"));
        Fixture::settle();
        auto* time = f.window->findChild<QLabel*>(QStringLiteral("ViewerBigTimecode"));
        QVERIFY(time);
        if (time->isVisible()) {
            for (QToolButton* b : time->parentWidget()->findChildren<QToolButton*>())
                QVERIFY2(!b->isVisible() || !b->geometry().intersects(time->geometry()), qPrintable(b->toolTip()));
        }
    }

    void icons_only_makes_the_bar_shorter()
    {
        Fixture f;
        const int barBefore = f.window->pageBar()->height();
        const int pageBefore = f.pageHeight();
        f.trigger("view.page_bar_icons");
        QVERIFY(f.window->pageBar()->iconsOnly());
        QVERIFY(f.window->pageBar()->isVisible());
        QVERIFY(f.window->pageBar()->height() < barBefore);
        QVERIFY(f.pageHeight() > pageBefore);
        QVERIFY(f.action("view.page_bar_icons")->isChecked());
        QVERIFY(!f.action("view.page_bar_labels")->isChecked());
        // Clicking the entry that is already chosen keeps it chosen.
        f.trigger("view.page_bar_icons");
        QVERIFY(f.action("view.page_bar_icons")->isChecked());
        f.trigger("view.page_bar_labels");
        QCOMPARE(f.window->pageBar()->height(), barBefore);
        QCOMPARE(f.pageHeight(), pageBefore);
    }

    void hidden_gives_the_pages_the_whole_height_and_keys_still_work()
    {
        Fixture f;
        const int barBefore = f.window->pageBar()->height();
        const int pageBefore = f.pageHeight();
        f.trigger("view.show_page_navigation"); // off
        QVERIFY(!f.window->pageBar()->isVisible());
        QVERIFY(!f.switcher()->isVisible());
        QVERIFY(f.pageHeight() >= pageBefore + barBefore - 2);
        f.trigger("view.page_color");
        QCOMPARE(f.window->currentPageId(), QStringLiteral("color"));
        f.trigger("view.page_edit");
        QCOMPARE(f.window->currentPageId(), QStringLiteral("edit"));
        f.trigger("view.show_page_navigation"); // on again
        QVERIFY(f.window->pageBar()->isVisible());
        QCOMPARE(f.pageHeight(), pageBefore);
    }

    // Issue 23: the switcher button in the menu bar shows the whole name of every page. After a
    // restart on Edit it kept the width of "Edit" and showed "C...g" for Compositing.
    void switcher_button_fits_every_page_name()
    {
        Fixture f;
        if (!f.window->menuBarSwitcherAvailable())
            QSKIP("native menu bar");
        f.window->resize(1366, 768);
        f.window->show();
        QVERIFY(QTest::qWaitForWindowExposed(f.window.get()));
        f.trigger("view.page_edit");
        f.trigger("view.page_bar_menu");
        QToolButton* sw = f.switcher();
        QVERIFY(sw->isVisible());
        const QFontMetrics metrics(sw->font());
        for (const char* page : {"view.page_edit", "view.page_compositing", "view.page_cut",
                 "view.page_color", "view.page_media", "view.page_deliver", "view.page_edit"}) {
            f.trigger(page);
            const QString name = f.action(page)->iconText();
            QCOMPARE(sw->text(), name);
            // The button is laid out at least as wide as its text needs (its icon and arrow come on top).
            QTRY_VERIFY2(sw->width() >= metrics.horizontalAdvance(name) + sw->iconSize().width(),
                qPrintable(QStringLiteral("%1: button %2 px, text %3 px")
                               .arg(name).arg(sw->width()).arg(metrics.horizontalAdvance(name))));
        }
    }

    // Issue 23 again (1.16.2): the menu bar placed the button from its size hint, which was the
    // hint of the current page ("Edit") while the button itself was wider, so it stuck out of the
    // window and "Compositing" was cut. Hint, width and position are the longest name's at every
    // font size, on every page.
    void switcher_hint_and_place_fit_the_longest_page_at_every_font_size()
    {
        Fixture f;
        if (!f.window->menuBarSwitcherAvailable())
            QSKIP("native menu bar");
        f.window->resize(1366, 768);
        f.window->show();
        QVERIFY(QTest::qWaitForWindowExposed(f.window.get()));
        f.trigger("view.page_edit");
        f.trigger("view.page_bar_menu");
        QToolButton* sw = f.switcher();
        QVERIFY(sw->isVisible());
        const QFont original = QApplication::font();
        for (const int percent : {75, 90, 100, 125}) {
            QFont font = original;
            font.setPointSizeF(original.pointSizeF() * percent / 100.0);
            QApplication::setFont(font);
            Fixture::settle();
            QTest::qWait(50);
            for (const char* page : {"view.page_edit", "view.page_compositing", "view.page_edit"}) {
                f.trigger(page);
                Fixture::settle();
                const QFontMetrics metrics(sw->font());
                int longest = 0;
                for (const char* other : {"view.page_media", "view.page_cut", "view.page_edit",
                         "view.page_compositing", "view.page_color", "view.page_audio",
                         "view.page_deliver"}) {
                    if (QAction* a = f.action(other))
                        longest = std::max(longest, metrics.horizontalAdvance(a->iconText()));
                }
                QStyleOptionToolButton opt;
                opt.initFrom(sw);
                opt.font = sw->font();
                opt.fontMetrics = metrics;
                opt.iconSize = sw->iconSize();
                opt.toolButtonStyle = Qt::ToolButtonTextBesideIcon;
                opt.features = QStyleOptionToolButton::HasMenu;
                opt.text = QStringLiteral("Compositing");
                const QSize needed = sw->style()->sizeFromContents(QStyle::CT_ToolButton, &opt,
                    QSize(longest + sw->iconSize().width() + 4, metrics.height()), sw);
                const QString label = QStringLiteral("%1 %2%% w=%3 geo=%4,%5 hint=%6 menubar=%7 kept=%8").arg(page).arg(percent).arg(sw->width()).arg(sw->geometry().x()).arg(sw->geometry().right()).arg(sw->sizeHint().width()).arg(f.window->menuBar()->width()).arg(sw->minimumWidth());
                QTRY_VERIFY2(sw->width() >= needed.width(), qPrintable(label));
                QVERIFY2(sw->sizeHint().width() >= needed.width(), qPrintable(label));
                QVERIFY2(sw->minimumSizeHint().width() >= needed.width(), qPrintable(label));
                // Placed by the menu bar inside the window, ending at its right edge.
                QTRY_VERIFY2(sw->geometry().right() < f.window->menuBar()->width(), qPrintable(label));
                QTRY_VERIFY2(sw->width() == sw->sizeHint().width(), qPrintable(label));
            }
        }
        QApplication::setFont(original);
    }

    void menu_bar_switcher_replaces_the_bar()
    {
        Fixture f;
        if (!f.window->menuBarSwitcherAvailable())
            QSKIP("native menu bar");
        const int barBefore = f.window->pageBar()->height();
        const int pageBefore = f.pageHeight();
        const int menuRow = f.window->menuBar()->height();
        f.trigger("view.page_bar_menu");
        // The corner widget costs the menu row about 2 px (Qt's own margin), not the button's height.
        QVERIFY(f.window->menuBar()->height() <= menuRow + 3);
        QVERIFY(!f.window->pageBar()->isVisible());
        QToolButton* sw = f.switcher();
        QVERIFY(sw->isVisible());
        QCOMPARE(sw->parentWidget(), f.window->menuBar());
        QCOMPARE(f.window->menuBar()->cornerWidget(Qt::TopRightCorner), sw);
        QVERIFY(f.pageHeight() >= pageBefore + barBefore - 2);
        // It names the current page and lists the seven pages with their shortcuts.
        QCOMPARE(sw->text(), f.action("view.page_edit")->iconText());
        QVERIFY(sw->menu());
        int pages = 0;
        for (const QAction* a : sw->menu()->actions()) {
            if (a->text().contains(QLatin1String("Page")) || a->isCheckable())
                ++pages;
        }
        QVERIFY(pages >= 7);
        QAction* color = f.action("view.page_color");
        QVERIFY(sw->menu()->actions().contains(color));
        QVERIFY(!color->shortcut().isEmpty());
        // Choosing a page in the list switches to it and the button follows.
        color->trigger();
        Fixture::settle();
        QCOMPARE(f.window->currentPageId(), QStringLiteral("color"));
        QCOMPARE(sw->text(), color->iconText());
        // Back to the bottom bar (and to the Edit page, whose height is measured).
        f.trigger("view.page_edit");
        f.trigger("view.page_bar_bottom");
        QVERIFY(f.window->pageBar()->isVisible());
        QVERIFY(!f.switcher()->isVisible());
        QTRY_COMPARE(f.pageHeight(), pageBefore);
    }

    void settings_persist()
    {
        {
            Fixture f;
            f.trigger("view.page_bar_icons");
            f.trigger("view.page_bar_menu");
            f.trigger("view.show_page_navigation");
        }
        Fixture g;
        QVERIFY(!g.action("view.show_page_navigation")->isChecked());
        QVERIFY(g.action("view.page_bar_icons")->isChecked());
        QVERIFY(g.action("view.page_bar_menu")->isChecked() == g.window->menuBarSwitcherAvailable());
        QVERIFY(g.window->pageBar()->iconsOnly());
        QVERIFY(!g.window->pageBar()->isVisible());
    }

    void look_switch_keeps_the_mode()
    {
        Fixture f;
        if (!f.window->menuBarSwitcherAvailable())
            QSKIP("native menu bar");
        f.trigger("view.page_bar_icons");
        f.trigger("view.page_bar_menu");
        const bool look = style::resolveLook();
        QSignalSpy rebuilt(f.window.get(), &MainWindow::looksRebuilt);
        theme::setResolveLook(!look);
        QVERIFY(rebuilt.wait(5000));
        Fixture::settle();
        QVERIFY(f.window->pageBar()->iconsOnly());
        QVERIFY(!f.window->pageBar()->isVisible());
        QVERIFY(f.switcher()->isVisible());
        QCOMPARE(f.switcher()->parentWidget(), f.window->menuBar());
        f.trigger("view.page_color");
        QCOMPARE(f.switcher()->text(), f.action("view.page_color")->iconText());
        theme::setResolveLook(look);
        QVERIFY(rebuilt.wait(5000));
        Fixture::settle();
        QVERIFY(f.switcher()->isVisible());
    }

    void vim_mode_line_stays_when_the_bar_is_hidden()
    {
        Fixture f;
        f.trigger("view.show_page_navigation");
        QVERIFY(!f.window->pageBar()->isVisible());
        QAction* vim = f.action("settings.vim_mode");
        vim->setChecked(true);
        Fixture::settle();
        QVERIFY(f.window->pageBar()->isVisible());
        QVERIFY(!f.window->pageBar()->pagesVisible());
        QVERIFY(f.window->pageBar()->height() < 40);
        vim->setChecked(false);
        Fixture::settle();
        QVERIFY(!f.window->pageBar()->isVisible());
    }
};

QTEST_MAIN(TestPageBar)
#include "test_pagebar.moc"
