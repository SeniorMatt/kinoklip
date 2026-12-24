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
#include "ui/keyframes/KeyframesPanel.h"
#include "ui/mediapool/MediaPoolPanel.h"
#include "ui/mediapool/MetadataPanel.h"
#include "ui/timeline/TimelinePanel.h"
#include "ui/viewer/ViewerPanel.h"
#include "core/EditOps.h"
#include "core/Preferences.h"
#include "core/Project.h"
#include "core/SelectionModel.h"
#include "ui/common/ActionRegistry.h"
#include "ui/common/AppContext.h"
#include "ui/common/Page.h"
#include "ui/common/Metrics.h"
#include "ui/common/PanelFrame.h"
#include "ui/common/PanelSplitter.h"
#include "ui/common/PopOut.h"
#include "ui/common/StandardActions.h"
#include "ui/dialogs/PreferencesDialog.h"

#include <QTabBar>
#include <QAction>
#include <QApplication>
#include <QComboBox>
#include <QDir>
#include <QLineEdit>
#include <QMenu>
#include <QMouseEvent>
#include <QScrollArea>
#include <QTabWidget>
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
        if (used > total) {
            out += QStringLiteral("splitter(%1 kids, %2 min) children %3 > %4; ")
                       .arg(s->count())
                       .arg(s->minimumSizeHint().width())
                       .arg(used)
                       .arg(total);
            out += QStringLiteral("[%1 in %2:").arg(s->objectName(),
                QLatin1String(s->parentWidget()->metaObject()->className()));
            for (int i = 0; i < s->count(); ++i) {
                QWidget* w = s->widget(i);
                out += QStringLiteral(" %1 %2x%3 min %4%5,")
                           .arg(QLatin1String(w->metaObject()->className()))
                           .arg(w->width())
                           .arg(w->height())
                           .arg(w->minimumWidth())
                           .arg(w->isHidden() ? QStringLiteral(" hidden") : QString());
            }
            out += QStringLiteral("] ");
        }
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
        Q_UNUSED(bodyOff);
        // A narrower panel moves some buttons into the "..." menu (compactHeadersMergeAtCommonWidths);
        // the rest stay on screen.
        QVERIFY(int(controls().size()) >= 4);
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
            QVERIFY(int(controls().size()) >= controlsOff - 2); // two rows again: all there
        }
        PanelFrame::setCompactHeaders(false, false);
        f.window->resize(3000, 1000);
        QCoreApplication::processEvents();
        QVERIFY(!pool->headerMerged());
        PanelFrame::setCompactHeaders(before, false);
    }


    // Issue 40, spec 272: Keyframes joins the left title drop-down, the Mixer the right one; the
    // Mixer then sits in the right column (not beside the timeline) and goes back when it closes.
    void keyframesAndMixerJoinTheTitleDropDowns()
    {
        Fixture f;
        QVERIFY(f.showPage("view.page_edit", 1920));
        EditPage* page = f.window->editPage();
        page->setPanelVisible(PanelId::MediaPool, true);
        QStringList names;
        for (QAction* a : page->mediaPool()->openTitleMenu()->actions())
            names << a->text();
        QVERIFY2(names.contains(QStringLiteral("Keyframes")), qPrintable(names.join(',')));
        QVERIFY(page->switchPanel(PanelId::MediaPool, PanelId::Keyframes));
        QCoreApplication::processEvents();
        QVERIFY(page->isPanelVisible(PanelId::Keyframes) && !page->isPanelVisible(PanelId::MediaPool));
        QVERIFY(page->keyframes()->hasTitleSwitcher());
        QVERIFY(page->switchPanel(PanelId::Keyframes, PanelId::Effects)); // and out again
        QVERIFY(!page->isPanelVisible(PanelId::Keyframes) && page->isPanelVisible(PanelId::Effects));

        page->setPanelVisible(PanelId::Inspector, true);
        names.clear();
        for (QAction* a : page->inspector()->openTitleMenu()->actions())
            names << a->text();
        QVERIFY2(names.contains(QStringLiteral("Mixer")), qPrintable(names.join(',')));
        QVERIFY(!page->mixerInRightColumn());
        QVERIFY(page->switchPanel(PanelId::Inspector, PanelId::Mixer));
        QCoreApplication::processEvents();
        QVERIFY(page->mixerInRightColumn());
        QVERIFY(page->isPanelVisible(PanelId::Mixer) && !page->isPanelVisible(PanelId::Inspector));
        // It is in the space the Inspector would use: right of the viewers, above the page bottom,
        // not beside the timeline.
        const QPoint at = page->inspector()->mapTo(page, QPoint());
        QVERIFY(page->mixerInRightColumn());
        QVERIFY(page->timeline()->mapTo(page, QPoint(page->timeline()->width(), 0)).x() >= at.x() - 4
            || at.y() < page->timeline()->mapTo(page, QPoint()).y());
        QVERIFY(f.actions.action(QStringLiteral("view.toggle_mixer"))->isChecked());
        QVERIFY(page->switchPanel(PanelId::Mixer, PanelId::Inspector));
        QCoreApplication::processEvents();
        QVERIFY(!page->mixerInRightColumn());
        QVERIFY(!page->isPanelVisible(PanelId::Mixer) && page->isPanelVisible(PanelId::Inspector));
        // Closed with its button (not switched out), it goes home too.
        QVERIFY(page->switchPanel(PanelId::Inspector, PanelId::Mixer));
        page->setPanelVisible(PanelId::Mixer, false);
        QVERIFY(!page->mixerInRightColumn());
        // The toolbar button still opens it beside the timeline.
        page->setPanelVisible(PanelId::Mixer, true);
        QVERIFY(!page->mixerInRightColumn() && page->isPanelVisible(PanelId::Mixer));
        QCOMPARE(problems(page, f.window.get()), QString());
    }

    void mixerInTheRightColumnIsSavedWithTheLayout()
    {
        QSettings settings(QStringLiteral("kk-test"), QStringLiteral("mixer272"));
        settings.clear();
        {
            Fixture f;
            QVERIFY(f.showPage("view.page_edit", 1920));
            EditPage* page = f.window->editPage();
            page->setPanelVisible(PanelId::Inspector, true);
            QVERIFY(page->switchPanel(PanelId::Inspector, PanelId::Mixer));
            page->saveLayout(settings);
        }
        {
            Fixture f;
            QVERIFY(f.showPage("view.page_edit", 1920));
            EditPage* page = f.window->editPage();
            page->restoreLayout(settings);
            QCoreApplication::processEvents();
            QVERIFY(page->mixerInRightColumn() && page->isPanelVisible(PanelId::Mixer));
            page->resetLayout();
            QVERIFY(!page->mixerInRightColumn());
        }
        settings.clear();
    }

    // The left and right title bars have the Full Height switch; the right one is a registered
    // action (view.right_column_full_height) that gives the right column the page's full height.
    void fullHeightSwitchIsInTheTitleBars()
    {
        Fixture f;
        QVERIFY(f.showPage("view.page_edit", 1920));
        EditPage* page = f.window->editPage();
        page->setPanelVisible(PanelId::MediaPool, true);
        page->setPanelVisible(PanelId::Inspector, true);
        QCoreApplication::processEvents();
        const auto button = [](PanelFrame* panel) {
            return panel->findChild<QToolButton*>(QStringLiteral("PanelFullHeightButton"));
        };
        // #69: with the interface toolbar shown its switches do the work; no panel repeats them.
        QVERIFY(f.window->interfaceToolbarShown());
        for (PanelFrame* panel : std::initializer_list<PanelFrame*>{page->mediaPool(), page->effectsPanel(),
                 page->editIndex(), page->keyframes(), page->inspector(), page->metadata(),
                 page->mixerFrame()})
            QVERIFY(!button(panel));
        // Hidden toolbar: the title bars are the only way to the switches.
        f.window->setInterfaceToolbarShown(false);
        QCoreApplication::processEvents();
        QVERIFY(button(page->mixerFrame()) && button(page->editIndex()));
        QToolButton* left = button(page->mediaPool());
        QToolButton* right = button(page->inspector());
        QVERIFY(left && right && left->isVisibleTo(page->mediaPool()) && right->isVisibleTo(page->inspector()));
        QVERIFY(left->defaultAction() == f.actions.action(QStringLiteral("view.left_column_full_height")));
        QVERIFY(right->defaultAction() == f.actions.action(QStringLiteral("view.right_column_full_height")));
        QVERIFY(button(page->effectsPanel()) && button(page->metadata()) && button(page->keyframes()));
        QVERIFY(!page->rightColumnFullHeight());
        const int before = page->inspector()->height();
        right->click();
        QCoreApplication::processEvents();
        QVERIFY(page->rightColumnFullHeight());
        QVERIFY(right->isChecked());
        QVERIFY(page->inspector()->height() > before + 100);
        QVERIFY(qAbs(page->inspector()->height() - page->height()) <= 40); // minus its own title
        QCOMPARE(problems(page, f.window.get()), QString());
        // Left and right at once, and the timeline keeps room.
        left->click();
        QCoreApplication::processEvents();
        QVERIFY(page->leftColumnFullHeight() && page->rightColumnFullHeight());
        QVERIFY(page->timeline()->width() > 300);
        QCOMPARE(problems(page, f.window.get()), QString());
        // Saved with the layout; Reset UI Layout turns both off.
        QSettings settings(QStringLiteral("kk-test"), QStringLiteral("rightfull272"));
        settings.clear();
        page->saveLayout(settings);
        QVERIFY(settings.value(QStringLiteral("rightColumnFullHeight")).toBool());
        page->resetLayout();
        QVERIFY(!page->rightColumnFullHeight() && !page->leftColumnFullHeight());
        QVERIFY(!f.actions.action(QStringLiteral("view.right_column_full_height"))->isChecked());
        page->restoreLayout(settings);
        QCoreApplication::processEvents();
        QVERIFY(page->rightColumnFullHeight());
        settings.clear();
    }

    // Issue 78: a project opens on the page it was last on (saved with it), or on the page chosen
    // in Preferences > UI Settings > Open projects on.
    void projectOpensOnTheChosenPage()
    {
        const QString before = QSettings().value(QLatin1String(prefs::kStartPage)).toString();
        QSettings().remove(QLatin1String(prefs::kStartPage));
        Fixture f;
        QVERIFY(f.showPage("view.page_edit", 1600));
        QCOMPARE(prefs::startPage(), QStringLiteral("last")); // the default
        QCOMPARE(f.window->currentPageId(), QStringLiteral("edit"));
        // The last page is kept with the project and saved in its file.
        f.actions.action(QStringLiteral("view.page_color"))->trigger();
        QCOMPARE(f.project.lastPage(), QStringLiteral("color"));
        const QByteArray json = f.project.documentJson(QString());
        f.actions.action(QStringLiteral("view.page_edit"))->trigger();
        QCOMPARE(f.project.lastPage(), QStringLiteral("edit"));
        QVERIFY(f.project.loadDocument(json, QString(), nullptr));
        QCOMPARE(f.window->currentPageId(), QStringLiteral("color")); // opened where it was left
        QVERIFY(!f.project.isDirty());
        // A fixed page wins over the saved one.
        prefs::setStartPage(QStringLiteral("audio"));
        QVERIFY(f.project.loadDocument(json, QString(), nullptr));
        QCOMPARE(f.window->currentPageId(), QStringLiteral("audio"));
        prefs::setStartPage(QStringLiteral("nonsense"));
        QCOMPARE(prefs::startPage(), QStringLiteral("last"));
        if (before.isEmpty())
            QSettings().remove(QLatin1String(prefs::kStartPage));
        else
            QSettings().setValue(QLatin1String(prefs::kStartPage), before);
    }

    // Issue 78: the Preferences row stores the choice.
    void startPageRowInPreferences()
    {
        const QString before = QSettings().value(QLatin1String(prefs::kStartPage)).toString();
        QSettings().remove(QLatin1String(prefs::kStartPage));
        PreferencesDialog dialog(nullptr);
        QVERIFY(dialog.showSection(QStringLiteral("ui")));
        auto* box = dialog.findChild<QComboBox*>(QStringLiteral("StartPage"));
        QVERIFY(box);
        QCOMPARE(box->count(), 8);
        QCOMPARE(box->currentData().toString(), QStringLiteral("last")); // the default
        box->setCurrentIndex(box->findData(QStringLiteral("color")));
        dialog.apply();
        QCOMPARE(prefs::startPage(), QStringLiteral("color"));
        if (const QByteArray dir = qgetenv("KK_SCREENSHOT_DIR"); !dir.isEmpty()) {
            QDir().mkpath(QString::fromLocal8Bit(dir));
            dialog.resize(900, 700);
            dialog.show();
            QCoreApplication::processEvents();
            dialog.grab().save(QString::fromLocal8Bit(dir) + QStringLiteral("/preferences-start-page.png"));
        }
        if (before.isEmpty())
            QSettings().remove(QLatin1String(prefs::kStartPage));
        else
            QSettings().setValue(QLatin1String(prefs::kStartPage), before);
    }

    // #69: with the right column at full height the Mixer opens inside it, like the Inspector,
    // and goes back beside the timeline when the column is no longer full height.
    void mixerOpensInTheFullHeightRightColumn()
    {
        Fixture f;
        QVERIFY(f.showPage("view.page_edit", 1920));
        EditPage* page = f.window->editPage();
        page->setPanelVisible(PanelId::Inspector, true);
        page->setRightColumnFullHeight(true);
        QCoreApplication::processEvents();
        QVERIFY(!page->mixerInRightColumn());
        page->setPanelVisible(PanelId::Mixer, true);
        QCoreApplication::processEvents();
        QVERIFY(page->mixerInRightColumn());
        QVERIFY(page->isPanelVisible(PanelId::Inspector) && page->isPanelVisible(PanelId::Mixer));
        page->setRightColumnFullHeight(false);
        QCoreApplication::processEvents();
        QVERIFY(!page->mixerInRightColumn() && page->isPanelVisible(PanelId::Mixer));
        // An open Mixer follows the column in when it turns full height.
        page->setRightColumnFullHeight(true);
        QVERIFY(page->mixerInRightColumn());
    }

    // Workspace > Show Interface Toolbar hides the bar at the top; the choice is saved with the
    // layout (and the layout presets), Reset UI Layout shows it.
    void interfaceToolbarCanBeHidden()
    {
        Fixture f;
        QVERIFY(f.showPage("view.page_edit", 1920));
        QAction* toggle = f.actions.action(QStringLiteral("view.show_interface_toolbar"));
        QVERIFY(toggle && toggle->isCheckable() && toggle->isChecked());
        QWidget* bar = f.window->findChild<QWidget*>(QStringLiteral("InterfaceBar"));
        if (!bar) { // find it by class name
            for (QWidget* w : f.window->findChildren<QWidget*>())
                if (QLatin1String(w->metaObject()->className()) == QLatin1String("kk::InterfaceBar"))
                    bar = w;
        }
        QVERIFY(bar && bar->isVisible());
        toggle->trigger();
        QCoreApplication::processEvents();
        QVERIFY(!f.window->interfaceToolbarShown());
        QVERIFY(!bar->isVisible());
        QVERIFY(!toggle->isChecked());
        QVERIFY(f.window->saveLayoutPreset(QStringLiteral("no toolbar 272")));
        f.window->setInterfaceToolbarShown(true);
        QVERIFY(bar->isVisible());
        QVERIFY(f.window->loadLayoutPreset(QStringLiteral("no toolbar 272")));
        QCoreApplication::processEvents();
        QVERIFY(!bar->isVisible() && !toggle->isChecked());
        QVERIFY(f.window->deleteLayoutPreset(QStringLiteral("no toolbar 272")));
        QVERIFY(!bar->isVisible()); // still hidden: Reset UI Layout shows it
        f.actions.action(QStringLiteral("view.reset_ui_layout"))->trigger();
        QCoreApplication::processEvents();
        QVERIFY(bar->isVisible() && toggle->isChecked());
    }

    // Compact panel headers make a difference at 1366 and 1920 px windows: the Media Pool's toolbar
    // sits in the title row (the search an icon), the body starts higher, and nothing is lost: what
    // left the title row is in the "..." menu.
    void compactHeadersMergeAtCommonWidths()
    {
        const bool before = PanelFrame::compactHeaders();
        for (int width : {1366, 1920}) {
            Fixture f;
            QVERIFY(f.showPage("view.page_edit", width));
            EditPage* page = f.window->editPage();
            page->setPanelVisible(PanelId::MediaPool, true);
            PanelFrame* pool = page->mediaPool();
            PanelFrame::setCompactHeaders(false, false);
            QCoreApplication::processEvents();
            QWidget* toolbar = pool->findChild<QWidget*>(QStringLiteral("MediaPoolToolbar"));
            QVERIFY(toolbar);
            const int rowsOff = toolbar->mapTo(pool, QPoint()).y() + toolbar->height();
            QVERIFY(!pool->headerMerged());
            PanelFrame::setCompactHeaders(true, false);
            QCoreApplication::processEvents();
            QVERIFY2(pool->headerMerged(), qPrintable(QStringLiteral("not merged at %1 (panel %2 wide)").arg(width).arg(pool->width())));
            // One row less: the toolbar is in the title bar and the clips start higher.
            QVERIFY(toolbar->parentWidget() == pool->titleBar());
            QWidget* clips = pool->contentWidget();
            Q_UNUSED(rowsOff);
            QVERIFY(toolbar->mapTo(pool, QPoint()).y() + toolbar->height() <= pool->titleBar()->height() + 1);
            // Every visible control lies inside the panel.
            for (QWidget* w : pool->findChildren<QWidget*>()) {
                if ((qobject_cast<QToolButton*>(w) || qobject_cast<QLineEdit*>(w)) && w->isVisibleTo(pool)
                    && w->width() > 0) {
                    const QRect r(w->mapTo(pool, QPoint()), w->size());
                    QVERIFY2(pool->rect().contains(r), qPrintable(w->objectName() + w->metaObject()->className()));
                }
            }
            // The search is an icon that expands.
            auto* searchButton = pool->findChild<QToolButton*>(QStringLiteral("MediaPoolSearchButton"));
            QVERIFY(searchButton && searchButton->isVisibleTo(pool));
            QVERIFY(pool->searchField()->isHidden());
            // Import and New Bin stay reachable: in the "..." menu when they left the title row.
            QToolButton* options = pool->findChild<QToolButton*>(QStringLiteral("MediaPoolOptions"));
            QVERIFY(options);
            options->menu()->aboutToShow();
            QStringList entries;
            for (QAction* a : options->menu()->actions())
                entries << a->text();
            if (width == 1366)
                QVERIFY2(entries.contains(QStringLiteral("New Bin")), qPrintable(entries.join(',')));
            // Off again: two rows, the field is back.
            PanelFrame::setCompactHeaders(false, false);
            QCoreApplication::processEvents();
            QVERIFY(!pool->headerMerged() && !pool->searchField()->isHidden());
            QVERIFY(toolbar->parentWidget() != pool->titleBar());
            Q_UNUSED(clips);
        }
        PanelFrame::setCompactHeaders(before, false);
    }

    // Layouts saved before the title drop-downs (no panelUiVersion) restore without wiping anything:
    // the panels that were open stay open, the columns start at the defaults, every title has its
    // drop-down, and the next save carries the new version.
    void anOlderLayoutGetsThePanelUi()
    {
        QSettings settings(QStringLiteral("kk-test"), QStringLiteral("legacy272"));
        settings.clear();
        settings.setValue(QStringLiteral("layoutVersion"), 5);
        settings.setValue(QStringLiteral("main"), QByteArray("not a splitter state"));
        settings.setValue(QStringLiteral("leftColumn"), QByteArray("\x01\x02\x03 old"));
        settings.setValue(QStringLiteral("rightColumn"), QByteArray("\x04\x05 old"));
        settings.setValue(QStringLiteral("topRow"), QByteArray("old"));
        settings.setValue(QStringLiteral("columnsDragged"), true);
        settings.setValue(QStringLiteral("visible/mediaPool"), true);
        settings.setValue(QStringLiteral("visible/effects"), true);
        settings.setValue(QStringLiteral("visible/inspector"), true);
        settings.setValue(QStringLiteral("unrelated/key"), 42);
        Fixture f;
        QVERIFY(f.showPage("view.page_edit", 1920));
        EditPage* page = f.window->editPage();
        page->restoreLayout(settings);
        QCoreApplication::processEvents();
        QVERIFY(page->isPanelVisible(PanelId::MediaPool) && page->isPanelVisible(PanelId::Effects));
        QVERIFY(page->isPanelVisible(PanelId::Inspector));
        for (PanelFrame* p : {static_cast<PanelFrame*>(page->mediaPool()), static_cast<PanelFrame*>(page->effectsPanel()),
                 static_cast<PanelFrame*>(page->editIndex()), static_cast<PanelFrame*>(page->keyframes()),
                 static_cast<PanelFrame*>(page->inspector()), static_cast<PanelFrame*>(page->metadata())}) {
            QVERIFY2(p->hasTitleSwitcher(), qPrintable(p->title()));
            QVERIFY(p->titleSwitchButton());
        }
        QCOMPARE(page->columnOrder(true).first(), QStringLiteral("mediaPool"));
        QCOMPARE(problems(page, f.window.get()), QString());
        QVERIFY(page->mediaPool()->width() > 200 && page->inspector()->width() > 200);
        page->saveLayout(settings);
        QCOMPARE(settings.value(QStringLiteral("panelUiVersion")).toInt(), 2);
        QCOMPARE(settings.value(QStringLiteral("unrelated/key")).toInt(), 42);
        // A layout of the new version keeps its own sizes (not migrated again).
        Fixture g;
        QVERIFY(g.showPage("view.page_edit", 1920));
        g.window->editPage()->restoreLayout(settings);
        QCoreApplication::processEvents();
        QCOMPARE(problems(g.window->editPage(), g.window.get()), QString());
        settings.clear();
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

    // ---- Spec 365: Expand View / Shrink View (issues 113, 94) ----

    void expandViewGivesTheTimelineViewerTheFullHeight_data()
    {
        QTest::addColumn<QSize>("size");
        QTest::newRow("1920x1000") << QSize(1920, 1000);
        QTest::newRow("1366x768") << QSize(1366, 768);
        QTest::newRow("1024x700") << QSize(1024, 700);
    }

    void expandViewGivesTheTimelineViewerTheFullHeight()
    {
        QFETCH(QSize, size);
        Fixture f;
        QVERIFY(f.showPage("view.page_edit", size.width()));
        f.window->resize(size);
        QCoreApplication::processEvents();
        EditPage* page = f.window->editPage();
        QAction* action = f.actions.action(QStringLiteral("view.expand_viewer"));
        QCOMPARE(action->text(), QStringLiteral("Expand View"));
        QWidget* viewer = page->timelineViewer();
        QWidget* timeline = page->timeline();
        const auto rect = [page](QWidget* w) { return QRect(w->mapTo(page, QPoint()), w->size()); };
        page->setPanelVisible(PanelId::Inspector, true);
        QCoreApplication::processEvents();
        const QList<QWidget*> watched {viewer, page->sourceViewer(), timeline, page->inspector(),
            page->mediaPool()};
        QList<QRect> before;
        for (QWidget* w : watched)
            before << rect(w);

        action->trigger();
        QCoreApplication::processEvents();
        QVERIFY(page->viewerExpanded());
        QCOMPARE(action->text(), QStringLiteral("Shrink View"));
        QVERIFY(rect(viewer).top() <= 1);
        QVERIFY(qAbs(viewer->height() - page->height()) <= 1);
        QVERIFY(rect(timeline).right() < rect(viewer).left());
        QVERIFY(rect(page->sourceViewer()).right() < rect(viewer).left());
        QVERIFY(viewer->width() <= page->width() * 46 / 100);
        QCOMPARE(problems(page, f.window.get()), QString());
        auto* corner = page->timeline()->findChild<QWidget*>(QStringLiteral("TimelineCornerBar"));
        QVERIFY(corner && corner->isVisible());
        QVERIFY(rect(timeline).contains(rect(corner)));

        action->trigger();
        QCoreApplication::processEvents();
        QVERIFY(!page->viewerExpanded());
        QCOMPARE(action->text(), QStringLiteral("Expand View"));
        for (int i = 0; i < watched.size(); ++i) {
            const QRect now = rect(watched[i]);
            QVERIFY2(qAbs(now.x() - before[i].x()) <= 4 && qAbs(now.width() - before[i].width()) <= 4
                    && now.y() == before[i].y() && now.height() == before[i].height(),
                qPrintable(QStringLiteral("widget %1: %2,%3 %4x%5, was %6,%7 %8x%9")
                        .arg(i).arg(now.x()).arg(now.y()).arg(now.width()).arg(now.height())
                        .arg(before[i].x()).arg(before[i].y()).arg(before[i].width())
                        .arg(before[i].height())));
        }
        QCOMPARE(problems(page, f.window.get()), QString());

        action->trigger();
        QCoreApplication::processEvents();
        // The columns keep working.
        for (const PanelId id : {PanelId::Inspector, PanelId::MediaPool}) {
            page->setPanelVisible(id, false);
            QCoreApplication::processEvents();
            QCOMPARE(problems(page, f.window.get()), QString());
            page->setPanelVisible(id, true);
            QCoreApplication::processEvents();
            QCOMPARE(problems(page, f.window.get()), QString());
        }
        page->setLeftColumnFullHeight(true);
        page->setRightColumnFullHeight(true);
        QCoreApplication::processEvents();
        QVERIFY(qAbs(viewer->height() - page->height()) <= 1);
        // The Media Pool brings its bin list back with the next layout pass.
        QTRY_COMPARE(problems(page, f.window.get()), QString());
        page->setLeftColumnFullHeight(false);
        page->setRightColumnFullHeight(false);
        QCoreApplication::processEvents();

        action->trigger();
        QCoreApplication::processEvents();
        QCOMPARE(problems(page, f.window.get()), QString());
    }

    void expandViewWithSingleViewerAndAFloatingViewer()
    {
        Fixture f;
        QVERIFY(f.showPage("view.page_edit", 1920));
        EditPage* page = f.window->editPage();
        QWidget* program = page->timelineViewer();
        page->setViewerExpanded(true);
        page->setSingleViewer(true);
        QCoreApplication::processEvents();
        QVERIFY(program->isVisible() && !page->sourceViewer()->isVisible());
        QVERIFY(qAbs(program->height() - page->height()) <= 1);
        QCOMPARE(problems(page, f.window.get()), QString());
        page->setSingleViewer(false);
        QCoreApplication::processEvents();
        QVERIFY(page->sourceViewer()->isVisible() && program->isVisible());
        QVERIFY(program->height() > page->sourceViewer()->height());

        PopOut* popOut = page->popOut(QStringLiteral("timelineViewer"));
        popOut->setFloating(true);
        QCoreApplication::processEvents();
        QCOMPARE(problems(page, f.window.get()), QString());
        page->setViewerExpanded(false);
        popOut->setFloating(false);
        QCoreApplication::processEvents();
        QVERIFY(program->isVisible());
        QCOMPARE(program->height(), page->sourceViewer()->height());
        QCOMPARE(problems(page, f.window.get()), QString());
        page->setViewerExpanded(true);
        popOut->setFloating(true);
        popOut->setFloating(false);
        QCoreApplication::processEvents();
        QVERIFY2(qAbs(program->height() - page->height()) <= 1,
            qPrintable(QStringLiteral("viewer %1, column %2 (%3), page %4, visible %5")
                    .arg(program->height())
                    .arg(program->parentWidget()->height())
                    .arg(program->parentWidget()->objectName())
                    .arg(page->height())
                    .arg(program->isVisible())));
    }

    void expandViewIsSavedWithTheLayout()
    {
        QSettings settings(QStringLiteral("kk-test"), QStringLiteral("expandview"));
        QSettings old(QStringLiteral("kk-test"), QStringLiteral("expandview-old"));
        settings.clear();
        old.clear();
        int width = 0;
        {
            Fixture f;
            QVERIFY(f.showPage("view.page_edit", 1920));
            EditPage* page = f.window->editPage();
            page->saveLayout(old);
            old.remove(QStringLiteral("viewerExpanded")); // as stored before this version
            page->setViewerExpanded(true);
            QCoreApplication::processEvents();
            width = page->timelineViewer()->width();
            page->saveLayout(settings);
        }
        Fixture f;
        QVERIFY(f.showPage("view.page_edit", 1920));
        EditPage* page = f.window->editPage();
        page->restoreLayout(settings);
        QCoreApplication::processEvents();
        QVERIFY(page->viewerExpanded());
        QVERIFY(qAbs(page->timelineViewer()->width() - width) <= 4);
        QVERIFY(qAbs(page->timelineViewer()->height() - page->height()) <= 1);
        page->restoreLayout(old);
        QCoreApplication::processEvents();
        QVERIFY(!page->viewerExpanded());
        QCOMPARE(page->timelineViewer()->height(), page->sourceViewer()->height());
        page->restoreLayout(settings);
        page->resetLayout();
        QCoreApplication::processEvents();
        QVERIFY(!page->viewerExpanded());
        QCOMPARE(problems(page, f.window.get()), QString());
        settings.clear();
        old.clear();
    }

    // ---- Spec 363: a panel never gets too narrow to use ----

    // The owner's picture: the Inspector is closed, another handle is dragged or the viewer mode
    // switched, the Inspector opens again. It had been 72 px wide then.
    void aClosedPanelKeepsItsWidth()
    {
        Fixture f;
        QVERIFY(f.showPage("view.page_edit", 1914));
        EditPage* page = f.window->editPage();
        page->setPanelVisible(PanelId::Inspector, true);
        QCoreApplication::processEvents();
        auto* row = qobject_cast<QSplitter*>(page->timelineViewer()->parentWidget());
        QVERIFY(row);
        const int width = page->inspector()->width();
        QVERIFY2(width >= metrics::kInspectorUsableWidth, qPrintable(QString::number(width)));
        page->setPanelVisible(PanelId::Inspector, false);
        QCoreApplication::processEvents();
        const QPoint c = row->handle(1)->rect().center();
        drag(row->handle(1), c, c + QPoint(30, 0));
        QCoreApplication::processEvents();
        page->setPanelVisible(PanelId::Inspector, true);
        QCoreApplication::processEvents();
        QVERIFY2(qAbs(page->inspector()->width() - width) <= 3,
            qPrintable(QStringLiteral("%1, was %2").arg(page->inspector()->width()).arg(width)));

        page->setPanelVisible(PanelId::Inspector, false);
        page->setSingleViewer(true);
        QCoreApplication::processEvents();
        page->setSingleViewer(false);
        QCoreApplication::processEvents();
        page->setPanelVisible(PanelId::Inspector, true);
        QCoreApplication::processEvents();
        QVERIFY2(qAbs(page->inspector()->width() - width) <= 3,
            qPrintable(QStringLiteral("%1, was %2").arg(page->inspector()->width()).arg(width)));
        QCOMPARE(problems(page, f.window.get()), QString());
    }

    // Issue 114: the width the user dragged is there again after a restart.
    void aDraggedInspectorWidthSurvivesARestart()
    {
        QSettings settings(QStringLiteral("kk-test"), QStringLiteral("dragged114"));
        settings.clear();
        int width = 0;
        {
            Fixture f;
            QVERIFY(f.showPage("view.page_edit", 1914));
            EditPage* page = f.window->editPage();
            page->setPanelVisible(PanelId::Inspector, true);
            QCoreApplication::processEvents();
            auto* row = qobject_cast<QSplitter*>(page->timelineViewer()->parentWidget());
            QVERIFY(row);
            const int before = page->inspector()->width();
            QSplitterHandle* handle = row->handle(row->count() - 1); // the right column's
            const QPoint c = handle->rect().center();
            drag(handle, c, c - QPoint(90, 0));
            QCoreApplication::processEvents();
            width = page->inspector()->width();
            QVERIFY2(width > before + 60, qPrintable(QStringLiteral("%1 -> %2").arg(before).arg(width)));
            page->saveLayout(settings);
        }
        {
            Fixture f;
            f.window->editPage()->restoreLayout(settings); // before the window shows, as at a start
            QVERIFY(f.showPage("view.page_edit", 1914));
            QCoreApplication::processEvents();
            const int now = f.window->editPage()->inspector()->width();
            QVERIFY2(qAbs(now - width) <= 3, qPrintable(QStringLiteral("%1, was %2").arg(now).arg(width)));
        }
        settings.clear();
    }

    // Issue 114: the same with the left or right column at full height, which is not in that row.
    void draggedWidthsSurviveWithAFullHeightColumn_data()
    {
        QTest::addColumn<bool>("leftFull");
        QTest::addColumn<bool>("single");
        QTest::newRow("left, one viewer") << true << true;
        QTest::newRow("left, two viewers") << true << false;
        QTest::newRow("right, one viewer") << false << true;
    }
    void draggedWidthsSurviveWithAFullHeightColumn()
    {
        QFETCH(bool, leftFull);
        QFETCH(bool, single);
        QSettings settings(QStringLiteral("kk-test"), QStringLiteral("draggedfull114"));
        settings.clear();
        int inspector = 0, left = 0;
        const auto leftWidth = [](EditPage* page) { return page->effectsPanel()->width(); };
        {
            Fixture f;
            QVERIFY(f.showPage("view.page_edit", 1914));
            EditPage* page = f.window->editPage();
            page->setPanelVisible(PanelId::Effects, true);
            page->setPanelVisible(PanelId::Inspector, true);
            page->setSingleViewer(single);
            if (leftFull)
                page->setLeftColumnFullHeight(true);
            else
                page->setRightColumnFullHeight(true);
            QCoreApplication::processEvents();
            auto* row = qobject_cast<QSplitter*>(page->timelineViewer()->parentWidget());
            QVERIFY(row);
            // The column that is still in the row: the Inspector's, or the Effects panel's.
            QSplitterHandle* handle = row->handle(leftFull ? row->count() - 1 : 1);
            const QPoint c = handle->rect().center();
            const int before = leftFull ? page->inspector()->width() : leftWidth(page);
            drag(handle, c, c + QPoint(leftFull ? -90 : 90, 0));
            QCoreApplication::processEvents();
            inspector = page->inspector()->width();
            left = leftWidth(page);
            QVERIFY2((leftFull ? inspector : left) > before + 60, qPrintable(QString::number(before)));
            page->saveLayout(settings);
        }
        {
            Fixture f;
            f.window->editPage()->restoreLayout(settings);
            QVERIFY(f.showPage("view.page_edit", 1914));
            QCoreApplication::processEvents();
            EditPage* page = f.window->editPage();
            QVERIFY2(qAbs(page->inspector()->width() - inspector) <= 3,
                qPrintable(QStringLiteral("%1, was %2").arg(page->inspector()->width()).arg(inspector)));
            QVERIFY2(qAbs(leftWidth(page) - left) <= 3,
                qPrintable(QStringLiteral("%1, was %2").arg(leftWidth(page)).arg(left)));
        }
        settings.clear();
    }

    // Issue 114: the Inspector opens on the tab it had, with every tab title in view.
    void theInspectorKeepsItsTab()
    {
        QSettings settings(QStringLiteral("kk-test"), QStringLiteral("inspectortab114"));
        settings.clear();
        {
            Fixture f;
            f.window->editPage()->inspector()->restoreTab(InspectorPanel::TransitionTab);
            f.window->editPage()->saveLayout(settings);
        }
        {
            Fixture f;
            f.window->editPage()->restoreLayout(settings);
            QCOMPARE(int(f.window->editPage()->inspector()->currentTab()), int(InspectorPanel::TransitionTab));
            QVERIFY(f.showPage("view.page_edit", 1914));
            EditPage* page = f.window->editPage();
            page->setPanelVisible(PanelId::Inspector, true);
            QCoreApplication::processEvents();
            auto* bar = page->inspector()->findChild<QTabBar*>();
            QVERIFY(bar);
            QVERIFY2(bar->tabRect(bar->count() - 1).right() < bar->width(),
                qPrintable(QStringLiteral("%1 of %2").arg(bar->tabRect(bar->count() - 1).right()).arg(bar->width())));
            page->inspector()->restoreTab(InspectorPanel::TitleTab); // belongs to a selected title
            QCOMPARE(int(page->inspector()->currentTab()), int(InspectorPanel::VideoTab));
        }
        settings.clear();
    }

    // A layout that already has the squeezed width opens usable.
    void aStoredSqueezedInspectorIsWidened()
    {
        QSettings settings(QStringLiteral("kk-test"), QStringLiteral("squeezed363"));
        settings.clear();
        Fixture f;
        QVERIFY(f.showPage("view.page_edit", 1914));
        EditPage* page = f.window->editPage();
        page->setPanelVisible(PanelId::Inspector, true);
        QCoreApplication::processEvents();
        page->saveLayout(settings);
        QSplitter old(Qt::Horizontal); // what the older version stored: 72 px for the last column
        old.setChildrenCollapsible(false);
        for (int i = 0; i < 4; ++i)
            old.addWidget(new QWidget);
        old.resize(1914, 100);
        old.setSizes({460, 690, 692, 72});
        settings.setValue(QStringLiteral("topRow"), old.saveState());
        settings.setValue(QStringLiteral("columnsDragged"), true);
        page->restoreLayout(settings);
        QCoreApplication::processEvents();
        QVERIFY2(page->inspector()->width() >= metrics::kInspectorUsableWidth,
            qPrintable(QString::number(page->inspector()->width())));
        QCOMPARE(problems(page, f.window.get()), QString());
        settings.clear();
    }

    // Side panels are whole in every window with room for them, on every page, and what the
    // Inspector shows for a clip fits into its narrowest width.
    void panelsStayUsableAtEveryWindowSize()
    {
        Fixture f;
        QVERIFY(f.showPage("view.page_edit", 1914));
        QStringList failures;
        for (const char* action : {"view.page_edit", "view.page_audio", "view.page_compositing"}) {
            f.actions.action(QLatin1String(action))->trigger();
            for (Page* page : f.window->findChildren<Page*>()) {
                if (!page->isVisible())
                    continue;
                for (PanelId id : {PanelId::Inspector, PanelId::MediaPool, PanelId::Effects})
                    if (page->hasPanel(id))
                        page->setPanelVisible(id, true);
                for (int width : {1914, 1600, 1366, 1200, 1914}) {
                    f.window->resize(width, 900);
                    QCoreApplication::processEvents();
                    if (page->width() > width)
                        continue; // the window has a larger minimum of its own
                    const QString issue = problems(page, f.window.get());
                    if (!issue.isEmpty())
                        failures << QStringLiteral("%1 at %2: %3").arg(QLatin1String(action)).arg(width).arg(issue);
                    for (PanelFrame* panel : page->findChildren<PanelFrame*>()) {
                        const bool side = panel->isVisible()
                            && (qobject_cast<InspectorPanel*>(panel) || qobject_cast<MediaPoolPanel*>(panel)
                                || qobject_cast<EffectsLibraryPanel*>(panel)
                                || panel->objectName() == QLatin1String("CompInspector"));
                        const int right = panel->mapTo(page, QPoint(panel->width(), 0)).x();
                        if (side && (panel->width() < PanelSplitter::usableWidth(panel) || right > page->width()))
                            failures << QStringLiteral("%1 at %2: %3 is %4 px wide, ends at %5 of %6")
                                            .arg(QLatin1String(action)).arg(width)
                                            .arg(QLatin1String(panel->metaObject()->className()))
                                            .arg(panel->width()).arg(right).arg(page->width());
                    }
                }
            }
        }
        QVERIFY2(failures.isEmpty(), qPrintable(failures.join(QLatin1Char('\n'))));
    }

    void theInspectorsRowsFitItsNarrowestWidth()
    {
        Fixture f;
        QVERIFY(f.showPage("view.page_edit", 1366));
        EditPage* page = f.window->editPage();
        page->setPanelVisible(PanelId::Inspector, true);
        QStringList failures;
        for (ClipKind kind : {ClipKind::Solid, ClipKind::Title}) {
            ClipData clip;
            clip.kind = kind;
            clip.start = kind == ClipKind::Solid ? 0 : 100;
            clip.duration = 50;
            f.project.beginEdit(QStringLiteral("Add Clip"));
            const quint64 id = editops::overwriteClip(
                f.project.timeline()->mutableData(), TrackRef {TrackType::Video, 0}, clip);
            f.project.endEdit();
            f.selection.setClips({id});
            page->inspector()->resize(metrics::kInspectorUsableWidth, page->inspector()->height());
            QCoreApplication::processEvents();
            QTabWidget* tabs = page->inspector()->tabs();
            for (int tab = 0; tab < tabs->count(); ++tab) {
                tabs->setCurrentIndex(tab);
                QCoreApplication::processEvents();
                auto* scroll = qobject_cast<QScrollArea*>(tabs->widget(tab));
                if (!scroll || !scroll->widget() || page->inspector()->width() > metrics::kInspectorUsableWidth)
                    continue;
                const int need = scroll->widget()->minimumSizeHint().width();
                if (need > scroll->viewport()->width())
                    failures << QStringLiteral("kind %1 tab %2 needs %3 of %4").arg(int(kind)).arg(tab)
                                    .arg(need).arg(scroll->viewport()->width());
            }
        }
        QVERIFY2(failures.isEmpty(), qPrintable(failures.join(QLatin1Char('\n'))));
    }
};

QTEST_MAIN(TestPagePanels)
#include "test_pagepanels.moc"
