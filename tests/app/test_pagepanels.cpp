// SPDX-License-Identifier: GPL-3.0-or-later
// Page panel layout (docs/behavior-spec.md section 156, issue #17): toggling a panel never makes a
// page wider than its window, hiding a panel gives its width to the neighbours, showing it
// restores its width, and dragging a splitter handle afterwards still resizes the panels.
#include "app/MainWindow.h"
#include "app/pages/AudioPage.h"
#include "app/pages/EditPage.h"
#include "ui/editindex/EditIndexPanel.h"
#include "ui/effects/EffectsLibraryPanel.h"
#include "ui/inspector/InspectorPanel.h"
#include "ui/mediapool/MediaPoolPanel.h"
#include "ui/timeline/TimelinePanel.h"
#include "ui/viewer/ViewerPanel.h"
#include "core/Project.h"
#include "core/SelectionModel.h"
#include "ui/common/ActionRegistry.h"
#include "ui/common/AppContext.h"
#include "ui/common/Page.h"
#include "ui/common/PanelFrame.h"
#include "ui/common/StandardActions.h"

#include <QAction>
#include <QApplication>
#include <QLineEdit>
#include <QMenu>
#include <QMouseEvent>
#include <QToolButton>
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

    // Spec 262 (issue 69): where the left panels sit depends on the full-height toggle only, never
    // on whether the Media Pool is open. Off (the default): above the timeline, even with the
    // Media Pool closed and Effects alone.
    void effectsAloneSitsAboveTheTimelineWhenTheToggleIsOff()
    {
        Fixture f;
        QVERIFY(f.showPage("view.page_edit", 1920));
        EditPage* page = f.window->editPage();
        QWidget* fx = page->effectsPanel();
        auto top = [&](QWidget* w) { return w->mapTo(page, QPoint(0, 0)).y(); };
        auto left = [&](QWidget* w) { return w->mapTo(page, QPoint(0, 0)).x(); };
        QVERIFY(!page->leftColumnFullHeight());

        page->setPanelVisible(PanelId::MediaPool, false);
        page->setPanelVisible(PanelId::Effects, true);
        QCoreApplication::processEvents();
        QVERIFY(fx->isVisible());
        QVERIFY(fx->height() < page->height() * 3 / 4); // not the whole height
        QVERIFY(top(page->timeline()) >= top(fx) + fx->height() - 4); // the timeline is below it
        QVERIFY(left(page->timeline()) < 10); // and starts at the page's left edge
        QCOMPARE(problems(page, f.window.get()), QString());

        // Edit Index opens beside Effects, above the timeline.
        page->setPanelVisible(PanelId::EditIndex, true);
        QCoreApplication::processEvents();
        QVERIFY(page->editIndex()->isVisible());
        QVERIFY(top(page->timeline()) >= top(page->editIndex()) + page->editIndex()->height() - 4);
        QVERIFY(left(page->timeline()) < 10);
        QCOMPARE(problems(page, f.window.get()), QString());

        // Opening the Media Pool changes nothing about the placement.
        const int before = fx->height();
        page->setPanelVisible(PanelId::MediaPool, true);
        QCoreApplication::processEvents();
        QVERIFY(left(page->timeline()) < 10);
        QVERIFY(top(page->timeline()) >= top(fx) + fx->height() - 4);
        Q_UNUSED(before);
        QCOMPARE(problems(page, f.window.get()), QString());
    }

    // On: Effects alone (Media Pool closed) takes the full height with the viewers and the timeline
    // beside it, and Edit Index opens inside that column, not beside it.
    void effectsAloneTakesTheFullHeightWhenTheToggleIsOn()
    {
        Fixture f;
        QVERIFY(f.showPage("view.page_edit", 1920));
        EditPage* page = f.window->editPage();
        QWidget* fx = page->effectsPanel();
        auto top = [&](QWidget* w) { return w->mapTo(page, QPoint(0, 0)).y(); };
        auto left = [&](QWidget* w) { return w->mapTo(page, QPoint(0, 0)).x(); };
        page->setPanelVisible(PanelId::MediaPool, false);
        page->setPanelVisible(PanelId::Effects, true);
        page->setLeftColumnFullHeight(true);
        QCoreApplication::processEvents();
        QWidget* column = fx->parentWidget();
        QVERIFY(fx->isVisible());
        QVERIFY(top(column) <= 1);
        QVERIFY(qAbs(column->height() - page->height()) <= 1);
        QVERIFY(qAbs(fx->height() - page->height()) <= 1); // alone in the column
        QVERIFY(left(page->timeline()) >= left(column) + column->width());
        QVERIFY(left(page->timelineViewer()) >= left(column) + column->width());
        QCOMPARE(problems(page, f.window.get()), QString());

        // Edit Index and Keyframes open inside the column, which keeps the full height.
        page->setPanelVisible(PanelId::EditIndex, true);
        QCoreApplication::processEvents();
        QCOMPARE(page->editIndex()->parentWidget(), column);
        QVERIFY(page->editIndex()->isVisible());
        QVERIFY(top(page->editIndex()) >= top(fx) + fx->height() - 4 || top(fx) >= top(page->editIndex()) + page->editIndex()->height() - 4);
        QVERIFY(qAbs(column->height() - page->height()) <= 1);
        QVERIFY(left(page->timeline()) >= left(column) + column->width());
        QCOMPARE(problems(page, f.window.get()), QString());

        // Opening the Media Pool puts it into the same column.
        page->setPanelVisible(PanelId::MediaPool, true);
        QCoreApplication::processEvents();
        QVERIFY(page->leftColumnFullHeight());
        QVERIFY(qAbs(column->height() - page->height()) <= 1);
        QCOMPARE(problems(page, f.window.get()), QString());

        // Everything closed: the column frees its space; open again, it is full height again.
        page->setPanelVisible(PanelId::MediaPool, false);
        page->setPanelVisible(PanelId::Effects, false);
        page->setPanelVisible(PanelId::EditIndex, false);
        QCoreApplication::processEvents();
        QVERIFY(left(page->timeline()) < 10);
        page->setPanelVisible(PanelId::Effects, true);
        QCoreApplication::processEvents();
        QVERIFY(qAbs(fx->height() - page->height()) <= 1);
        QVERIFY(left(page->timeline()) > 100);
    }

    // The toolbar button left of the Media Pool button is the toggle: it is checked with the
    // state, switching it moves the column, and the Effects options menu entry follows.
    void toggleButtonDrivesTheColumn()
    {
        Fixture f;
        QVERIFY(f.showPage("view.page_edit", 1920));
        EditPage* page = f.window->editPage();
        QAction* toggle = f.window->context().actions->action(QStringLiteral("view.left_column_full_height"));
        QVERIFY(toggle);
        QVERIFY(toggle->isCheckable());
        QVERIFY(!toggle->isChecked());
        page->setPanelVisible(PanelId::Effects, true);
        toggle->trigger();
        QCoreApplication::processEvents();
        QVERIFY(page->leftColumnFullHeight());
        QVERIFY(toggle->isChecked());
        QVERIFY(page->effectsPanel()->fullHeightAction()->isChecked());
        page->effectsPanel()->fullHeightAction()->trigger();
        QCoreApplication::processEvents();
        QVERIFY(!page->leftColumnFullHeight());
        QVERIFY(!toggle->isChecked());
        // Reset UI Layout turns it off.
        toggle->trigger();
        QVERIFY(page->leftColumnFullHeight());
        page->resetLayout();
        QVERIFY(!page->leftColumnFullHeight());
    }

    // ---- Spec 267: panel switching through the title (issue 40) ----

    // The title's menu lists the panels of the slot; a pick shows the chosen one in the place of
    // the old one and closes the old one, and the interface bar toggles follow.
    void titleDropDownSwitchesThePanelInPlace()
    {
        Fixture f;
        QVERIFY(f.showPage("view.page_edit", 1920));
        EditPage* page = f.window->editPage();
        page->setPanelVisible(PanelId::MediaPool, true);
        page->setPanelVisible(PanelId::Effects, false);
        QCoreApplication::processEvents();
        PanelFrame* pool = page->mediaPool();
        QVERIFY(pool->hasTitleSwitcher());
        QVERIFY(pool->titleSwitchButton());
        QMenu* menu = pool->openTitleMenu();
        QVERIFY(menu);
        QStringList names;
        for (QAction* a : menu->actions())
            names << a->text();
        QVERIFY2(names.contains(QStringLiteral("Effects")) && names.contains(QStringLiteral("Edit Index")),
            qPrintable(names.join(',')));
        QAction* current = menu->findChild<QAction*>(QStringLiteral("Switch_mediaPool"));
        QVERIFY(current && current->isChecked());
        const int top = page->mediaPool()->mapTo(page, QPoint()).y();
        const int height = page->mediaPool()->height();
        menu->findChild<QAction*>(QStringLiteral("Switch_effects"))->trigger();
        QCoreApplication::processEvents();
        QVERIFY(page->isPanelVisible(PanelId::Effects));
        QVERIFY(!page->isPanelVisible(PanelId::MediaPool));
        QCOMPARE(page->effectsPanel()->mapTo(page, QPoint()).y(), top);
        QVERIFY(qAbs(page->effectsPanel()->height() - height) <= 2);
        // The toolbar toggles agree with the page.
        QVERIFY(f.actions.action(QStringLiteral("view.toggle_effects"))->isChecked());
        QVERIFY(!f.actions.action(QStringLiteral("view.toggle_media_pool"))->isChecked());
        // And back, through Effects' own title; the toolbar toggle is the other way in.
        page->effectsPanel()->openTitleMenu()->findChild<QAction*>(QStringLiteral("Switch_mediaPool"))->trigger();
        QCoreApplication::processEvents();
        QVERIFY(page->isPanelVisible(PanelId::MediaPool) && !page->isPanelVisible(PanelId::Effects));
        QVERIFY(f.actions.action(QStringLiteral("view.toggle_media_pool"))->isChecked());
        f.actions.action(QStringLiteral("view.toggle_edit_index"))->trigger(); // still works
        QCoreApplication::processEvents();
        QVERIFY(page->isPanelVisible(PanelId::EditIndex));
        // The right column has its own group.
        page->setPanelVisible(PanelId::Inspector, true);
        QVERIFY(page->inspector()->openTitleMenu()->findChild<QAction*>(QStringLiteral("Switch_metadata")));
        QVERIFY(page->switchPanel(PanelId::Inspector, PanelId::Metadata));
        QVERIFY(page->isPanelVisible(PanelId::Metadata) && !page->isPanelVisible(PanelId::Inspector));
        QVERIFY(!page->switchPanel(PanelId::Metadata, PanelId::MediaPool)); // other column
    }

    // With the other panel already open the two trade places and the old one closes.
    void switchingToAnOpenPanelTakesItsSlot()
    {
        Fixture f;
        QVERIFY(f.showPage("view.page_edit", 1920));
        EditPage* page = f.window->editPage();
        page->setPanelVisible(PanelId::MediaPool, true);
        page->setPanelVisible(PanelId::EditIndex, true);
        QCoreApplication::processEvents();
        QVERIFY(page->mediaPool()->y() < page->editIndex()->mapTo(page->mediaPool()->parentWidget(), QPoint()).y());
        QVERIFY(page->switchPanel(PanelId::MediaPool, PanelId::EditIndex));
        QCoreApplication::processEvents();
        QVERIFY(page->isPanelVisible(PanelId::EditIndex) && !page->isPanelVisible(PanelId::MediaPool));
        QCOMPARE(page->columnOrder(true).first(), QStringLiteral("editIndex"));
    }

    // Which panel is in each slot is saved with the layout and restored; Reset UI Layout undoes it.
    void switchedPanelsAreSavedWithTheLayout()
    {
        QSettings settings(QStringLiteral("kk-test"), QStringLiteral("slots267"));
        settings.clear();
        {
            Fixture f;
            QVERIFY(f.showPage("view.page_edit", 1920));
            EditPage* page = f.window->editPage();
            page->setPanelVisible(PanelId::MediaPool, true);
            QVERIFY(page->switchPanel(PanelId::MediaPool, PanelId::Effects));
            QVERIFY(page->switchPanel(PanelId::Effects, PanelId::EditIndex));
            page->saveLayout(settings);
            QCOMPARE(page->columnOrder(true).first(), QStringLiteral("editIndex"));
        }
        QVERIFY(settings.value(QStringLiteral("slots/left")).toStringList().first()
            == QStringLiteral("editIndex"));
        {
            Fixture f;
            QVERIFY(f.showPage("view.page_edit", 1920));
            EditPage* page = f.window->editPage();
            QCOMPARE(page->columnOrder(true).first(), QStringLiteral("mediaPool"));
            page->restoreLayout(settings);
            QCOMPARE(page->columnOrder(true).first(), QStringLiteral("editIndex"));
            QVERIFY(page->isPanelVisible(PanelId::EditIndex));
            QVERIFY(!page->isPanelVisible(PanelId::MediaPool));
            page->resetLayout();
            QCOMPARE(page->columnOrder(true).first(), QStringLiteral("mediaPool"));
        }
        settings.clear();
    }

    // Compact headers: the Media Pool's toolbar row moves into the title bar when the panel is wide
    // enough for both; every control stays visible, inside the panel and at least its minimum
    // size, and turning it off puts the row back. A narrower panel keeps its two rows.
    void compactHeadersKeepEveryControlReachable()
    {
        Fixture f;
        QVERIFY(f.showPage("view.page_edit", 3000));
        EditPage* page = f.window->editPage();
        page->setPanelVisible(PanelId::MediaPool, true);
        PanelFrame* pool = page->mediaPool();
        const bool before = PanelFrame::compactHeaders();
        PanelFrame::setCompactHeaders(false, false);
        QCoreApplication::processEvents();
        auto controls = [&] {
            QList<QWidget*> out;
            for (QWidget* w : pool->findChildren<QWidget*>())
                if ((qobject_cast<QToolButton*>(w) || qobject_cast<QLineEdit*>(w)) && w->isVisibleTo(pool)
                    && w->width() > 0)
                    out << w;
            return out;
        };
        const int bodyOff = pool->contentWidget()->mapTo(pool, QPoint()).y();
        const int controlsOff = int(controls().size());
        QVERIFY(controlsOff > 0);
        QVERIFY(!pool->headerMerged());
        PanelFrame::setCompactHeaders(true, false);
        QCoreApplication::processEvents();
        if (!pool->headerMerged()) { // a look without a separate toolbar row has nothing to merge
            PanelFrame::setCompactHeaders(before, false);
            QSKIP("no toolbar row in this look");
        }
        QVERIFY(pool->contentWidget()->mapTo(pool, QPoint()).y() < bodyOff);
        QCOMPARE(int(controls().size()), controlsOff);
        for (QWidget* w : controls()) {
            const QRect r(w->mapTo(pool, QPoint()), w->size());
            QVERIFY2(pool->rect().contains(r), qPrintable(w->objectName() + w->metaObject()->className()));
            QVERIFY2(w->width() >= std::min(w->minimumSizeHint().width(), 16), qPrintable(w->objectName()));
        }
        QVERIFY(pool->hasTitleSwitcher() && pool->titleSwitchButton()->isVisibleTo(pool));
        // Narrow again: too little room for both, the two rows come back at once.
        f.window->resize(1100, 1000);
        QCoreApplication::processEvents();
        page->setLeftColumnFullHeight(false);
        QList<int> sizes = page->findChild<QSplitter*>()->sizes();
        Q_UNUSED(sizes);
        pool->resize(260, pool->height());
        QCoreApplication::processEvents();
        if (pool->width() < 400) {
            QVERIFY(!pool->headerMerged());
            QCOMPARE(int(controls().size()), controlsOff);
        }
        PanelFrame::setCompactHeaders(false, false);
        f.window->resize(3000, 1000);
        QCoreApplication::processEvents();
        QVERIFY(!pool->headerMerged());
        PanelFrame::setCompactHeaders(before, false);
    }

    // The state is saved with the layout and restored.
    void toggleIsSavedWithTheLayout()
    {
        QSettings settings(QStringLiteral("kk-test"), QStringLiteral("fullheight2"));
        settings.clear();
        {
            Fixture f;
            QVERIFY(f.showPage("view.page_edit", 1920));
            EditPage* page = f.window->editPage();
            page->setLeftColumnFullHeight(true);
            page->saveLayout(settings);
        }
        QVERIFY(settings.value(QStringLiteral("leftColumnFullHeight")).toBool());
        {
            Fixture f;
            QVERIFY(f.showPage("view.page_edit", 1920));
            EditPage* page = f.window->editPage();
            QVERIFY(!page->leftColumnFullHeight());
            page->restoreLayout(settings);
            QVERIFY(page->leftColumnFullHeight());
        }
        settings.clear();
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
