// SPDX-License-Identifier: GPL-3.0-or-later
// Mask, crop and transform as ordered effects, the UI side (GitHub issue 48, spec section 243):
// the Mask effect in the Inspector's effect stack (shape buttons, the mask rows, keyframes), the
// viewer handles of the Mask, Transform and Feathered Crop effects (one undo step per drag), and
// "Move to Effects" in the header menus of the Transform, Cropping and Masks sections (one undo
// step; the section is reset; the picture-giving order is kept).
#include "PanelTestUtils.h"
#include "app/Theme.h"
#include "core/EffectRegistry.h"
#include "core/Mask.h"
#include "core/ParamKeys.h"
#include "core/Timeline.h"
#include "core/VideoEffectKeys.h"
#include "ui/common/Resources.h"
#include "ui/effects/EffectActions.h"
#include "ui/inspector/InspectorPanel.h"
#include "ui/inspector/ParamGroupBox.h"
#include "ui/inspector/ValueField.h"
#include "ui/viewer/EffectOverlay.h"
#include "ui/viewer/MaskOverlay.h"
#include "ui/viewer/ViewerSurface.h"

#include <QAction>
#include <QApplication>
#include <QMouseEvent>
#include <QStandardPaths>
#include <QTabWidget>
#include <QTest>
#include <QToolButton>
#include <QUndoStack>

#include <memory>

using namespace kk;
using namespace kk::test;
namespace k = kk::fxkeys;

namespace {

const TrackRef kV1 {TrackType::Video, 0};

void drag(QWidget* w, QPointF from, QPointF to, Qt::KeyboardModifiers mods = {})
{
    auto send = [&](QEvent::Type type, QPointF p, Qt::MouseButton button, Qt::MouseButtons buttons) {
        QMouseEvent e(type, p, w->mapToGlobal(p), button, buttons, mods);
        QApplication::sendEvent(w, &e);
    };
    send(QEvent::MouseButtonPress, from, Qt::LeftButton, Qt::LeftButton);
    send(QEvent::MouseMove, (from + to) / 2, Qt::NoButton, Qt::LeftButton);
    send(QEvent::MouseMove, to, Qt::NoButton, Qt::LeftButton);
    send(QEvent::MouseButtonRelease, to, Qt::LeftButton, Qt::NoButton);
}

ParamGroupBox* groupTitled(InspectorPanel& panel, const QString& title)
{
    for (ParamGroupBox* g : panel.groups()) {
        if (g->title() == title)
            return g;
    }
    return nullptr;
}

/// A 320 x 180 timeline with one selected solid clip (content = the frame), a raster viewer
/// surface of 656 x 376 widget px (2 widget px per timeline px) with both overlays.
struct Rig
{
    PanelFixture f;
    std::unique_ptr<QWidget> host;
    ViewerSurface* surface = nullptr;
    EffectOverlay* effects = nullptr;
    MaskOverlay* masks = nullptr;
    quint64 clipId = 0;

    Rig()
    {
        f.project.timeline()->mutableData()
            = makeDefaultTimeline(QStringLiteral("t"), Rational {25, 1}, 320, 180, 2, 2);
        clipId = f.addClip(kV1, 0, 100, ClipKind::Solid);
        f.selection.selectClip(clipId);
        host = std::make_unique<QWidget>();
        surface = ViewerSurface::create(host.get());
        surface->setAspect(QSize(320, 180));
        surface->widget()->setGeometry(0, 0, 656, 376);
        masks = new MaskOverlay(f.ctx, surface);
        effects = new EffectOverlay(f.ctx, surface);
        host->resize(656, 376);
        host->show();
        QCoreApplication::processEvents();
    }
    /// Adds an effect of @p type to the clip (one undo step) and returns its id.
    quint64 addEffect(const char* type)
    {
        f.project.beginEdit(QStringLiteral("Add Effect"));
        TimelineData& data = f.project.timeline()->mutableData();
        ClipData* c = editops::clipById(data, clipId);
        const quint64 id = data.allocateId();
        c->effects.append(effectactions::newClipEffect(f.project, *c, QLatin1String(type), id));
        f.project.timeline()->notifyChanged();
        f.project.endEdit();
        return id;
    }
    const EffectInstance& effect(quint64 id) const
    {
        for (const EffectInstance& fx : f.clip(clipId)->effects) {
            if (fx.id == id)
                return fx;
        }
        static const EffectInstance none;
        return none;
    }
    int undoCount() const { return f.project.undoStack()->count(); }
};

} // namespace

class TestEffectStackUi : public QObject
{
    Q_OBJECT
private slots:
    void initTestCase()
    {
        QStandardPaths::setTestModeEnabled(true);
        initResources();
        theme::apply(*qApp);
    }

    // Issue 46: with the Shadertoy effect of a clip selected, dragging on the picture is its
    // mouse.
    void viewerFeedsTheShadertoyMouse()
    {
        Rig r;
        const quint64 fxId = r.addEffect(fxid::Shadertoy);
        r.f.selection.setActiveEffect(fxId);
        QVERIFY(r.effects->isEditing());
        const QTransform toWidget = *r.effects->contentToWidget();
        const int before = r.undoCount();
        drag(r.effects, toWidget.map(QPointF(-80, 45)), toWidget.map(QPointF(80, -45)));
        QCOMPARE(r.undoCount(), before + 1);
        const ParamSet& p = r.effect(fxId).params;
        QVERIFY(std::abs(p.value(k::ShadertoyClickX, 0, 0) - 25.0) < 0.5);
        QVERIFY(std::abs(p.value(k::ShadertoyClickY, 0, 0) - 25.0) < 0.5);
        QVERIFY(std::abs(p.value(k::ShadertoyMouseX, 0, 0) - 75.0) < 0.5);
        QVERIFY(std::abs(p.value(k::ShadertoyMouseY, 0, 0) - 75.0) < 0.5);
        QVERIFY(!p.staticValue(k::ShadertoyMouseDown).toBool());
    }

    void maskEffectInTheInspector()
    {
        PanelFixture f;
        const quint64 id = f.addClip(kV1, 0, 100, ClipKind::Solid);
        InspectorPanel panel(f.ctx);
        panel.resize(380, 900);
        f.selection.selectClip(id);
        // Added like any effect (library, Add Effect menu): the clip gets the effect.
        QCOMPARE(effectactions::applyEffect(f.project, {id}, QLatin1String(fxid::Mask)), 1);
        const EffectInstance& fx = f.clip(id)->effects.last();
        QCOMPARE(fx.type, QLatin1String(fxid::Mask));
        QVERIFY(fx.mask);
        // Half of the 1920 x 1080 picture, like a mask added in the Masks section.
        QCOMPARE(fx.mask->value(maskkeys::Width, 0), 960.0);
        QCOMPARE(fx.mask->value(maskkeys::Height, 0), 540.0);
        // The new effect is the one edited in the viewer.
        QCOMPARE(f.selection.activeMask(), fx.id);
        const quint64 fxId = fx.id;
        auto* ellipse = panel.findChild<QToolButton*>(
            QStringLiteral("mask-effect-shape:%1:ellipse").arg(fxId));
        QVERIFY(ellipse);
        QVERIFY(panel.findChild<QToolButton*>(QStringLiteral("mask-effect-shape:%1:rectangle").arg(fxId))
                    ->isChecked());
        const int before = f.project.undoStack()->count();
        ellipse->click();
        QCOMPARE(f.project.undoStack()->count(), before + 1);
        QCOMPARE(f.clip(id)->effects.last().mask->shape, MaskShape::Ellipse);
        QCOMPARE(f.clip(id)->effects.last().mask->id, fxId);
        // The rows of the mask: feather, invert, opacity.
        QVERIFY(panel.findChild<ValueField*>(QStringLiteral("value:") + maskkeys::FeatherOut));
        QVERIFY(panel.findChild<ValueField*>(QStringLiteral("value:") + maskkeys::Opacity));
        // A point shape has no size rows and is drawn in the viewer.
        panel.findChild<QToolButton*>(QStringLiteral("mask-effect-shape:%1:bezier").arg(fxId))->click();
        QCOMPARE(f.clip(id)->effects.last().mask->shape, MaskShape::Bezier);
        QVERIFY(!f.clip(id)->effects.last().mask->closed);
        QVERIFY(!panel.findChild<ValueField*>(QStringLiteral("value:") + maskkeys::Width));
        QCOMPARE(f.selection.activeMask(), fxId);
        // The effect stays one step to remove.
        f.project.undoStack()->undo();
        f.project.undoStack()->undo();
        f.project.undoStack()->undo();
        QVERIFY(f.clip(id)->effects.isEmpty());
        f.project.undoStack()->redo();
        QCOMPARE(f.clip(id)->effects.size(), 1);
    }

    void maskEffectHandlesInTheViewer()
    {
        Rig r;
        const quint64 fxId = r.addEffect(fxid::Mask);
        r.f.selection.setActiveMask(fxId);
        QVERIFY(r.masks->isEditing());
        QVERIFY(!r.effects->isEditing());
        const QTransform toWidget = *r.masks->contentToWidget();
        // The shape is half the picture, centred: drag from inside it.
        const double x0 = r.effect(fxId).mask->value(maskkeys::PosX, 0);
        const int before = r.undoCount();
        drag(r.masks, toWidget.map(QPointF(30, 20)),
            toWidget.map(QPointF(60, 20)));
        QCOMPARE(r.undoCount(), before + 1);
        QCOMPARE(r.effect(fxId).mask->value(maskkeys::PosX, 0), x0 + 30.0);
    }

    void transformEffectHandles()
    {
        Rig r;
        const quint64 fxId = r.addEffect(fxid::Transform);
        // Touching a parameter of the effect selects it; here the button does.
        r.f.selection.setActiveEffect(fxId);
        QVERIFY(r.effects->isEditing());
        QVERIFY(!r.masks->isEditing());
        const QTransform toWidget = *r.effects->contentToWidget();

        // Body: Position, from a point that is not the pivot at the centre.
        const int before = r.undoCount();
        drag(r.effects, toWidget.map(QPointF(50, 30)), toWidget.map(QPointF(90, 50)));
        QCOMPARE(r.undoCount(), before + 1);
        QCOMPARE(r.effect(fxId).params.value(k::OffsetX, 0), 40.0);
        QCOMPARE(r.effect(fxId).params.value(k::OffsetY, 0), 20.0);

        // Corner: Scale about the pivot (the pivot stays at the centre + position).
        const QPointF corner = *r.effects->handlePosition(2, 2);
        const QPointF pivot = *r.effects->handlePosition(4);
        drag(r.effects, corner, pivot + (corner - pivot) * 2.0);
        QCOMPARE(r.undoCount(), before + 2);
        QVERIFY(std::abs(r.effect(fxId).params.value(k::Scale, 0) - 200.0) < 0.5);

        // Rotate handle: a quarter turn clockwise puts the handle at the right of the pivot.
        const QPointF rot = *r.effects->handlePosition(3);
        const QPointF centre = *r.effects->handlePosition(1);
        const double radius = std::hypot(rot.x() - centre.x(), rot.y() - centre.y());
        drag(r.effects, rot, pivot + QPointF(radius, 0));
        QCOMPARE(r.undoCount(), before + 3);
        QVERIFY(std::abs(r.effect(fxId).params.value(k::Rotation, 0) - 90.0) < 0.5);

        // Pivot: the picture stays where it was drawn, only the pivot moves.
        const QTransform handles = *r.effects->contentToWidget();
        const QPointF cornerBefore = *r.effects->handlePosition(2, 0);
        drag(r.effects, *r.effects->handlePosition(4), *r.effects->handlePosition(4) + QPointF(40, 30));
        QCOMPARE(r.undoCount(), before + 4);
        QVERIFY(r.effect(fxId).params.value(k::CenterX, 0) != 0.0);
        const QPointF cornerAfter = *r.effects->handlePosition(2, 0);
        QVERIFY(std::abs(cornerBefore.x() - cornerAfter.x()) < 0.5);
        QVERIFY(std::abs(cornerBefore.y() - cornerAfter.y()) < 0.5);
        Q_UNUSED(handles);
        // One undo step per drag.
        for (int i = 0; i < 4; ++i)
            r.f.project.undoStack()->undo();
        QCOMPARE(r.effect(fxId).params.value(k::OffsetX, 0), 0.0);
    }

    void featheredCropHandles()
    {
        Rig r;
        const quint64 fxId = r.addEffect(fxid::FeatheredCrop);
        r.f.selection.setActiveEffect(fxId);
        QVERIFY(r.effects->isEditing());
        const int before = r.undoCount();
        // The left edge handle to a quarter of the width: Left = 25 %.
        const QTransform toWidget = *r.effects->contentToWidget();
        const QPointF edge = *r.effects->handlePosition(5, 3);
        drag(r.effects, edge, toWidget.map(QPointF(-80, 0)));
        QCOMPARE(r.undoCount(), before + 1);
        QVERIFY(std::abs(r.effect(fxId).params.value(k::Left, 0) - 25.0) < 0.5);
        // The bottom right corner: Right and Bottom at once.
        const QPointF corner = *r.effects->handlePosition(2, 2);
        drag(r.effects, corner, toWidget.map(QPointF(120, 45)));
        QCOMPARE(r.undoCount(), before + 2);
        QVERIFY(std::abs(r.effect(fxId).params.value(k::Right, 0) - 12.5) < 0.5);
        QVERIFY(std::abs(r.effect(fxId).params.value(k::Bottom, 0) - 25.0) < 0.5); // 45 of 180 px
        // A disabled effect has no handles.
        r.f.project.beginEdit(QStringLiteral("Disable"));
        editops::clipById(r.f.project.timeline()->mutableData(), r.clipId)->effects[0].enabled = false;
        r.f.project.timeline()->notifyChanged();
        r.f.project.endEdit();
        QVERIFY(!r.effects->isEditing());
    }

    void moveToEffectsMenuEntries()
    {
        PanelFixture f;
        const quint64 id = f.addClip(kV1, 0, 100, ClipKind::Solid);
        InspectorPanel panel(f.ctx);
        panel.resize(380, 900);
        f.selection.selectClip(id);
        auto entry = [&](const QString& group) -> QAction* {
            ParamGroupBox* g = groupTitled(panel, group);
            if (!g)
                return nullptr;
            for (QAction* a : g->headerMenuActions()) {
                if (a->objectName() == QLatin1String("move-to-effects"))
                    return a;
            }
            return nullptr;
        };
        QAction* transform = entry(QStringLiteral("Transform"));
        QAction* crop = entry(QStringLiteral("Cropping"));
        QAction* masks = entry(QStringLiteral("Masks"));
        QVERIFY(transform && crop && masks);
        QCOMPARE(transform->text(), QStringLiteral("Move to Effects"));
        // Nothing to move yet.
        QVERIFY(!transform->isEnabled() && !crop->isEnabled() && !masks->isEnabled());

        // Transform: values and a keyframe, one undo step, the section is reset.
        f.project.beginEdit(QStringLiteral("Edit"));
        ClipData* c = editops::clipById(f.project.timeline()->mutableData(), id);
        c->transform.setBase(keys::PosX, 120);
        c->transform.values[keys::Rotation].setKey(0, 0.0);
        c->transform.values[keys::Rotation].setKey(20, 45.0);
        c->transform.setBase(keys::CropL, 192);
        f.project.timeline()->notifyChanged();
        f.project.endEdit();
        transform = entry(QStringLiteral("Transform"));
        crop = entry(QStringLiteral("Cropping"));
        QVERIFY(transform->isEnabled() && crop->isEnabled());
        const int before = f.project.undoStack()->count();
        transform->trigger();
        QCOMPARE(f.project.undoStack()->count(), before + 1);
        const ClipData* after = f.clip(id);
        QCOMPARE(after->effects.size(), 1);
        QCOMPARE(after->effects[0].type, QLatin1String(fxid::Transform));
        QCOMPARE(after->effects[0].params.value(k::OffsetX, 0), 120.0);
        QCOMPARE(after->effects[0].params.values[k::Rotation].keys.size(), 2);
        QCOMPARE(after->transform.value(keys::PosX, 0), 0.0);
        QVERIFY(!after->transform.values.contains(keys::Rotation));
        // The new effect is on the Effects tab and its handles are on.
        QCOMPARE(f.selection.activeEffect(), after->effects[0].id);
        f.project.undoStack()->undo();
        QCOMPARE(f.clip(id)->transform.value(keys::PosX, 0), 120.0);
        QVERIFY(f.clip(id)->effects.isEmpty());
        f.project.undoStack()->redo();

        // Cropping: in front of the stack; the entry is disabled again afterwards.
        crop = entry(QStringLiteral("Cropping"));
        crop->trigger();
        QCOMPARE(f.clip(id)->effects.size(), 2);
        QCOMPARE(f.clip(id)->effects[0].type, QLatin1String(fxid::FeatheredCrop));
        QCOMPARE(f.clip(id)->effects[1].type, QLatin1String(fxid::Transform));
        QCOMPARE(f.clip(id)->effects[0].params.value(k::Left, 0), 10.0); // 192 of 1920
        QVERIFY(!entry(QStringLiteral("Cropping"))->isEnabled());

        // Masks: the section and one mask on its own.
        panel.findChild<QToolButton*>(QStringLiteral("add-mask:ellipse"))->click();
        panel.findChild<QToolButton*>(QStringLiteral("add-mask:rectangle"))->click();
        QCOMPARE(f.clip(id)->masks.size(), 2);
        const quint64 second = f.clip(id)->masks[1].id;
        ParamGroupBox* one = nullptr;
        for (ParamGroupBox* g : panel.groups()) {
            if (g->objectName() == QStringLiteral("mask-group:%1").arg(second))
                one = g;
        }
        QVERIFY(one);
        QAction* oneAction = nullptr;
        for (QAction* a : one->headerMenuActions()) {
            if (a->objectName() == QLatin1String("move-to-effects"))
                oneAction = a;
        }
        QVERIFY(oneAction);
        const int steps = f.project.undoStack()->count();
        oneAction->trigger();
        QCOMPARE(f.project.undoStack()->count(), steps + 1);
        QCOMPARE(f.clip(id)->masks.size(), 1);
        QCOMPARE(f.clip(id)->effects.last().type, QLatin1String(fxid::Mask));
        QCOMPARE(f.clip(id)->effects.last().mask->shape, MaskShape::Rectangle);
        entry(QStringLiteral("Masks"))->trigger();
        QVERIFY(f.clip(id)->masks.isEmpty());
        QCOMPARE(f.clip(id)->effects.size(), 4);
    }
};

QTEST_MAIN(TestEffectStackUi)
#include "test_effectstackui.moc"
