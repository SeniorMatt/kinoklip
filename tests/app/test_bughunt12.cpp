// SPDX-License-Identifier: GPL-3.0-or-later
// Bug hunt for 1.7 (spec 89): layout probes on a 1366 x 768 window, and the fixes of the round.
#include "app/MainWindow.h"
#include "app/Theme.h"
#include "app/pages/AudioPage.h"
#include "app/pages/ColorPage.h"
#include "app/pages/CompositingPage.h"
#include "app/pages/EditPage.h"
#include "core/NodeRegistry.h"
#include "core/EffectRegistry.h"
#include "core/EditOps.h"
#include "core/MediaPool.h"
#include "core/MixerOps.h"
#include "core/Project.h"
#include "core/SelectionModel.h"
#include "core/Timeline.h"
#include "export/RenderQueue.h"
#include "ui/audio/MixerPanel.h"
#include "ui/audio/MixerStrip.h"
#include "ui/color/ColorPalettes.h"
#include "ui/common/ActionRegistry.h"
#include "ui/common/AppContext.h"
#include "ui/common/Page.h"
#include "ui/common/Resources.h"
#include "ui/common/StandardActions.h"
#include "ui/comp/NodeEditor.h"
#include "ui/deliver/DeliverPage.h"
#include "ui/deliver/RenderSettingsPanel.h"
#include "ui/dialogs/NormalizeAudioDialog.h"
#include "ui/dialogs/PreferencesDialog.h"
#include "ui/dialogs/ProjectSettingsDialog.h"
#include "core/ClipAttributes.h"
#include "core/Serialization.h"
#include "ui/cut/CutToolBar.h"
#include "ui/dialogs/ClipAttributesDialog.h"
#include "ui/timeline/TimelineDialogs.h"
#include "ui/editindex/EditIndexPanel.h"
#include "ui/effects/EffectsLibraryPanel.h"
#include "ui/mediapool/MediaBrowserPanel.h"
#include "ui/mediapool/MediaPoolPanel.h"
#include "ui/projects/NewProjectDialog.h"
#include "ui/timeline/TimelineController.h"
#include "ui/timeline/TimelinePanel.h"
#include "ui/viewer/ViewerPanel.h"

#include <QAbstractButton>
#include <QAbstractItemView>
#include <QApplication>
#include <QComboBox>
#include <QCheckBox>
#include <QDir>
#include <QJsonObject>
#include <QPoint>
#include <QTimer>
#include <QFile>
#include <QFileInfo>
#include <QFrame>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMouseEvent>
#include <QPlainTextEdit>
#include <QSettings>
#include <QSpinBox>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>
#include <QTextEdit>
#include <QToolBar>
#include <QTreeView>
#include <QTreeWidget>
#include <QUndoStack>

#include <functional>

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
        ClipData clip;
        clip.kind = ClipKind::Solid;
        clip.name = QStringLiteral("Plate");
        clip.start = 10;
        clip.duration = 50;
        project.beginEdit(QStringLiteral("Add Clip"));
        const quint64 id = editops::overwriteClip(
            project.timeline()->mutableData(), TrackRef {TrackType::Video, 0}, clip);
        project.endEdit();
        selection.setClips({id});
        MainWindowOptions options;
        options.autosave = false;
        options.restoreLayout = false;
        options.saveLayout = false;
        window = std::make_unique<MainWindow>(ctx, options);
    }
    QAction* action(const char* id) const { return actions.action(QLatin1String(id)); }
};

/// Visible sibling buttons / combos that intersect, and button texts wider than the button.
QStringList layoutProblems(QWidget* root)
{
    QStringList out;
    const auto isLeaf = [](QWidget* w) {
        return qobject_cast<QAbstractButton*>(w) || qobject_cast<QComboBox*>(w);
    };
    const auto all = root->findChildren<QWidget*>();
    for (QWidget* w : all) {
        if (!w->isVisible() || !isLeaf(w))
            continue;
        if (auto* b = qobject_cast<QAbstractButton*>(w); b && !b->text().isEmpty()) {
            const QString t = QString(b->text()).remove(QLatin1Char('&'));
            const int need = b->fontMetrics().horizontalAdvance(t);
            if (need > b->width() && b->width() > 0)
                out << QStringLiteral("text cut: '%1' %2 > %3 (%4)")
                           .arg(t)
                           .arg(need)
                           .arg(b->width())
                           .arg(b->objectName());
        }
        QWidget* p = w->parentWidget();
        if (!p)
            continue;
        for (QWidget* o : p->findChildren<QWidget*>(QString(), Qt::FindDirectChildrenOnly)) {
            if (o == w || !o->isVisible() || !isLeaf(o) || o < w)
                continue;
            const QRect i = w->geometry().intersected(o->geometry());
            if (i.width() > 2 && i.height() > 2)
                out << QStringLiteral("overlap: %1/%2 and %3/%4 in %5")
                           .arg(w->metaObject()->className(), w->objectName(),
                               o->metaObject()->className(), o->objectName(), p->objectName());
        }
    }
    return out;
}

/// Where the Tab key goes next jumps back up the screen by more than @p slack px (inside one
/// top-level widget): the chain was built in a different order than the layout.
QStringList tabOrderProblems(QWidget* root, int slack = 24)
{
    QStringList out;
    QWidget* w = root->nextInFocusChain();
    QWidget* previous = nullptr;
    int guard = 0;
    for (; w && w != root && guard < 2000; w = w->nextInFocusChain(), ++guard) {
        if (!w->isVisible() || !(w->focusPolicy() & Qt::TabFocus) || !w->isEnabled()
            || w->window() != root->window())
            continue;
        if (qobject_cast<QLineEdit*>(w->parentWidget()))
            continue; // the editor of a spin box or combo box
        if (previous) {
            const QPoint a = previous->mapTo(root->window(), QPoint(0, 0));
            const QPoint b = w->mapTo(root->window(), QPoint(0, 0));
            if (b.y() + slack < a.y())
                out << QStringLiteral("tab goes up: %1/%2 (y %3) -> %4/%5 (y %6)")
                           .arg(previous->metaObject()->className(), previous->objectName())
                           .arg(a.y())
                           .arg(w->metaObject()->className(), w->objectName())
                           .arg(b.y());
        }
        previous = w;
    }
    return out;
}

/// Labels and item-view rows whose text is wider than the room they have.
QStringList textProblems(QWidget* root)
{
    QStringList out;
    for (auto* label : root->findChildren<QLabel*>()) {
        if (!label->isVisible() || label->wordWrap() || label->text().isEmpty()
            || label->text().contains(QLatin1Char('<')))
            continue;
        const int need = label->fontMetrics().horizontalAdvance(label->text());
        if (need > label->width() + 1 && label->width() > 0)
            out << QStringLiteral("label cut: '%1' %2 > %3 (%4)")
                       .arg(label->text().left(40))
                       .arg(need)
                       .arg(label->width())
                       .arg(label->objectName());
    }
    for (auto* view : root->findChildren<QAbstractItemView*>()) {
        if (!view->isVisible() || !view->model())
            continue;
        int checked = 0;
        const std::function<void(const QModelIndex&)> visit = [&](const QModelIndex& parent) {
            for (int r = 0; r < view->model()->rowCount(parent) && checked < 60; ++r) {
                const QModelIndex idx = view->model()->index(r, 0, parent);
                const QString text = idx.data(Qt::DisplayRole).toString();
                const QRect rect = view->visualRect(idx);
                if (!text.isEmpty() && rect.isValid() && !text.contains(QLatin1Char('\n'))) {
                    ++checked;
                    const int need = view->fontMetrics().horizontalAdvance(text);
                    if (need > rect.width() && rect.width() > 0 && rect.width() < 400)
                        out << QStringLiteral("row cut: '%1' %2 > %3 (%4 %5)")
                                   .arg(text.left(40))
                                   .arg(need)
                                   .arg(rect.width())
                                   .arg(view->metaObject()->className(), view->objectName());
                }
                auto* tree = qobject_cast<QTreeView*>(view);
                if (tree && tree->isExpanded(idx))
                    visit(idx);
            }
        };
        visit({});
    }
    return out;
}

} // namespace

class TestBugHunt12 : public QObject
{
    Q_OBJECT
private slots:
    void initTestCase()
    {
        QStandardPaths::setTestModeEnabled(true);
        QCoreApplication::setOrganizationName(QStringLiteral("kinoklip-tests"));
        QCoreApplication::setApplicationName(QStringLiteral("test_bughunt12"));
        QSettings().clear();
        initResources();
        theme::apply(*qApp);
    }

    /// Spec 89.1: the mouse back / forward buttons step through the timelines on every page that
    /// shows a timeline and over any of its widgets, and a quick second press (a double-click
    /// event) steps again.
    void spec89_1_backForwardWorkOnEveryTimelinePage()
    {
        Fixture f;
        f.window->resize(1366, 768);
        f.window->show();
        QVERIFY(QTest::qWaitForWindowExposed(f.window.get()));
        f.action("view.page_edit")->trigger();
        TimelineController* controller = f.window->editPage()->timeline()->controller();
        controller->setNamePrompt({});
        controller->setNewTimelinePrompt({}); // no dialogs
        const quint64 a = f.project.activeTimelineUid();
        f.action("timeline.new")->trigger();
        const quint64 b = f.project.activeTimelineUid();
        QVERIFY(a != b);
        f.action("timeline.new")->trigger();
        const quint64 c = f.project.activeTimelineUid();
        QVERIFY(b != c);
        const auto press = [](QWidget* over, QEvent::Type type, Qt::MouseButton button) {
            QMouseEvent e(type, QPointF(5, 5), over->mapToGlobal(QPointF(5, 5)), button, button,
                Qt::NoModifier);
            QCoreApplication::sendEvent(over, &e);
        };
        // Over the timeline viewer of the Edit page (not the timeline panel itself).
        press(f.window->editPage()->timelineViewer(), QEvent::MouseButtonPress, Qt::BackButton);
        QCOMPARE(f.project.activeTimelineUid(), b);
        // Quick repeated presses arrive as double-click events.
        press(f.window->editPage()->timelineViewer(), QEvent::MouseButtonDblClick, Qt::BackButton);
        QCOMPARE(f.project.activeTimelineUid(), a);
        // The Cut, Color and Compositing pages step too.
        for (const char* page : {"view.page_cut", "view.page_color", "view.page_compositing"}) {
            f.action(page)->trigger();
            QCoreApplication::processEvents();
            QWidget* current = f.window->page(f.window->currentPageId());
            QVERIFY(current);
            const quint64 before = f.project.activeTimelineUid();
            press(current, QEvent::MouseButtonPress, Qt::ForwardButton);
            QVERIFY2(f.project.activeTimelineUid() != before, page);
            press(current, QEvent::MouseButtonPress, Qt::BackButton);
            QCOMPARE(f.project.activeTimelineUid(), before);
        }
        // The Media Pool keeps the buttons for its bins: no timeline change there.
        f.action("view.page_edit")->trigger();
        const quint64 now = f.project.activeTimelineUid();
        press(f.window->editPage()->mediaPool(), QEvent::MouseButtonPress, Qt::ForwardButton);
        QCOMPARE(f.project.activeTimelineUid(), now);
    }

    /// Spec 89.2: in single viewer mode a click in the Edit Index brings the timeline into the
    /// one viewer (the click moves the timeline's playhead).
    void spec89_2_editIndexClickShowsTheTimelineInTheSingleViewer()
    {
        Fixture f;
        f.window->resize(1600, 900);
        f.window->show();
        QVERIFY(QTest::qWaitForWindowExposed(f.window.get()));
        EditPage* edit = f.window->editPage();
        edit->setPanelVisible(PanelId::EditIndex, true);
        edit->setSingleViewer(true);
        MediaItem item;
        item.path = QStringLiteral("/nonexistent/clip.mp4");
        item.name = QStringLiteral("clip.mp4");
        item.info.valid = true;
        item.info.hasVideo = true;
        item.info.durationUs = 10'000'000;
        item.info.width = 640;
        item.info.height = 360;
        const QString id = f.project.mediaPool()->addItem(item);
        emit edit->mediaPool()->openInSourceViewer(id);
        QVERIFY(edit->singleViewerShowsSource());
        QTest::mouseClick(edit->editIndex(), Qt::LeftButton, Qt::NoModifier, QPoint(5, 5));
        QVERIFY(!edit->singleViewerShowsSource());
        QVERIFY(!edit->timelineViewer()->isHidden());
    }

    /// Spec 89.3: right-click in the Effects library offers the double-click command in words.
    void spec89_3_libraryContextMenuHasAddToSelection()
    {
        Fixture f;
        EffectsLibraryPanel panel(f.ctx);
        for (const auto& [id, text] : {std::pair {"gaussian_blur", "Add to Selected Clips"},
                 std::pair {"wipe", "Add to Selected Edit Point"}}) {
            std::unique_ptr<QMenu> menu(panel.createContextMenu(QLatin1String(id)));
            QVERIFY(menu);
            QAction* apply = menu->findChild<QAction*>(QStringLiteral("ApplyLibraryEntry"));
            QVERIFY(apply);
            QCOMPARE(apply->text(), QLatin1String(text));
        }
    }

    /// Spec 89.4: a double-click on a render job card loads the job for editing (the pencil),
    /// and a right-click offers the card's commands.
    void spec89_4_renderJobCardDoubleClickEdits()
    {
        Fixture f;
        f.window->setCurrentPage(QStringLiteral("deliver"));
        DeliverPage* deliver = f.window->deliverPage();
        QVERIFY(deliver);
        QTemporaryDir dir;
        ExportSettings s = deliver->settingsPanel()->settings();
        s.outputPath = dir.filePath(QStringLiteral("first.mp4"));
        deliver->settingsPanel()->setSettings(s);
        const quint64 id = deliver->addCurrentToQueue(false);
        QVERIFY(id != 0);
        auto* card = deliver->findChild<QFrame*>(QStringLiteral("RenderJobCard"));
        QVERIFY(card);
        QCOMPARE(deliver->editedJob(), quint64(0));
        QMouseEvent e(QEvent::MouseButtonDblClick, QPointF(5, 5), card->mapToGlobal(QPointF(5, 5)),
            Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
        QCoreApplication::sendEvent(card, &e);
        QCOMPARE(deliver->editedJob(), id);
    }

    /// Spec 89.5: the LUT browser of the Color page has a search field; folders with no match
    /// give way.
    void spec89_5_lutBrowserSearch()
    {
        Fixture f;
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        for (const char* name : {"warm_film.cube", "cool_teal.cube", "warm_sunset.cube"}) {
            QFile cube(dir.filePath(QLatin1String(name)));
            QVERIFY(cube.open(QIODevice::WriteOnly));
            cube.write("LUT_3D_SIZE 2\n0 0 0\n1 0 0\n0 1 0\n1 1 0\n0 0 1\n1 0 1\n0 1 1\n1 1 1\n");
        }
        f.window->setCurrentPage(QStringLiteral("color"));
        LutBrowser* luts = f.window->colorPage()->luts();
        luts->addFolder(dir.path());
        auto* search = luts->findChild<QLineEdit*>(QStringLiteral("LutSearch"));
        QVERIFY(search);
        QTreeWidget* tree = luts->tree();
        const auto visibleLuts = [tree] {
            int n = 0;
            for (int r = 0; r < tree->topLevelItemCount(); ++r) {
                QTreeWidgetItem* root = tree->topLevelItem(r);
                if (root->isHidden())
                    continue;
                for (int c = 0; c < root->childCount(); ++c) {
                    if (!root->child(c)->isHidden()
                        && root->child(c)->text(0).endsWith(QStringLiteral(".cube")))
                        ++n;
                }
            }
            return n;
        };
        const int all = visibleLuts();
        QVERIFY(all >= 3);
        search->setText(QStringLiteral("warm"));
        QCOMPARE(visibleLuts(), 2);
        search->setText(QStringLiteral("warm sun"));
        QCOMPARE(visibleLuts(), 1);
        search->setText(QStringLiteral("nothing like this"));
        QCOMPARE(visibleLuts(), 0);
        search->clear();
        QCOMPARE(visibleLuts(), all);
    }

    /// Spec 89.6: the duration / marks text in the program viewer's transport bar is shown whole
    /// or not at all (on 1366 px it was squeezed to "Du").
    void spec89_6_viewerMarksLabelNeverCut()
    {
        Fixture f;
        f.action("view.page_edit")->trigger();
        for (const QSize size : {QSize(1366, 768), QSize(1920, 1080), QSize(1100, 700)}) {
            f.window->resize(size);
            f.window->show();
            QVERIFY(QTest::qWaitForWindowExposed(f.window.get()));
            QTest::qWait(100);
            auto* label = f.window->editPage()->timelineViewer()->findChild<QLabel*>(
                QStringLiteral("ViewerMarks"));
            QVERIFY(label);
            QVERIFY(!label->text().isEmpty());
            if (label->isVisible()) {
                QVERIFY2(label->width() >= label->sizeHint().width(),
                    qPrintable(QStringLiteral("%1: %2 < %3")
                            .arg(size.width())
                            .arg(label->width())
                            .arg(label->sizeHint().width())));
            }
        }
        // One wide viewer has room for it.
        f.window->resize(1920, 1080);
        f.window->editPage()->setSingleViewer(true);
        QTest::qWait(150);
        auto* label = f.window->editPage()->timelineViewer()->findChild<QLabel*>(
            QStringLiteral("ViewerMarks"));
        QVERIFY(label->isVisible());
        QVERIFY(label->width() >= label->sizeHint().width());
    }

    /// Spec 89.7: a render job with a very long name does not widen its card (or the queue).
    void spec89_7_longJobNameIsElided()
    {
        Fixture f;
        f.window->setCurrentPage(QStringLiteral("deliver"));
        DeliverPage* deliver = f.window->deliverPage();
        QTemporaryDir dir;
        ExportSettings s = deliver->settingsPanel()->settings();
        s.outputPath = dir.filePath(QString(240, QLatin1Char('x')) + QStringLiteral(".mp4"));
        deliver->settingsPanel()->setSettings(s);
        QVERIFY(deliver->addCurrentToQueue(false) != 0);
        auto* card = deliver->findChild<QFrame*>(QStringLiteral("RenderJobCard"));
        QVERIFY(card);
        QVERIFY2(card->minimumSizeHint().width() < 450,
            qPrintable(QString::number(card->minimumSizeHint().width())));
    }

    /// Spec 89.9: a double-click on a mixer strip's name renames its track (buses already had
    /// Rename in the menu); one undo step "Rename Track".
    void spec89_9_mixerStripNameDoubleClickRenames()
    {
        Fixture f;
        f.window->resize(1800, 1000);
        f.window->show();
        QVERIFY(QTest::qWaitForWindowExposed(f.window.get()));
        f.action("view.page_audio")->trigger();
        const quint64 a1 = f.project.timeline()->data().audioTracks[0].id;
        MixerStrip* strip = f.window->audioPage()->mixer()->strip(MixTarget::track(a1));
        QVERIFY(strip);
        QString offered;
        strip->setNamePrompt([&offered](const QString& current) -> std::optional<QString> {
            offered = current;
            return QStringLiteral("  Dialogue ");
        });
        auto* name = strip->findChild<QLabel*>(QStringLiteral("StripName"));
        QVERIFY(name); // the name plate at the bottom of the strip
        const int steps = f.project.undoStack()->count();
        QMouseEvent e(QEvent::MouseButtonDblClick, QPointF(5, 5), name->mapToGlobal(QPointF(5, 5)),
            Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
        QCoreApplication::sendEvent(name, &e);
        QCOMPARE(offered, QStringLiteral("A1"));
        QCOMPARE(f.project.timeline()->data().audioTracks[0].name, QStringLiteral("Dialogue"));
        QCOMPARE(f.project.undoStack()->count(), steps + 1);
        QCOMPARE(f.project.undoStack()->undoText(), QStringLiteral("Rename Track"));
        // Cancelling changes nothing.
        strip->setNamePrompt([](const QString&) -> std::optional<QString> { return std::nullopt; });
        QCoreApplication::sendEvent(name, &e);
        QCOMPARE(f.project.undoStack()->count(), steps + 1);
    }

    /// Spec 89.10: the Add Node menu of the node editor starts with the search (Select Node).
    void spec89_10_addNodeMenuHasSearch()
    {
        Fixture f;
        f.window->resize(1366, 768);
        f.window->show();
        QVERIFY(QTest::qWaitForWindowExposed(f.window.get()));
        f.action("view.page_compositing")->trigger();
        NodeEditor* editor = f.window->compositingPage()->nodeEditor();
        std::unique_ptr<QMenu> menu(editor->buildContextMenu(QPointF(5, 5), editor));
        QMenu* add = menu->findChild<QMenu*>(QStringLiteral("AddNodeMenu"));
        QVERIFY(add);
        QVERIFY(!add->actions().isEmpty());
        QCOMPARE(add->actions().first(), f.action("comp.select_node"));
    }

    /// Issue 29: the Effects folder of the Add Node menu is grouped by subject (Blur, Color, ...),
    /// not one flat list of every effect.
    void issue29_effectsMenuIsGrouped()
    {
        Fixture f;
        f.window->resize(1366, 768);
        f.window->show();
        QVERIFY(QTest::qWaitForWindowExposed(f.window.get()));
        f.action("view.page_compositing")->trigger();
        NodeEditor* editor = f.window->compositingPage()->nodeEditor();
        std::unique_ptr<QMenu> menu(editor->buildContextMenu(QPointF(5, 5), editor));
        QMenu* add = menu->findChild<QMenu*>(QStringLiteral("AddNodeMenu"));
        QVERIFY(add);
        QMenu* effects = nullptr;
        for (QAction* a : add->actions())
            if (a->menu() && a->text() == NodeRegistry::categoryName(NodeCategory::Effect))
                effects = a->menu();
        QVERIFY(effects);
        QStringList folders;
        int leaves = 0;
        for (QAction* a : effects->actions()) {
            if (a->menu())
                folders << a->text();
            else if (!a->isSeparator())
                ++leaves;
        }
        QVERIFY2(folders.contains(EffectRegistry::groupName(QStringLiteral("blur"))),
            qPrintable(folders.join(QLatin1Char(','))));
        QVERIFY(folders.size() >= 4);
        QVERIFY2(leaves < 10, "the built-in effects are all in a folder");
    }

    /// Spec 89.14: the Cut page tool bar folds into a "»" menu (a small minimum width), the
    /// Effects library keeps a width floor and the LUT browser tool row does not overlap.
    void spec89_14_smallScreens()
    {
        Fixture f;
        CutToolBar cut(f.ctx);
        QVERIFY(cut.findChild<QToolBar*>());
        QVERIFY2(cut.minimumSizeHint().width() < 400,
            qPrintable(QString::number(cut.minimumSizeHint().width())));
        cut.resize(300, 40);
        cut.show();
        QVERIFY(QTest::qWaitForWindowExposed(&cut));
        QVERIFY(cut.button(QStringLiteral("cut.smart_insert")));
        EffectsLibraryPanel effects(f.ctx);
        QVERIFY2(effects.minimumSizeHint().width() >= 200,
            qPrintable(QString::number(effects.minimumSizeHint().width())));
        f.window->setCurrentPage(QStringLiteral("color"));
        LutBrowser* luts = f.window->colorPage()->luts();
        luts->resize(220, 400);
        luts->show();
        QTest::qWait(50);
        auto* bar = luts->findChild<QWidget*>(QStringLiteral("LutToolBar"));
        auto* interpolation = luts->findChild<QComboBox*>(QStringLiteral("LutInterpolation"));
        QVERIFY(bar && interpolation);
        QVERIFY(bar->geometry().bottom() < interpolation->geometry().top());
        QVERIFY(interpolation->geometry().right() <= luts->width());
    }

    /// Spec 89.16: the Media Storage browser keeps a folder history; the mouse back / forward
    /// buttons step through it.
    void spec89_16_mediaStorageHistory()
    {
        Fixture f;
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString a = dir.filePath(QStringLiteral("a"));
        const QString b = dir.filePath(QStringLiteral("b"));
        QVERIFY(QDir().mkpath(a) && QDir().mkpath(b));
        MediaBrowserPanel panel(f.ctx);
        panel.resize(500, 400);
        panel.show();
        QVERIFY(QTest::qWaitForWindowExposed(&panel));
        panel.showFolder(a);
        panel.showFolder(b);
        const auto press = [&panel](Qt::MouseButton button) {
            QMouseEvent e(QEvent::MouseButtonPress, QPointF(10, 10), panel.mapToGlobal(QPointF(10, 10)),
                button, button, Qt::NoModifier);
            QCoreApplication::sendEvent(&panel, &e);
        };
        press(Qt::BackButton);
        QCOMPARE(panel.currentFolder(), a);
        press(Qt::BackButton);
        QCOMPARE(panel.currentFolder(), QDir::homePath());
        press(Qt::ForwardButton);
        QCOMPARE(panel.currentFolder(), a);
        // A new folder drops the forward entries.
        panel.showFolder(dir.path());
        press(Qt::ForwardButton);
        QCOMPARE(panel.currentFolder(), dir.path());
    }

    /// Spec 89.17: Clip Attributes has a Video frame rate override (a 60 fps file played as 24
    /// runs 2.5 times slower and clips added from it are 2.5 times longer) and an Alpha mode;
    /// both are written to the project only when set.
    void spec89_17_frameRateOverrideAndAlphaMode()
    {
        Fixture f;
        f.window->setCurrentPage(QStringLiteral("edit"));
        MediaItem item;
        item.path = QStringLiteral("/nonexistent/sixty.mov");
        item.name = QStringLiteral("sixty");
        item.info.valid = true;
        item.info.hasVideo = true;
        item.info.frameRate = Rational {60, 1};
        item.info.durationUs = 10'000'000; // 10 s
        item.info.width = 1920;
        item.info.height = 1080;
        const QString id = f.project.mediaPool()->addItem(item);
        TimelineController* tc = f.window->editPage()->timeline()->controller();
        const Rational fps = f.project.timeline()->data().fps;
        const int64_t plain = tc->makeMediaClips(id, 0, 0, 0, 0).at(0).clip.duration;
        QVERIFY(plain > 0);
        QCOMPARE(tc->makeMediaClips(id, 0, 0, 0, 0).at(0).clip.speed, 1.0);
        // The dialog offers both controls and returns them.
        const MediaItem* stored = f.project.mediaPool()->item(id);
        QVERIFY(stored);
        ClipAttributesDialog dialog(*stored, 1);
        QVERIFY(dialog.frameRateBox() && dialog.alphaModeBox());
        QVERIFY(!dialog.result().frameRate.isValid());
        const int at = dialog.frameRateBox()->findData(QPoint(24, 1));
        QVERIFY(at > 0);
        dialog.frameRateBox()->setCurrentIndex(at);
        dialog.alphaModeBox()->setCurrentIndex(
            dialog.alphaModeBox()->findData(int(AlphaMode::Premultiplied)));
        const ClipAttributes a = dialog.result();
        QCOMPARE(a.frameRate, (Rational {24, 1}));
        QCOMPARE(a.alphaMode, AlphaMode::Premultiplied);
        QVERIFY(a.affectsVideo());
        QCOMPARE(frameRateScale(a, Rational {60, 1}), 0.4);
        f.project.beginEdit(QStringLiteral("Clip Attributes"));
        QVERIFY(f.project.mediaPool()->setItemAttributes(id, a));
        f.project.endEdit();
        const ClipData clip = tc->makeMediaClips(id, 0, 0, 0, 0).at(0).clip;
        QCOMPARE(clip.speed, 0.4);
        QVERIFY(std::abs(double(clip.duration) / double(plain) - 2.5) < 0.01);
        // After 24 timeline frames (one second at 24 fps) 24 file frames (0.4 s) have passed.
        const int64_t us = clip.sourceTimeUsAt(clip.start + fps.num / fps.den, fps);
        QVERIFY2(std::abs(us - 400'000) < 2000, qPrintable(QString::number(us)));
        // Saved only when set, and read back.
        const QJsonObject json = serialization::attributesToJson(a);
        QVERIFY(json.contains(QStringLiteral("frameRate")));
        QCOMPARE(serialization::attributesFromJson(json), a);
        const QJsonObject none = serialization::attributesToJson(ClipAttributes {});
        QVERIFY(!none.contains(QStringLiteral("alphaMode")));
        QVERIFY(!none.contains(QStringLiteral("frameRate")));
    }

    /// Spec 89.18: Create New Timeline has Empty Timeline, Use Project Settings and the audio
    /// track type; one undo step.
    void spec89_18_createNewTimelineOptions()
    {
        Fixture f;
        f.window->setCurrentPage(QStringLiteral("edit"));
        TimelineController* tc = f.window->editPage()->timeline()->controller();
        bool providerAsked = false;
        tc->setMediaSelectionProvider([&providerAsked] {
            providerAsked = true;
            return QStringList();
        });
        tc->setNewTimelinePrompt([](const TimelineController::NewTimelineOptions& suggestion) {
            auto o = suggestion;
            o.name = QStringLiteral("Own");
            o.empty = false;
            o.useProjectSettings = false;
            o.width = 1280;
            o.height = 720;
            o.fps = Rational {25, 1};
            o.monoAudio = true;
            return std::optional<TimelineController::NewTimelineOptions>(o);
        });
        const int before = f.project.undoStack()->count();
        const quint64 uid = tc->newTimeline();
        QVERIFY(uid != 0);
        QVERIFY(providerAsked);
        const TimelineData& t = f.project.timeline()->data();
        QCOMPARE(t.name, QStringLiteral("Own"));
        QVERIFY(!t.useProjectSettings);
        QCOMPARE(t.width, 1280);
        QCOMPARE(t.height, 720);
        QCOMPARE(t.fps, (Rational {25, 1}));
        QVERIFY(t.audioTracks.at(0).mix.mono);
        QCOMPARE(f.project.undoStack()->count(), before + 1);
        // The dialog itself has the controls.
        bool hasControls = false;
        QTimer::singleShot(100, [&hasControls] {
            auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
            if (!dialog)
                return;
            hasControls = dialog->findChild<QCheckBox*>(QStringLiteral("EmptyTimeline"))
                && dialog->findChild<QCheckBox*>(QStringLiteral("UseProjectSettings"))
                && dialog->findChild<QComboBox*>(QStringLiteral("AudioTrackType"));
            dialog->reject();
        });
        timelinedialogs::askNewTimeline(nullptr, {}, Rational {24, 1});
        QVERIFY(hasControls);
    }

    void probeTabOrder()
    {
        Fixture f;
        QList<QWidget*> dialogs;
        QTemporaryDir dir;
        auto* prefs = new PreferencesDialog(nullptr);
        dialogs << prefs;
        dialogs << new ProjectSettingsDialog(&f.project);
        dialogs << new NewProjectDialog(QStringLiteral("My project"));
        dialogs << new NormalizeAudioDialog(&f.project, {});
        for (QWidget* d : dialogs) {
            d->show();
            QVERIFY(QTest::qWaitForWindowExposed(d));
            for (const QString& p : tabOrderProblems(d))
                qWarning("TABPROBE %s: %s", d->metaObject()->className(), qPrintable(p));
            if (auto* list = d->findChild<QListWidget*>()) {
                for (int row = 0; row < list->count(); ++row) {
                    list->setCurrentRow(row);
                    QTest::qWait(30);
                    for (const QString& p : tabOrderProblems(d))
                        qWarning("TABPROBE %s page %s: %s", d->metaObject()->className(),
                            qPrintable(list->item(row)->text()), qPrintable(p));
                }
            }
        }
        qDeleteAll(dialogs);
        f.window->resize(1600, 900);
        f.window->show();
        QVERIFY(QTest::qWaitForWindowExposed(f.window.get()));
        for (const char* page : {"view.page_edit", "view.page_color", "view.page_compositing",
                 "view.page_deliver", "view.page_audio"}) {
            f.action(page)->trigger();
            QTest::qWait(100);
            for (const QString& p : tabOrderProblems(f.window.get(), 60))
                qWarning("TABPROBE %s: %s", page, qPrintable(p));
        }
    }

    void probeKeyStealing()
    {
        Fixture f;
        f.window->resize(1600, 900);
        f.window->show();
        QVERIFY(QTest::qWaitForWindowExposed(f.window.get()));
        using K = QKeyCombination;
        const QList<QKeyCombination> keys {K(Qt::ControlModifier, Qt::Key_Z),
            K(Qt::ControlModifier | Qt::ShiftModifier, Qt::Key_Z),
            K(Qt::ControlModifier, Qt::Key_S), K(Qt::ControlModifier, Qt::Key_C),
            K(Qt::ControlModifier, Qt::Key_V), K(Qt::ControlModifier, Qt::Key_X),
            K(Qt::ControlModifier, Qt::Key_A), K(Qt::Key_Escape),
            K(Qt::ShiftModifier, Qt::Key_Delete), K(Qt::ShiftModifier, Qt::Key_Left),
            K(Qt::ControlModifier, Qt::Key_B), K(Qt::Key_Up), K(Qt::Key_Down), K(Qt::Key_Return),
            K(Qt::Key_F2), K(Qt::Key_Q), K(Qt::Key_W), K(Qt::Key_E), K(Qt::Key_N)};
        for (const char* page :
            {"view.page_media", "view.page_cut", "view.page_edit", "view.page_compositing",
                "view.page_color", "view.page_audio", "view.page_deliver"}) {
            f.action(page)->trigger();
            QTest::qWait(100);
            for (QWidget* w : f.window->findChildren<QWidget*>()) {
                if (!w->isVisible() || w->focusPolicy() == Qt::NoFocus || !w->isEnabled())
                    continue;
                if (qobject_cast<QLineEdit*>(w) || qobject_cast<QAbstractSpinBox*>(w)
                    || qobject_cast<QTextEdit*>(w) || qobject_cast<QPlainTextEdit*>(w)
                    || qobject_cast<QComboBox*>(w))
                    continue;
                QStringList stolen;
                for (const QKeyCombination& kc : keys) {
                    QKeyEvent e(QEvent::ShortcutOverride, kc.key(), kc.keyboardModifiers());
                    e.ignore();
                    w->setFocus();
                    QCoreApplication::sendEvent(w, &e);
                    if (e.isAccepted())
                        stolen << QKeySequence(kc).toString();
                }
                if (!stolen.isEmpty())
                    qWarning("STEALPROBE %s: %s '%s' takes %s", page, w->metaObject()->className(),
                        qPrintable(w->objectName()), qPrintable(stolen.join(' ')));
            }
        }
    }

    void probeKeyConflicts()
    {
        Fixture f;
        QHash<QString, QStringList> byKey;
        for (const QString& id : f.actions.ids())
            for (const QKeySequence& k : f.actions.shortcuts(id))
                byKey[k.toString()]
                    << id + QLatin1Char('[') + f.actions.shortcutScope(id) + QLatin1Char(']');
        for (auto it = byKey.cbegin(); it != byKey.cend(); ++it)
            if (it.value().size() > 1)
                qWarning("KEYPROBE %s: %s", qPrintable(it.key()), qPrintable(it.value().join(' ')));
    }

    void probeLayouts()
    {
        Fixture f;
        f.window->resize(1366, 768);
        f.window->show();
        QVERIFY(QTest::qWaitForWindowExposed(f.window.get()));
        for (const char* page :
            {"view.page_media", "view.page_cut", "view.page_edit", "view.page_compositing",
                "view.page_color", "view.page_audio", "view.page_deliver"}) {
            f.action(page)->trigger();
            QTest::qWait(150);
            QCoreApplication::processEvents();
            if (Page* pg = qEnvironmentVariableIsSet("KK_PROBE_ALL")
                    ? f.window->page(f.window->currentPageId())
                    : nullptr) {
                for (PanelId id :
                    {PanelId::MediaPool, PanelId::Effects, PanelId::EditIndex, PanelId::Mixer,
                        PanelId::Metadata, PanelId::Inspector, PanelId::Keyframes, PanelId::Nodes,
                        PanelId::Spline, PanelId::Gallery, PanelId::Clips, PanelId::ColorTimeline})
                    if (pg->hasPanel(id) && !pg->isPanelVisible(id)
                        && !(id == PanelId::Keyframes && qstrcmp(page, "view.page_edit") == 0))
                        pg->setPanelVisible(id, true);
            }
            QTest::qWait(150);
            for (const QString& p : textProblems(f.window.get()))
                qWarning("TEXTPROBE %s: %s", page, qPrintable(p));
            for (const QString& p : layoutProblems(f.window.get()))
                qWarning("PROBE %s: %s", page, qPrintable(p));
        }
    }
};

QTEST_MAIN(TestBugHunt12)
#include "test_bughunt12.moc"
