// SPDX-License-Identifier: GPL-3.0-or-later
// The Keep / Remove brush of Background Removal (spec 375): which strokes apply when, what they
// do to the matte, painting in the viewer (one undo step per stroke), brush size, and the
// strokes surviving save and load.
#include "core/EditOps.h"
#include "core/EffectRegistry.h"
#include "core/Project.h"
#include "core/SelectionModel.h"
#include "core/Timeline.h"
#include "core/VideoEffectKeys.h"
#include "matting/MatteStrokes.h"
#include "playback/PlaybackEngine.h"
#include "ui/common/ActionRegistry.h"
#include "ui/common/AppContext.h"
#include "ui/common/Resources.h"
#include "ui/common/StandardActions.h"
#include "ui/viewer/MatteBrushOverlay.h"
#include "ui/viewer/ViewerPanel.h"

#include <QKeyEvent>
#include <QMouseEvent>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>
#include <QUndoStack>
#include <QWheelEvent>

#include <cmath>
#include <memory>

using namespace kk;
using matting::BrushStroke;
namespace k = kk::fxkeys;

namespace {

BrushStroke stroke(BrushStroke::Tool tool, BrushStroke::Range range, int64_t timeUs, double x)
{
    BrushStroke s;
    s.tool = tool;
    s.range = range;
    s.timeUs = timeUs;
    s.size = 0.2;
    s.softness = 0.0;
    s.points = {{x, 0.5}};
    return s;
}

void send(QWidget* w, QEvent::Type type, QPointF p)
{
    QMouseEvent e(type, p, w->mapToGlobal(p),
        type == QEvent::MouseMove ? Qt::NoButton : Qt::LeftButton,
        type == QEvent::MouseButtonRelease ? Qt::NoButton : Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(w, &e);
}

} // namespace

class TestMatteBrush : public QObject
{
    Q_OBJECT
private slots:
    void initTestCase()
    {
        QStandardPaths::setTestModeEnabled(true);
        initResources();
    }

    void strokesAreSavedAsText()
    {
        const QVector<BrushStroke> strokes {
            stroke(BrushStroke::Tool::Keep, BrushStroke::Range::Frame, 40000, 0.25),
            stroke(BrushStroke::Tool::Erase, BrushStroke::Range::Clip, 80000, 0.75)};
        QCOMPARE(matting::strokesFromText(matting::strokesToText(strokes)), strokes);
        QVERIFY(matting::strokesToText({}).isEmpty());
        QVERIFY(matting::strokesFromText(QStringLiteral("not json")).isEmpty());
    }

    void strokesApplyOnTheirRange()
    {
        using R = BrushStroke::Range;
        const auto T = BrushStroke::Tool::Keep;
        const QVector<BrushStroke> s {stroke(T, R::UntilNext, 1000000, 0.2),
            stroke(T, R::Frame, 2000000, 0.5), stroke(T, R::Clip, 3000000, 0.8)};
        QCOMPARE(matting::activeStrokes(s, 0), (QVector<int> {2}));
        QCOMPARE(matting::activeStrokes(s, 1000000), (QVector<int> {0, 2}));
        QCOMPARE(matting::activeStrokes(s, 1900000), (QVector<int> {0, 2}));
        QCOMPARE(matting::activeStrokes(s, 2000000), (QVector<int> {1, 2}));
        QCOMPARE(matting::activeStrokes(s, 2100000), (QVector<int> {2}));
    }

    void strokesChangeTheMatte()
    {
        using R = BrushStroke::Range;
        QImage matte(100, 50, QImage::Format_Grayscale8);
        matte.fill(100);
        QVector<BrushStroke> s {stroke(BrushStroke::Tool::Keep, R::Clip, 0, 0.2),
            stroke(BrushStroke::Tool::Remove, R::Clip, 0, 0.8)};
        QImage out = matting::applyStrokes(matte, s, {0, 1});
        QCOMPARE(qGray(out.pixel(20, 25)), 255);
        QCOMPARE(qGray(out.pixel(80, 25)), 0);
        QCOMPARE(qGray(out.pixel(50, 25)), 100);
        QCOMPARE(qGray(matte.pixel(20, 25)), 100); // the model's matte is left alone
        // The eraser gives the model's answer back.
        s.push_back(stroke(BrushStroke::Tool::Erase, R::Clip, 0, 0.2));
        out = matting::applyStrokes(matte, s, {0, 1, 2});
        QCOMPARE(qGray(out.pixel(20, 25)), 100);
        QCOMPARE(qGray(out.pixel(80, 25)), 0);
        // A soft brush blends at its edge.
        s = {stroke(BrushStroke::Tool::Keep, R::Clip, 0, 0.5)};
        s[0].softness = 1.0;
        out = matting::applyStrokes(matte, s, {0});
        const int edge = qGray(out.pixel(57, 25));
        QVERIFY2(edge > 100 && edge < 255, qPrintable(QString::number(edge)));
    }

    void paintingInTheViewer()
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
        PlaybackEngine::Options options;
        options.noAudio = true;
        PlaybackEngine engine {std::move(options)};
        engine.setMediaPool(project.mediaPool());
        engine.setTimeline(project.timeline());
        ctx.playback = &engine;

        TimelineData tl = makeDefaultTimeline(QStringLiteral("Demo"), {25, 1}, 320, 180, 1, 1);
        ClipData c;
        c.id = tl.allocateId();
        c.kind = ClipKind::Solid;
        c.duration = 100;
        c.effects = {EffectRegistry::instance().createEffect(
            QLatin1String(fxid::BackgroundRemoval), tl.allocateId())};
        const quint64 clipId = c.id;
        const quint64 effectId = c.effects.first().id;
        tl.videoTracks[0].clips.push_back(c);
        project.timeline()->setData(tl);
        selection.setClips({clipId});
        auto saved = [&] {
            return matting::strokesFromText(
                editops::clipById(project.timeline()->data(), clipId)
                    ->effects.first()
                    .params.staticValue(k::BgStrokes)
                    .toString());
        };

        ViewerPanel viewer(ViewerPanel::Mode::Timeline, ctx);
        viewer.resize(700, 500);
        viewer.show();
        QVERIFY(QTest::qWaitForWindowExposed(&viewer));
        MatteBrushOverlay* overlay = viewer.matteBrushOverlay();
        QVERIFY(overlay);
        QVERIFY(!overlay->isPainting());
        MatteBrush brush;
        brush.clipId = clipId;
        brush.effectId = effectId;
        brush.tool = 1;
        selection.setMatteBrush(brush);
        QVERIFY(overlay->isPainting());

        const auto map = overlay->pictureToWidget();
        QVERIFY(map);
        QUndoStack* undo = project.undoStack();
        const int before = undo->index();
        send(overlay, QEvent::MouseButtonPress, map->map(QPointF(0.25, 0.5)));
        send(overlay, QEvent::MouseMove, map->map(QPointF(0.5, 0.5)));
        send(overlay, QEvent::MouseButtonRelease, map->map(QPointF(0.5, 0.5)));
        QCOMPARE(undo->index(), before + 1);
        QCOMPARE(saved().size(), 1);
        QCOMPARE(saved()[0].tool, BrushStroke::Tool::Remove);
        QCOMPARE(saved()[0].range, BrushStroke::Range::UntilNext);
        QVERIFY(std::abs(saved()[0].points.first().x() - 0.25) < 0.01);
        QVERIFY(std::abs(saved()[0].points.last().x() - 0.5) < 0.01);

        // A second stroke is a second step; undo takes back one stroke at a time.
        send(overlay, QEvent::MouseButtonPress, map->map(QPointF(0.75, 0.25)));
        send(overlay, QEvent::MouseButtonRelease, map->map(QPointF(0.75, 0.25)));
        QCOMPARE(saved().size(), 2);
        undo->undo();
        QCOMPARE(saved().size(), 1);
        undo->redo();
        QCOMPARE(saved().size(), 2);

        // Size: [ ] and the wheel.
        const double size = selection.matteBrush().size;
        QKeyEvent bigger(QEvent::KeyPress, Qt::Key_BracketRight, Qt::NoModifier);
        QCoreApplication::sendEvent(overlay, &bigger);
        QVERIFY(selection.matteBrush().size > size);
        const QPointF at = map->map(QPointF(0.5, 0.5));
        QWheelEvent wheel(at, overlay->mapToGlobal(at), {}, {0, -240}, Qt::NoButton,
            Qt::NoModifier, Qt::NoScrollPhase, false);
        QCoreApplication::sendEvent(overlay, &wheel);
        QVERIFY(selection.matteBrush().size < size);
        QCOMPARE(viewer.zoomFactor(), 0.0); // the wheel did not zoom

        // Save and load.
        QTemporaryDir dir;
        const QString path = dir.filePath(QStringLiteral("brush.kinoklip"));
        const QVector<BrushStroke> painted = saved();
        QVERIFY(project.save(path));
        Project loaded;
        QVERIFY(loaded.load(path));
        const auto* clip = editops::clipById(loaded.timeline()->data(), clipId);
        QVERIFY(clip);
        QCOMPARE(matting::strokesFromText(
                     clip->effects.first().params.staticValue(k::BgStrokes).toString()),
            painted);

        // Esc leaves the brush.
        QKeyEvent esc(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
        QCoreApplication::sendEvent(overlay, &esc);
        QVERIFY(!selection.matteBrush().isActive());
        QVERIFY(!overlay->isPainting());
    }
};

QTEST_MAIN(TestMatteBrush)
#include "test_mattebrush.moc"
