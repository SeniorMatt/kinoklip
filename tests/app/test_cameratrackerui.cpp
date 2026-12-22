// SPDX-License-Identifier: GPL-3.0-or-later
// Spec 305 in the window: the Camera Tracker's Inspector panel and viewer points. Solve runs in
// the background and is one undo step, points are selected and deleted in the viewer, Export is
// one undo step.
#include "app/MainWindow.h"
#include "app/pages/CompositingPage.h"
#include "../compositing/CameraScenes.h"
#include "compositing/tracking/camera/CameraExport.h"
#include "core/EditOps.h"
#include "core/NodeRegistry.h"
#include "core/Project.h"
#include "core/SelectionModel.h"
#include "core/Timeline.h"
#include "ui/common/ActionRegistry.h"
#include "ui/common/AppContext.h"
#include "ui/common/StandardActions.h"
#include "ui/comp/CameraTrackerPanel.h"
#include "ui/comp/CompSession.h"
#include "ui/comp/CompViewer.h"
#include "ui/comp/CompViewerOverlay.h"

#include <QApplication>
#include <QMouseEvent>
#include <QTest>
#include <QUndoStack>

#include <memory>

using namespace kk;
using namespace kk::test;

class TestCameraTrackerUi : public QObject
{
    Q_OBJECT
private slots:
    void solveSelectDeleteAndExport()
    {
        Project project;
        SelectionModel selection;
        ActionRegistry actions;
        AppContext ctx;
        actions.loadDefaultKeymap();
        registerStandardActions(actions);
        ctx.project = &project;
        ctx.selection = &selection;
        ctx.actions = &actions;
        ClipData clip;
        clip.kind = ClipKind::Solid;
        clip.name = QStringLiteral("Plate");
        clip.duration = kShotFrames;
        project.beginEdit(QStringLiteral("Add Clip"));
        editops::overwriteClip(project.timeline()->mutableData(), TrackRef {TrackType::Video, 0}, clip);
        project.endEdit();
        MainWindowOptions options;
        options.autosave = false;
        options.restoreLayout = false;
        options.saveLayout = false;
        MainWindow window(ctx, options);
        window.resize(1800, 1000);
        window.show();
        (void)QTest::qWaitForWindowExposed(&window);
        actions.action("view.page_compositing")->trigger();
        QCoreApplication::processEvents();

        CompositingPage* page = window.compositingPage();
        CompSession* session = page->session();
        for (const CompNode& n : session->composition().nodes)
            if (n.name == QStringLiteral("MediaIn1"))
                session->setSelection({n.id});
        const quint64 id = session->addNode(nodetypes::CameraTracker);
        QVERIFY(id);
        camtrack::CameraData data;
        data.tracks = syntheticTracks(Motion::Orbit);
        session->edit(QStringLiteral("Tracks"), [&](Composition& c) {
            camtrack::storeData(*c.node(id), data, true);
            return true;
        });
        session->setSelection({id});
        session->setViewerNode(1, id);
        QCoreApplication::processEvents();
        auto* panel = window.findChild<CameraTrackerPanel*>();
        QVERIFY(panel);
        panel->setNode(id);
        const auto stored = [&] { return *camtrack::nodeData(*session->composition().node(id)); };
        const auto steps = [&] { return project.undoStack()->count(); };

        int before = steps();
        QVERIFY(panel->solve());
        QVERIFY(panel->isRunning());
        QTRY_VERIFY_WITH_TIMEOUT(!panel->isRunning(), 120000);
        QCOMPARE(steps(), before + 1);
        QVERIFY(stored().solve.ok());
        QVERIFY2(panel->statusText().contains(QStringLiteral("px")), qPrintable(panel->statusText()));

        CompViewerOverlay* overlay = page->viewer(1)->controls();
        QVERIFY(overlay->hasControls());
        const auto send = [&](QEvent::Type type, QPointF p, Qt::MouseButton b, Qt::MouseButtons bs) {
            QMouseEvent e(type, p, overlay->mapToGlobal(p), b, bs, Qt::NoModifier);
            QApplication::sendEvent(overlay, &e);
        };
        const QPointF corner(overlay->width() - 1, overlay->height() - 1);
        send(QEvent::MouseButtonPress, {0, 0}, Qt::LeftButton, Qt::LeftButton);
        send(QEvent::MouseMove, corner / 2, Qt::NoButton, Qt::LeftButton);
        send(QEvent::MouseButtonRelease, corner / 2, Qt::LeftButton, Qt::NoButton);
        const qsizetype selected = session->trackSelection().size();
        QVERIFY(selected > 3);
        const size_t tracks = stored().tracks.tracks.size();
        before = steps();
        QKeyEvent del(QEvent::KeyPress, Qt::Key_Delete, Qt::NoModifier);
        QApplication::sendEvent(overlay, &del);
        QCOMPARE(steps(), before + 1);
        QCOMPARE(stored().tracks.tracks.size(), tracks - size_t(selected));
        QVERIFY(session->composition().node(id)); // the node itself stays

        const Composition plain = session->composition();
        before = steps();
        QVERIFY(panel->exportScene());
        QCOMPARE(steps(), before + 1);
        QCOMPARE(session->composition().nodes.size(), plain.nodes.size() + 5);
        project.undoStack()->undo();
        QCoreApplication::processEvents();
        QCOMPARE(session->composition().nodes.size(), plain.nodes.size());
    }
};

QTEST_MAIN(TestCameraTrackerUi)
#include "test_cameratrackerui.moc"
