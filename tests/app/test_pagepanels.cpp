// SPDX-License-Identifier: GPL-3.0-or-later
// Page panel layout (docs/behavior-spec.md section 156, issue #17): toggling a panel never makes a
// page wider than its window, hiding a panel gives its width to the neighbours, showing it
// restores its width, and dragging a splitter handle afterwards still resizes the panels.
#include "app/MainWindow.h"
#include "app/pages/AudioPage.h"
#include "app/pages/EditPage.h"
#include "ui/effects/EffectsLibraryPanel.h"
#include "ui/timeline/TimelinePanel.h"
#include "ui/viewer/ViewerPanel.h"
#include "core/Project.h"
#include "core/SelectionModel.h"
#include "ui/common/ActionRegistry.h"
#include "ui/common/AppContext.h"
#include "ui/common/Page.h"
#include "ui/common/StandardActions.h"

#include <QAction>
#include <QApplication>
#include <QMouseEvent>
#include <QSettings>
#include <QSplitter>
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
        ctx.project = &project;
        ctx.selection = &selection;
        ctx.actions = &actions;
        MainWindowOptions options;
        options.autosave = false;
        window = std::make_unique<MainWindow>(ctx, options);
    }

    bool showPage(const char* action, int width)
    {
        window->resize(width, 1000);
        window->show();
        if (!QTest::qWaitForWindowExposed(window.get()))
            return false;
        actions.action(QLatin1String(action))->trigger();
        QCoreApplication::processEvents();
        return true;
    }
};

void drag(QWidget* w, QPoint from, QPoint to)
{
    auto send = [w](QEvent::Type type, QPoint p, Qt::MouseButton button, Qt::MouseButtons buttons) {
        QMouseEvent e(
            type, QPointF(p), w->mapToGlobal(QPointF(p)), button, buttons, Qt::NoModifier);
        QApplication::sendEvent(w, &e);
    };
    send(QEvent::MouseButtonPress, from, Qt::LeftButton, Qt::LeftButton);
    for (int i = 1; i <= 5; ++i)
        send(QEvent::MouseMove, from + (to - from) * i / 5, Qt::NoButton, Qt::LeftButton);
    send(QEvent::MouseButtonRelease, to, Qt::LeftButton, Qt::NoButton);
}

/// Empty when the page fits its window and every visible child of every splitter lies inside it.
QString problems(Page* page, QWidget* window)
{
    QString out;
    if (page->width() > window->width())
        out += QStringLiteral("page %1 wider than window %2; ").arg(page->width()).arg(window->width());
    if (page->minimumSizeHint().width() > window->width())
        out += QStringLiteral("page min width %1 > window %2; ")
                   .arg(page->minimumSizeHint().width())
                   .arg(window->width());
    for (QSplitter* s : page->findChildren<QSplitter*>()) {
        if (!s->isVisible())
            continue;
        int used = 0;
        for (int i = 0; i < s->count(); ++i)
            if (!s->widget(i)->isHidden())
                used += s->orientation() == Qt::Horizontal ? s->widget(i)->width()
                                                           : s->widget(i)->height();
        const int total = s->orientation() == Qt::Horizontal ? s->width() : s->height();
        if (used > total)
            out += QStringLiteral("splitter(%1 kids, %2 min) children %3 > %4; ")
                       .arg(s->count())
                       .arg(s->minimumSizeHint().width())
                       .arg(used)
                       .arg(total);
    }
    return out;
}

QSplitter* outerSplitter(Page* page)
{
    for (QSplitter* s : page->findChildren<QSplitter*>())
        if (s->orientation() == Qt::Horizontal && s->count() == 3 && s->widget(1)->findChild<QSplitter*>())
            return s;
    return nullptr;
}

} // namespace

class TestPagePanels : public QObject
{
    Q_OBJECT
private slots:
    void audioPageToggleKeepsLayoutInsideWindow()
    {
        Fixture f;
        QVERIFY(f.showPage("view.page_audio", 1800));
        AudioPage* page = f.window->audioPage();
        QCOMPARE(problems(page, f.window.get()), QString());
        for (PanelId id : {PanelId::Effects, PanelId::Inspector, PanelId::Mixer}) {
            for (int round = 0; round < 2; ++round) {
                const bool was = page->isPanelVisible(id);
                page->setPanelVisible(id, !was);
                QCoreApplication::processEvents();
                QCOMPARE(problems(page, f.window.get()), QString());
                page->setPanelVisible(id, was);
                QCoreApplication::processEvents();
                QCOMPARE(problems(page, f.window.get()), QString());
            }
        }
        page->setPanelVisible(PanelId::Effects, true);
        page->setPanelVisible(PanelId::Inspector, true);
        QCoreApplication::processEvents();
        QCOMPARE(problems(page, f.window.get()), QString());
    }

    void everyPageFitsAHDWindowWithAllPanelsShown()
    {
        const char* pages[] = {"view.page_media", "view.page_cut", "view.page_edit",
            "view.page_compositing", "view.page_color", "view.page_audio", "view.page_deliver"};
        QStringList failures;
        for (const char* pageAction : pages) {
            Fixture f;
            if (!f.showPage(pageAction, 1600))
                QFAIL("window not exposed");
            for (Page* p : f.window->findChildren<Page*>()) {
                if (!p->isVisible())
                    continue;
                for (PanelId id : kAllPanels)
                    if (p->hasPanel(id) && !p->isPanelVisible(id))
                        p->setPanelVisible(id, true);
                QCoreApplication::processEvents();
                const QString issue = problems(p, f.window.get());
                if (!issue.isEmpty())
                    failures << QStringLiteral("%1: %2").arg(QLatin1String(pageAction), issue);
            }
        }
        QVERIFY2(failures.isEmpty(), qPrintable(failures.join(QLatin1Char('\n'))));
    }

    void audioPageHandlesDragAfterToggle()
    {
        Fixture f;
        QVERIFY(f.showPage("view.page_audio", 1800));
        AudioPage* page = f.window->audioPage();
        page->setPanelVisible(PanelId::Effects, true);
        page->setPanelVisible(PanelId::Inspector, true);
        QCoreApplication::processEvents();
        for (QSplitter* s : page->findChildren<QSplitter*>()) {
            if (!s->isVisible() || s->orientation() != Qt::Horizontal)
                continue;
            for (int h = 1; h < s->count(); ++h) {
                if (s->widget(h - 1)->isHidden() || s->widget(h)->isHidden())
                    continue;
                QSplitterHandle* handle = s->handle(h);
                const int before = s->widget(h - 1)->width();
                const int dx = s->widget(h)->width() > before ? 25 : -25;
                const QPoint c = handle->rect().center();
                drag(handle, c, c + QPoint(dx, 0));
                QCoreApplication::processEvents();
                QVERIFY2(s->widget(h - 1)->width() != before,
                    qPrintable(QStringLiteral("handle %1 of a %2-panel splitter did not move")
                                   .arg(h)
                                   .arg(s->count())));
                QCOMPARE(problems(page, f.window.get()), QString());
            }
        }
    }

    void panelWidthIsRestoredAndFreedWidthGoesToNeighbours()
    {
        Fixture f;
        QVERIFY(f.showPage("view.page_audio", 1800));
        AudioPage* page = f.window->audioPage();
        page->setPanelVisible(PanelId::Inspector, true);
        QCoreApplication::processEvents();
        QSplitter* outer = outerSplitter(page);
        QVERIFY(outer);
        const int centreShown = outer->widget(1)->width();
        const int inspectorShown = outer->widget(2)->width();
        const QPoint c = outer->handle(2)->rect().center();
        drag(outer->handle(2), c, c + QPoint(-60, 0));
        QCoreApplication::processEvents();
        const int resized = outer->widget(2)->width();
        QVERIFY(resized > inspectorShown + 30);
        page->setPanelVisible(PanelId::Inspector, false);
        QCoreApplication::processEvents();
        QVERIFY(outer->widget(1)->width() > centreShown);
        page->setPanelVisible(PanelId::Inspector, true);
        QCoreApplication::processEvents();
        QVERIFY(qAbs(outer->widget(2)->width() - resized) <= 2);
    }

    // Spec 246: Media Pool closed + Effects open: the library takes the whole left side, beside
    // the viewers and the timeline (like Resolve); with the Media Pool open it is in the upper left.
    void effectsLibraryFillsTheLeftSideWithoutTheMediaPool()
    {
        Fixture f;
        QVERIFY(f.showPage("view.page_edit", 1920));
        EditPage* page = f.window->editPage();
        QWidget* fx = page->effectsPanel();
        auto top = [&](QWidget* w) { return w->mapTo(page, QPoint(0, 0)).y(); };
        auto left = [&](QWidget* w) { return w->mapTo(page, QPoint(0, 0)).x(); };

        page->setPanelVisible(PanelId::MediaPool, true);
        page->setPanelVisible(PanelId::Effects, true);
        QCoreApplication::processEvents();
        QVERIFY(!page->effectsFullHeight());
        const int shared = fx->height();
        QVERIFY(shared < page->height() * 3 / 4); // shares the upper left with the Media Pool
        QVERIFY(top(page->timeline()) > top(fx) + fx->height() - 4); // the timeline is below it
        QCOMPARE(problems(page, f.window.get()), QString());

        page->setPanelVisible(PanelId::MediaPool, false);
        QCoreApplication::processEvents();
        QVERIFY(page->effectsFullHeight());
        QVERIFY(fx->isVisible());
        QVERIFY(top(fx) <= 1);
        QVERIFY(qAbs(fx->height() - page->height()) <= 1); // the whole height of the page
        QVERIFY(fx->width() > 200);
        QVERIFY(left(page->timeline()) >= left(fx) + fx->width()); // timeline beside it
        QVERIFY(left(page->timelineViewer()) >= left(fx) + fx->width()); // and the viewers
        QVERIFY(top(page->timeline()) + page->timeline()->height() >= page->height() - 2);
        QCOMPARE(problems(page, f.window.get()), QString());

        // Hiding it frees the column; showing the Media Pool again puts it back in the upper left.
        page->setPanelVisible(PanelId::Effects, false);
        QCoreApplication::processEvents();
        QVERIFY(!fx->isVisible());
        QCOMPARE(left(page->timeline()), 0);
        page->setPanelVisible(PanelId::Effects, true);
        QCoreApplication::processEvents();
        QVERIFY(page->effectsFullHeight());
        page->setPanelVisible(PanelId::MediaPool, true);
        QCoreApplication::processEvents();
        QVERIFY(!page->effectsFullHeight());
        QVERIFY(fx->isVisible());
        QVERIFY(fx->height() < page->height() * 3 / 4); // upper left again, not full height
        QCOMPARE(problems(page, f.window.get()), QString());
    }

    // Issue 55: the option puts the whole left column (Media Pool above Effects) beside the viewers
    // and the timeline for the full height of the page; off again, it is above the timeline.
    void leftColumnCanTakeTheFullHeight()
    {
        Fixture f;
        QVERIFY(f.showPage("view.page_edit", 1920));
        EditPage* page = f.window->editPage();
        QWidget* fx = page->effectsPanel();
        QWidget* pool = fx->parentWidget() ? page->findChild<QWidget*>(QStringLiteral("MediaPoolPanel")) : nullptr;
        auto top = [&](QWidget* w) { return w->mapTo(page, QPoint(0, 0)).y(); };
        auto left = [&](QWidget* w) { return w->mapTo(page, QPoint(0, 0)).x(); };
        page->setPanelVisible(PanelId::MediaPool, true);
        page->setPanelVisible(PanelId::Effects, true);
        QCoreApplication::processEvents();
        QVERIFY(!page->leftColumnFullHeight());
        QWidget* column = fx->parentWidget();
        QVERIFY(top(page->timeline()) > top(fx));
        QVERIFY(left(page->timeline()) < 10); // the timeline starts at the page's left edge

        page->setLeftColumnFullHeight(true);
        QCoreApplication::processEvents();
        QVERIFY(page->leftColumnFullHeight());
        QVERIFY(fx->isVisible());
        QVERIFY(!page->effectsFullHeight()); // the library is in the column, not alone
        QVERIFY(top(column) <= 1);
        QVERIFY(qAbs(column->height() - page->height()) <= 1);
        QVERIFY(left(page->timeline()) >= left(column) + column->width());
        QVERIFY(left(page->timelineViewer()) >= left(column) + column->width());
        QVERIFY(fx->height() < column->height()); // Media Pool and Effects share the column
        QVERIFY(top(fx) > column->mapTo(page, QPoint(0, 0)).y() + 50);
        QCOMPARE(problems(page, f.window.get()), QString());
        Q_UNUSED(pool);

        // Saved with the layout.
        QSettings settings(QStringLiteral("kk-test"), QStringLiteral("fullheight"));
        settings.clear();
        page->saveLayout(settings);
        QVERIFY(settings.value(QStringLiteral("leftColumnFullHeight")).toBool());

        page->setLeftColumnFullHeight(false);
        QCoreApplication::processEvents();
        QVERIFY(!page->leftColumnFullHeight());
        QVERIFY(left(page->timeline()) < 10);
        QVERIFY(top(page->timeline()) > top(fx));
        QCOMPARE(problems(page, f.window.get()), QString());
        settings.clear();
    }
};

QTEST_MAIN(TestPagePanels)
#include "test_pagepanels.moc"
