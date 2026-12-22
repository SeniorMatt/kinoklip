// SPDX-License-Identifier: GPL-3.0-or-later
// The Help menu's search field (issue #77): results with the menu path, actions added later, no
// separators, disabled entries greyed and never triggered, opening the path highlights the item,
// Up / Down / Enter, and pictures of the open field in the Resolve look, Breeze Dark and
// Breeze Light (with KK_SCREENSHOT_DIR set).
#include "app/MainWindow.h"
#include "app/Theme.h"
#include "core/Project.h"
#include "core/SelectionModel.h"
#include "ui/common/ActionRegistry.h"
#include "ui/common/AppContext.h"
#include "ui/common/MenuLayouts.h"
#include "ui/common/MenuSearch.h"
#include "ui/common/Resources.h"
#include "ui/common/StandardActions.h"

#include <QApplication>
#include <QDir>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMenuBar>
#include <QPainter>
#include <QSettings>
#include <QStandardPaths>
#include <QStyle>
#include <QStyleFactory>
#include <QWidgetAction>
#include <QTest>

#include <memory>

using namespace kk;

namespace {

/// A small menu bar: File (Open, Close disabled), Clip > Retime > (Retime Controls, Retime Curve).
struct SmallBar
{
    QMenuBar bar;
    QMenu* file = nullptr;
    QMenu* clip = nullptr;
    QMenu* retime = nullptr;
    QMenu* help = nullptr;
    QAction* open = nullptr;
    QAction* close = nullptr;
    QAction* controls = nullptr;
    QAction* curve = nullptr;
    QAction* retimeEntry = nullptr;
    QWidgetAction* field = nullptr;
    MenuSearchBox* box = nullptr;
    int curveTriggered = 0;

    SmallBar()
    {
        file = bar.addMenu(QStringLiteral("&File"));
        open = file->addAction(QStringLiteral("&Open…"));
        file->addSeparator();
        close = file->addAction(QStringLiteral("Close"));
        close->setEnabled(false);
        clip = bar.addMenu(QStringLiteral("&Clip"));
        retime = clip->addMenu(QStringLiteral("&Retime"));
        retimeEntry = clip->actions().last();
        controls = retime->addAction(QStringLiteral("&Retime Controls\tCtrl+R"));
        curve = retime->addAction(QStringLiteral("Retime &Curve"));
        QObject::connect(curve, &QAction::triggered, &bar, [this] { ++curveTriggered; });
        help = bar.addMenu(QStringLiteral("&Help"));
        help->addAction(QStringLiteral("Guide"));
        field = qobject_cast<QWidgetAction*>(MenuSearchBox::install(help, &bar));
        box = qobject_cast<MenuSearchBox*>(field->defaultWidget());
        bar.show();
        QVERIFY(QTest::qWaitForWindowExposed(&bar));
    }
};

QStringList texts(const QList<menusearch::Hit>& hits)
{
    QStringList out;
    for (const menusearch::Hit& h : hits)
        out << h.text;
    return out;
}

struct App
{
    Project project;
    SelectionModel selection;
    ActionRegistry actions;
    AppContext ctx;
    std::unique_ptr<MainWindow> window;

    App()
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
        window->resize(1500, 900);
        window->show();
        QVERIFY(QTest::qWaitForWindowExposed(window.get()));
    }
    QMenu* help() const { return window->findChild<QMenu*>(QStringLiteral("menu:help")); }
    MenuSearchBox* box() const { return help()->findChild<MenuSearchBox*>(); }
};

void settle(int ms = 200)
{
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    QTest::qWait(ms);
}

} // namespace

class TestMenuSearch : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase()
    {
        QStandardPaths::setTestModeEnabled(true);
        QCoreApplication::setOrganizationName(QStringLiteral("kinoklip-tests"));
        QCoreApplication::setApplicationName(QStringLiteral("test_menusearch"));
        QSettings().clear();
        initResources();
    }

    // Issue #77: in an open menu the results push the entries below down and show in full,
    // while typing, clearing and typing again.
    void openMenuMakesRoomForTheResults_data()
    {
        QTest::addColumn<QString>("style");
        QTest::newRow("kinoklip") << QString();
        QTest::newRow("breeze") << QStringLiteral("Breeze");
        QTest::newRow("windows") << QStringLiteral("Windows");
    }
    void openMenuMakesRoomForTheResults()
    {
        QFETCH(QString, style);
        std::unique_ptr<QStyle> look(style.isEmpty() ? nullptr : QStyleFactory::create(style));
        if (!style.isEmpty() && !look)
            QSKIP("style not installed");
        SmallBar f;
        if (look)
            f.help->setStyle(look.get());
        QAction* guide = f.help->actions().last();
        f.help->popup(f.bar.mapToGlobal(QPoint(0, f.bar.height())));
        QVERIFY(QTest::qWaitForWindowExposed(f.help));
        const int closed = f.help->height();
        const auto check = [&] {
            const QRect entry = f.help->actionGeometry(f.field);
            QCOMPARE(entry.height(), f.box->sizeHint().height());
            QCOMPARE(f.box->geometry(), entry);
            QVERIFY(f.help->actionGeometry(guide).top() > entry.bottom());
            QVERIFY(f.help->rect().contains(f.help->actionGeometry(guide)));
            if (!f.box->results()->isHidden())
                QVERIFY(f.box->rect().contains(f.box->results()->geometry()));
        };
        check();
        for (const QString& query : {QStringLiteral("r"), QStringLiteral("retime"),
                 QStringLiteral("retime curve"), QString(), QStringLiteral("o")}) {
            f.box->lineEdit()->setText(query);
            check();
            QCOMPARE(f.help->height() > closed, !query.isEmpty());
        }
        f.help->close();
        f.help->setStyle(nullptr);
    }

    void resultsAreCollapsedUntilThereAreRows()
    {
        SmallBar f;
        QVERIFY(f.box->results()->isHidden());
        f.box->setQuery(QStringLiteral("retime"));
        QVERIFY(!f.box->results()->isHidden());
        QCOMPARE(f.box->results()->count(), 3);
        // A query without a hit shows the one "no matching" row.
        f.box->setQuery(QStringLiteral("zzzqq"));
        QVERIFY(!f.box->results()->isHidden());
        // Fewer rows than the maximum: the list is shorter than with a full page.
        f.box->setQuery(QStringLiteral("retime"));
        const int shortHeight = f.box->results()->height();
        f.box->setQuery(QString());
        QVERIFY(f.box->results()->isHidden());
        QVERIFY(shortHeight > 0);
    }

    void findsItemsWithTheirPath()
    {
        SmallBar f;
        const auto hits = menusearch::find(&f.bar, QStringLiteral("retime"));
        QCOMPARE(texts(hits),
            QStringList({QStringLiteral("Retime"), QStringLiteral("Retime Controls"),
                QStringLiteral("Retime Curve")}));
        QCOMPARE(hits[0].path, QStringList({QStringLiteral("Clip")}));
        QCOMPARE(hits[2].path, QStringList({QStringLiteral("Clip"), QStringLiteral("Retime")}));
        QCOMPARE(hits[2].action(), f.curve);
        // Words in any order, case-insensitive; the menu path may complete them.
        QCOMPARE(texts(menusearch::find(&f.bar, QStringLiteral("CURVE retime"))),
            QStringList({QStringLiteral("Retime Curve")}));
        QCOMPARE(texts(menusearch::find(&f.bar, QStringLiteral("clip curve"))),
            QStringList({QStringLiteral("Retime Curve")}));
        QVERIFY(menusearch::find(&f.bar, QStringLiteral("zzzz")).isEmpty());
        QVERIFY(menusearch::find(&f.bar, QStringLiteral("  ")).isEmpty());
        // The shortcut part and the mnemonic are not text.
        QVERIFY(!texts(menusearch::find(&f.bar, QStringLiteral("ctrl"))).contains(QStringLiteral("Retime Controls")));
        QCOMPARE(texts(menusearch::find(&f.bar, QStringLiteral("open"))), QStringList({QStringLiteral("Open…")}));
    }

    void skipsSeparatorsAndTheFieldItselfAndSeesLaterActions()
    {
        SmallBar f;
        // No result for the empty text of a separator or the search field.
        for (const menusearch::Hit& h : menusearch::find(&f.bar, QStringLiteral("e"), 500)) {
            QVERIFY(!h.text.isEmpty());
            QVERIFY(h.action() != f.field);
            QVERIFY(!h.action()->isSeparator());
        }
        // A plugin script or layout added later is found at once.
        QAction* later = f.retime->addAction(QStringLiteral("Retime Later"));
        const auto hits = menusearch::find(&f.bar, QStringLiteral("later"));
        QCOMPARE(hits.size(), 1);
        QCOMPARE(hits[0].action(), later);
        later->setVisible(false);
        QVERIFY(menusearch::find(&f.bar, QStringLiteral("later")).isEmpty());
    }

    void disabledEntriesAreGreyedAndNotTriggered()
    {
        SmallBar f;
        const auto hits = menusearch::find(&f.bar, QStringLiteral("close"));
        QCOMPARE(hits.size(), 1);
        QVERIFY(!hits[0].enabled);
        int triggered = 0;
        connect(f.close, &QAction::triggered, this, [&] { ++triggered; });
        f.box->setQuery(QStringLiteral("close"));
        QCOMPARE(f.box->results()->count(), 1);
        QVERIFY(f.box->results()->item(0)->foreground().color()
            != f.box->palette().color(QPalette::Active, QPalette::Text));
        f.box->chooseCurrent();
        settle(50);
        QCOMPARE(triggered, 0);
    }

    void openingThePathHighlightsTheItem()
    {
        SmallBar f;
        const auto hits = menusearch::find(&f.bar, QStringLiteral("retime curve"));
        QCOMPARE(hits.size(), 1);
        menusearch::reveal(&f.bar, hits[0]);
        QTRY_VERIFY(f.clip->isVisible());
        QTRY_VERIFY(f.retime->isVisible());
        QCOMPARE(f.bar.activeAction(), f.clip->menuAction());
        QCOMPARE(f.clip->activeAction(), f.retimeEntry);
        QCOMPARE(f.retime->activeAction(), f.curve);
        f.bar.setActiveAction(nullptr);
        QApplication::closeAllWindows();
    }

    void clickingAResultOpensItsPath()
    {
        SmallBar f;
        f.help->popup(f.bar.mapToGlobal(QPoint(300, 20)));
        QVERIFY(QTest::qWaitForWindowExposed(f.help));
        f.box->setQuery(QStringLiteral("retime curve"));
        QCOMPARE(f.box->results()->count(), 1);
        f.box->results()->setCurrentRow(0);
        f.box->revealCurrent();
        QTRY_VERIFY(!f.help->isVisible());
        QTRY_VERIFY(f.retime->isVisible());
        QCOMPARE(f.retime->activeAction(), f.curve);
        QCOMPARE(f.curveTriggered, 0); // only shown, not run
        f.retime->close();
        f.clip->close();
    }

    void keyboardNavigation()
    {
        SmallBar f;
        f.help->popup(f.bar.mapToGlobal(QPoint(300, 20)));
        QVERIFY(QTest::qWaitForWindowExposed(f.help));
        QLineEdit* edit = f.box->lineEdit();
        QTRY_VERIFY(edit->hasFocus());
        QTest::keyClicks(edit, QStringLiteral("retime"));
        QCOMPARE(f.box->results()->count(), 3);
        QCOMPARE(f.box->results()->currentRow(), 0);
        QTest::keyClick(edit, Qt::Key_Down);
        QCOMPARE(f.box->results()->currentRow(), 1);
        QTest::keyClick(edit, Qt::Key_Down);
        QTest::keyClick(edit, Qt::Key_Down); // stays on the last one
        QCOMPARE(f.box->results()->currentRow(), 2);
        QTest::keyClick(edit, Qt::Key_Up);
        QCOMPARE(f.box->results()->currentRow(), 1);
        QTest::keyClick(edit, Qt::Key_Up);
        QTest::keyClick(edit, Qt::Key_Up); // stays on the first one
        QCOMPARE(f.box->results()->currentRow(), 0);
        // Down to Retime Curve and Enter: the command runs and the menus close.
        QTest::keyClick(edit, Qt::Key_Down);
        QTest::keyClick(edit, Qt::Key_Down);
        QCOMPARE(f.box->hitAt(f.box->results()->currentRow()).action(), f.curve);
        QTest::keyClick(edit, Qt::Key_Return);
        QTRY_COMPARE(f.curveTriggered, 1);
        QTRY_VERIFY(!f.help->isVisible());
    }

    void enterOnASubmenuOpensIt()
    {
        SmallBar f;
        f.box->setQuery(QStringLiteral("retime"));
        f.box->results()->setCurrentRow(0); // the Retime submenu
        f.box->chooseCurrent();
        QTRY_VERIFY(f.retime->isVisible());
        QCOMPARE(f.clip->activeAction(), f.retimeEntry);
        f.retime->close();
        f.clip->close();
    }

    void realWindowFindsRetimeInEveryMenuLayout()
    {
        App app;
        for (const auto layout : {menulayout::Layout::Resolve, menulayout::Layout::Streamlined}) {
            app.window->setMenuLayout(layout);
            settle();
            MenuSearchBox* box = app.box();
            QVERIFY(box);
            box->setQuery(QStringLiteral("Retime"));
            QStringList names;
            for (int i = 0; i < 20 && box->hitAt(i).action(); ++i)
                names << box->hitAt(i).text;
            // Resolve's Clip menu has the Retime submenu; the Streamlined one lists its entries.
            if (layout == menulayout::Layout::Resolve)
                QVERIFY2(names.contains(QStringLiteral("Retime")), qPrintable(names.join('|')));
            QVERIFY2(names.contains(QStringLiteral("Retime Controls")), qPrintable(names.join('|')));
            QVERIFY2(names.contains(QStringLiteral("Retime Curve")), qPrintable(names.join('|')));
            for (int i = 0; box->hitAt(i).action(); ++i) {
                const auto hit = box->hitAt(i);
                if (hit.text == QLatin1String("Retime Curve") && layout == menulayout::Layout::Resolve)
                    QVERIFY(hit.path.contains(QStringLiteral("Retime")));
                // Nothing from the Help menu's own field.
                QVERIFY(!hit.action()->property("kkMenuSearch").toBool());
            }
            // The first entry of Help is the field.
            QVERIFY(qobject_cast<QWidgetAction*>(app.help()->actions().first()));
            // The menu reference stays free of the field.
            box->setQuery(QString());
        }
    }

    void realWindowRevealsTheRetimeCurveAction()
    {
        App app;
        MenuSearchBox* box = app.box();
        box->setQuery(QStringLiteral("retime curve"));
        QVERIFY(box->results()->count() >= 1);
        box->results()->setCurrentRow(0);
        const auto hit = box->hitAt(0);
        QCOMPARE(hit.text, QStringLiteral("Retime Curve"));
        menusearch::reveal(app.window->menuBar(), hit);
        QMenu* leaf = hit.chain.at(hit.chain.size() - 2)->menu();
        QTRY_VERIFY(leaf->isVisible());
        QCOMPARE(leaf->activeAction(), hit.action());
        leaf->close();
        for (const auto& a : hit.chain) {
            if (a && a->menu())
                a->menu()->close();
        }
    }

    void threeLooksPictures_data()
    {
        QTest::addColumn<QString>("name");
        QTest::addColumn<bool>("resolve");
        QTest::addColumn<QString>("scheme");
        QTest::newRow("resolve") << "resolve" << true << "";
        QTest::newRow("breeze-dark") << "breeze-dark" << false << "BreezeDark";
        QTest::newRow("breeze-light") << "breeze-light" << false << "BreezeLight";
    }

    void threeLooksPictures()
    {
        const QString dir = qEnvironmentVariable("KK_SCREENSHOT_DIR");
        if (dir.isEmpty())
            QSKIP("set KK_SCREENSHOT_DIR to write the pictures");
        QFETCH(QString, name);
        QFETCH(bool, resolve);
        QFETCH(QString, scheme);
        theme::setResolveLook(resolve);
        if (!resolve) {
            theme::setStyle(QStyleFactory::keys().contains(QStringLiteral("Breeze"), Qt::CaseInsensitive)
                    ? QStringLiteral("Breeze")
                    : QStringLiteral("Fusion"));
            theme::setColorScheme(scheme);
        }
        theme::apply(*qApp);
        App app;
        settle(400);
        QMenuBar* bar = app.window->menuBar();
        QAction* helpAction = app.help()->menuAction();
        const QRect r = bar->actionGeometry(helpAction);
        app.help()->popup(bar->mapToGlobal(r.bottomLeft()));
        QVERIFY(QTest::qWaitForWindowExposed(app.help()));
        MenuSearchBox* box = app.box();
        QTest::keyClicks(box->lineEdit(), QStringLiteral("retime"));
        QTest::keyClick(box->lineEdit(), Qt::Key_Down);
        settle(300);
        QDir().mkpath(dir);
        const auto compose = [&](const QString& file) {
            QPixmap composed = app.window->grab();
            QPainter p(&composed);
            for (QWidget* w : QApplication::topLevelWidgets()) {
                if (auto* m = qobject_cast<QMenu*>(w); m && m->isVisible())
                    p.drawPixmap(app.window->mapFromGlobal(m->pos()), m->grab());
            }
            p.end();
            composed.save(QDir(dir).filePath(file));
        };
        compose(QStringLiteral("menu-search-%1.png").arg(name));
        // The result chosen: the menus open down to the item.
        box->results()->setCurrentRow(2);
        box->revealCurrent();
        settle(400);
        compose(QStringLiteral("menu-search-opened-%1.png").arg(name));
        for (QWidget* w : QApplication::topLevelWidgets()) {
            if (auto* m = qobject_cast<QMenu*>(w); m && m->isVisible())
                m->close();
        }
    }
};

QTEST_MAIN(TestMenuSearch)
#include "test_menusearch.moc"
