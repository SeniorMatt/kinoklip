// SPDX-License-Identifier: GPL-3.0-or-later
// Mask, crop and transform as ordered effects (GitHub issue 48, spec section 243), the data side:
// "Move to Effects" of the Transform, Cropping and Masks sections (values, keyframes, reset), the
// Mask effect's shape in the project file, an old project loading unchanged, ids and keyframe
// shifts of the shape inside an effect, and the keyframe paths that address it.
#include "CoreTestUtils.h"
#include "core/EditOps.h"
#include "core/EffectRegistry.h"
#include "core/KeyframeOps.h"
#include "core/Mask.h"
#include "core/MoveToEffects.h"
#include "core/ParamKeys.h"
#include "core/Serialization.h"
#include "core/VideoEffectKeys.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QTest>

using namespace kk;
using namespace kk::test;
namespace mv = kk::movetoeffects;
namespace k = kk::fxkeys;
namespace ko = kk::keyframeops;

namespace {

ClipData plainClip()
{
    ClipData c = mediaClip(0, 100);
    c.id = 1;
    return c;
}

TimelineData ids()
{
    TimelineData t = timeline();
    t.nextId = 100;
    return t;
}

} // namespace

class TestMoveToEffects : public QObject
{
    Q_OBJECT
private slots:
    void mask_effect_is_in_the_library()
    {
        const EffectDescriptor* d = EffectRegistry::instance().find(QLatin1String(fxid::Mask));
        QVERIFY(d);
        QCOMPARE(d->category, EffectCategory::VideoEffect);
        QCOMPARE(d->group, QLatin1String(effectgroups::Transform));
        const EffectInstance fx = EffectRegistry::instance().createEffect(QLatin1String(fxid::Mask), 7);
        QVERIFY(fx.mask.has_value());
        QCOMPARE(fx.mask->id, quint64(7));
        QCOMPARE(fx.mask->shape, MaskShape::Rectangle);
        // Other effects carry no shape.
        QVERIFY(!EffectRegistry::instance().createEffect(QStringLiteral("gaussian_blur"), 8).mask);
    }

    void transform_section_becomes_the_transform_effect()
    {
        TimelineData t = ids();
        ClipData c = plainClip();
        QVERIFY(!mv::hasContent(c, mv::Section::Transform));
        c.transform.setBase(keys::PosX, 40);
        c.transform.setBase(keys::PosY, -20);
        c.transform.setBase(keys::Rotation, 15);
        c.transform.setBase(keys::AnchorX, 10);
        c.transform.setBase(keys::ZoomX, 1.5);
        c.transform.setBase(keys::ZoomY, 1.5);
        c.transform.setStatic(keys::FlipH, true);
        c.transform.setBase(keys::CropL, 12); // Cropping is a section of its own: stays
        // An existing effect stays where it is; the transform acts last.
        c.effects.append(EffectRegistry::instance().createEffect(QStringLiteral("gaussian_blur"), 3));
        QVERIFY(mv::hasContent(c, mv::Section::Transform));
        const auto made = mv::move(c, mv::Section::Transform, t, {1920, 1080});
        QCOMPARE(made.size(), 1);
        QCOMPARE(c.effects.size(), 2);
        QCOMPARE(c.effects.first().type, QStringLiteral("gaussian_blur"));
        const EffectInstance& fx = c.effects.last();
        QCOMPARE(fx.id, made.first());
        QCOMPARE(fx.type, QLatin1String(fxid::Transform));
        QCOMPARE(fx.params.value(k::OffsetX, 0), 40.0);
        QCOMPARE(fx.params.value(k::OffsetY, 0), -20.0);
        QCOMPARE(fx.params.value(k::Rotation, 0), 15.0);
        QCOMPARE(fx.params.value(k::CenterX, 0), 10.0);
        QCOMPARE(fx.params.value(k::Scale, 0), 150.0);
        QVERIFY(fx.params.staticValue(k::LinkScale, false).toBool());
        QVERIFY(fx.params.staticValue(k::FlipH, false).toBool());
        QVERIFY(!fx.params.staticValue(k::FlipV, true).toBool());
        // The section is back at its defaults; the crop is untouched.
        QVERIFY(!mv::hasContent(c, mv::Section::Transform));
        QCOMPARE(c.transform.value(keys::PosX, 0), 0.0);
        QCOMPARE(c.transform.value(keys::ZoomX, 0), 1.0);
        QVERIFY(!c.transform.staticValue(keys::FlipH, false).toBool());
        QCOMPARE(c.transform.value(keys::CropL, 0), 12.0);
        // Nothing left to move: no second effect.
        QVERIFY(mv::move(c, mv::Section::Transform, t, {1920, 1080}).isEmpty());
        QCOMPARE(c.effects.size(), 2);
    }

    void transform_keyframes_and_separate_zoom_come_along()
    {
        TimelineData t = ids();
        ClipData c = plainClip();
        c.transform.values[keys::PosX].setKey(0, 0.0);
        c.transform.values[keys::PosX].setKey(50, 200.0, Interp::EaseInOut);
        c.transform.values[keys::ZoomX].setKey(0, 1.0);
        c.transform.values[keys::ZoomX].setKey(50, 2.0);
        c.transform.setBase(keys::ZoomY, 1.0);
        QVERIFY(mv::hasContent(c, mv::Section::Transform));
        mv::move(c, mv::Section::Transform, t, {});
        const EffectInstance& fx = c.effects.last();
        const AnimatedValue& x = fx.params.values[k::OffsetX];
        QCOMPARE(x.keys.size(), 2);
        QCOMPARE(x.keys.last().frame, int64_t(50));
        QCOMPARE(x.keys.last().value, 200.0);
        QCOMPARE(keyInterp(x.keys.last()), Interp::EaseInOut);
        const AnimatedValue& scale = fx.params.values[k::Scale];
        QCOMPARE(scale.keys.first().value, 100.0);
        QCOMPARE(scale.keys.last().value, 200.0);
        // Zoom X and Y differ: the effect scales them apart.
        QVERIFY(!fx.params.staticValue(k::LinkScale, true).toBool());
        QCOMPARE(fx.params.value(k::ScaleY, 50), 100.0);
        QVERIFY(!c.transform.values.contains(keys::PosX));
        QVERIFY(!c.transform.values.contains(keys::ZoomX));
    }

    void crop_section_becomes_a_feathered_crop_in_front()
    {
        TimelineData t = ids();
        ClipData c = plainClip();
        c.transform.setBase(keys::CropL, 192);
        c.transform.setBase(keys::CropB, 108);
        c.effects.append(EffectRegistry::instance().createEffect(QStringLiteral("gaussian_blur"), 3));
        QVERIFY(mv::hasContent(c, mv::Section::Cropping));
        // No source size, no conversion (percent of what?).
        QVERIFY(mv::move(c, mv::Section::Cropping, t, {}).isEmpty());
        QCOMPARE(c.transform.value(keys::CropL, 0), 192.0);
        const auto made = mv::move(c, mv::Section::Cropping, t, {1920, 1080});
        QCOMPARE(made.size(), 1);
        // The fixed crop acts on the source picture, before the effects: the new one is first.
        QCOMPARE(c.effects.first().id, made.first());
        QCOMPARE(c.effects.first().type, QLatin1String(fxid::FeatheredCrop));
        const EffectInstance& fx = c.effects.first();
        QCOMPARE(fx.params.value(k::Left, 0), 10.0); // 192 of 1920
        QCOMPARE(fx.params.value(k::Bottom, 0), 10.0); // 108 of 1080
        QCOMPARE(fx.params.value(k::Right, 0), 0.0);
        QCOMPARE(fx.params.value(k::Feather, 0), 0.0); // the fixed crop has a hard edge
        QVERIFY(!mv::hasContent(c, mv::Section::Cropping));
    }

    void masks_become_mask_effects_with_their_keyframes()
    {
        TimelineData t = ids();
        ClipData c = plainClip();
        MaskData a = makeMask(MaskShape::Ellipse, 21, QSizeF(200, 100));
        a.params.values[maskkeys::PosX].setKey(0, 0.0);
        a.params.values[maskkeys::PosX].setKey(40, 80.0);
        a.invert = true;
        a.mode = MaskMode::Subtract;
        MaskData b = makeMask(MaskShape::Polygon, 22, {});
        b.closed = true;
        b.path.setShape(0, {MaskPoint {0, 0}, MaskPoint {100, 0}, MaskPoint {50, 80}});
        b.enabled = false;
        c.masks = {a, b};
        c.effects.append(EffectRegistry::instance().createEffect(QStringLiteral("gaussian_blur"), 3));

        // One mask on its own.
        const quint64 first = mv::moveMask(c, 21, t);
        QVERIFY(first != 0);
        QCOMPARE(c.masks.size(), 1);
        QCOMPARE(c.effects.last().id, first);
        QCOMPARE(c.effects.last().type, QLatin1String(fxid::Mask));
        const MaskData& moved = *c.effects.last().mask;
        QCOMPARE(moved.id, first);
        QCOMPARE(moved.shape, MaskShape::Ellipse);
        QVERIFY(moved.invert);
        QCOMPARE(moved.mode, MaskMode::Subtract);
        QCOMPARE(moved.params.values[maskkeys::PosX].keys.size(), 2);
        QCOMPARE(moved.value(maskkeys::PosX, 40), 80.0);
        QVERIFY(c.effects.last().enabled);
        QCOMPARE(mv::moveMask(c, 999, t), quint64(0));

        // The whole section: the rest, a disabled mask makes a disabled effect.
        const auto rest = mv::move(c, mv::Section::Masks, t, {});
        QCOMPARE(rest.size(), 1);
        QVERIFY(c.masks.isEmpty());
        QVERIFY(!c.effects.last().enabled);
        QCOMPARE(c.effects.last().mask->shape, MaskShape::Polygon);
        QCOMPARE(c.effects.last().mask->path.pointCount(), qsizetype(3));
        QVERIFY(!mv::hasContent(c, mv::Section::Masks));
    }

    void the_shape_is_saved_and_loaded_with_the_effect()
    {
        TimelineData t = ids();
        ClipData c = plainClip();
        EffectInstance fx
            = EffectRegistry::instance().createEffect(QLatin1String(fxid::Mask), t.allocateId());
        fx.mask = makeMask(MaskShape::Bezier, fx.id, {});
        fx.mask->closed = true;
        fx.mask->path.setShape(0, {MaskPoint {0, 0, 0, 0, 20, 0}, MaskPoint {100, 0}, MaskPoint {50, 80}});
        fx.mask->params.setBase(maskkeys::FeatherOut, 6);
        fx.mask->params.values[maskkeys::PosX].setKey(0, -10.0);
        fx.mask->params.values[maskkeys::PosX].setKey(20, 30.0);
        fx.mask->invert = true;
        c.effects.append(fx);
        c.effects.append(EffectRegistry::instance().createEffect(QStringLiteral("gaussian_blur"), t.allocateId()));
        const QJsonObject json = serialization::clipToJson(c);
        const ClipData back = serialization::clipFromJson(
            QJsonDocument::fromJson(QJsonDocument(json).toJson()).object());
        QCOMPARE(back.effects.size(), 2);
        QCOMPARE(back.effects[0], c.effects[0]);
        QVERIFY(back.effects[0].mask.has_value());
        QCOMPARE(back.effects[0].mask->id, back.effects[0].id);
        QCOMPARE(back.effects[0].mask->shape, MaskShape::Bezier);
        QVERIFY(back.effects[0].mask->invert);
        QCOMPARE(back.effects[0].mask->path.pointCount(), qsizetype(3));
        QVERIFY(!back.effects[1].mask);
        // Other effects add nothing to the file.
        const QJsonArray effects = json.value(QStringLiteral("effects")).toArray();
        QVERIFY(effects[0].toObject().contains(QStringLiteral("mask")));
        QVERIFY(!effects[1].toObject().contains(QStringLiteral("mask")));
    }

    void an_old_project_loads_unchanged()
    {
        // A clip written before the effect existed: effects with no "mask", an old Transform
        // effect without Link Scale / Scale Y / flips, clip masks as ever.
        const QByteArray old = R"({
            "id": 5, "kind": "media", "mediaId": "m", "start": 0, "duration": 50,
            "effects": [
              {"id": 6, "type": "transform", "enabled": true,
               "params": {"values": {"offsetX": {"base": 12}, "scale": {"base": 150}}}},
              {"id": 7, "type": "gaussian_blur", "enabled": true, "params": {}}],
            "masks": [{"id": 8, "shape": "ellipse", "mode": "add",
                       "params": {"values": {"width": {"base": 100}}}}]
        })";
        const ClipData c = serialization::clipFromJson(QJsonDocument::fromJson(old).object());
        QCOMPARE(c.effects.size(), 2);
        QVERIFY(!c.effects[0].mask && !c.effects[1].mask);
        QCOMPARE(c.masks.size(), 1);
        QCOMPARE(c.effects[0].params.value(k::Scale, 0), 150.0);
        // The new parameters are absent: the descriptor defaults (linked, no flips) apply.
        QVERIFY(c.effects[0].params.staticValue(k::LinkScale, true).toBool());
        QVERIFY(!c.effects[0].params.staticValue(k::FlipH, false).toBool());
        // And it is written back the way it was: no "mask" key appears.
        const QJsonObject out = serialization::clipToJson(c);
        for (const QJsonValue& e : out.value(QStringLiteral("effects")).toArray())
            QVERIFY(!e.toObject().contains(QStringLiteral("mask")));
    }

    void ids_and_keys_of_the_shape_follow_the_effect()
    {
        TimelineData d = timeline();
        ClipData c = mediaClip(10, 100);
        EffectInstance fx
            = EffectRegistry::instance().createEffect(QLatin1String(fxid::Mask), d.allocateId());
        fx.mask->params.values[maskkeys::PosX].setKey(5, 1.0);
        fx.mask->params.values[maskkeys::PosX].setKey(25, 9.0);
        const quint64 id = fx.id;
        c.effects.append(fx);
        const quint64 clipId = editops::overwriteClip(d, kV1, c);
        ClipData* in = editops::clipById(d, clipId);
        QVERIFY(in);

        // The keyframe paths find the shape under the effect's id.
        const QString path = ko::maskPath(id, maskkeys::PosX);
        QVERIFY(ko::findValue(*in, path));
        QCOMPARE(ko::findValue(*in, path)->keys.size(), 2);
        QVERIFY(ko::findMask(*in, id));
        QVERIFY(ko::findValue(*in, ko::maskPath(id, maskkeys::Shape)));
        bool listed = false;
        for (const auto& p : ko::animatedParams(*in))
            listed = listed || p.path == path;
        QVERIFY(listed);

        // Trimming the head moves the shape's keys with the clip's content (clip-local frames).
        editops::trimHead(d, clipId, 4, false);
        in = editops::clipById(d, clipId);
        QCOMPARE(in->effects[0].mask->params.values[maskkeys::PosX].keys.first().frame, int64_t(1));

        // A split gives the right piece an effect of its own: new effect id, shape id follows.
        const QVector<quint64> right = editops::splitClips(d, {clipId}, in->start + 30);
        QCOMPARE(right.size(), 1);
        const ClipData* rc = editops::clipById(d, right.first());
        QVERIFY(rc);
        QVERIFY(rc->effects[0].id != id);
        QCOMPARE(rc->effects[0].mask->id, rc->effects[0].id);
        QVERIFY(ko::findMask(*rc, rc->effects[0].id));
        QVERIFY(!ko::findMask(*rc, id));
        // The left piece keeps its own.
        QVERIFY(ko::findMask(*editops::clipById(d, clipId), id));

        // A new id for the effect is a new id for its shape.
        EffectInstance e2 = fx;
        e2.setId(555);
        QCOMPARE(e2.mask->id, quint64(555));
    }
};

QTEST_GUILESS_MAIN(TestMoveToEffects)
#include "test_movetoeffects.moc"
