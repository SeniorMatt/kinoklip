// SPDX-License-Identifier: GPL-3.0-or-later
// Mask, crop and transform as ordered effects (GitHub issue 48, spec section 243): the clip's
// effects apply in stack order, so Transform then Mask differs from Mask then Transform and Crop
// then Blur from Blur then Crop; reordering the stack (what the Inspector's arrows and a drag do)
// changes the result; "Move to Effects" gives the picture the fixed sections gave.
#include "RenderTestUtil.h"
#include "core/EffectRegistry.h"
#include "core/Mask.h"
#include "core/MoveToEffects.h"
#include "core/VideoEffectKeys.h"
#include "render/Compositor.h"

#include <QTest>

#include <memory>

using namespace kk;
using namespace kk::test;

namespace {

constexpr int kW = 320;
constexpr int kH = 180;
namespace k = fxkeys;

/// One red Solid clip covering the frame (content 320 x 180, centre (160, 90)).
TimelineData redTimeline()
{
    TimelineData tl = emptyTimeline(kW, kH);
    addClip(tl, TrackType::Video, 0, solidClip(tl, QColor(255, 0, 0), 0, 50));
    return tl;
}

ClipData& theClip(TimelineData& tl)
{
    return tl.videoTracks[0].clips[0];
}

EffectInstance fx(TimelineData& tl, const char* type,
    std::initializer_list<std::pair<const QString, double>> values = {})
{
    EffectInstance e = EffectRegistry::instance().createEffect(QLatin1String(type), tl.allocateId());
    for (const auto& [key, v] : values)
        e.params.setBase(key, v);
    return e;
}

/// A Mask effect keeping the left half of the picture (x 0..160).
EffectInstance leftHalfMask(TimelineData& tl)
{
    EffectInstance e = fx(tl, fxid::Mask);
    e.mask = makeMask(MaskShape::Rectangle, e.id, QSizeF(160, 180));
    e.mask->params.setBase(maskkeys::PosX, -80);
    return e;
}

int alpha(const QImage& image, int x, int y)
{
    return px(image, x, y).a;
}

} // namespace

class TestEffectOrder : public QObject
{
    Q_OBJECT
    std::unique_ptr<Compositor> m_gpu;

    QImage render(const TimelineData& tl) { return m_gpu->renderImage(snap(tl), 0); }

private slots:
    void initTestCase()
    {
        m_gpu = std::make_unique<Compositor>();
        qInfo("GPU compositor: %s", qPrintable(m_gpu->backendDescription()));
    }
    void cleanupTestCase() { m_gpu.reset(); }

    /// The Mask effect cuts with the same shapes as a clip mask.
    void maskEffectMasks()
    {
        if (!m_gpu->isGpu())
            QSKIP("no OpenGL");
        TimelineData tl = redTimeline();
        theClip(tl).effects.append(leftHalfMask(tl));
        const QImage img = render(tl);
        QVERIFY2(near(px(img, 40, 90), 255, 0, 0, 255, 1), describe(px(img, 40, 90)));
        QCOMPARE(alpha(img, 280, 90), 0);
        // Invert flips it; opacity 50 % halves the kept side.
        theClip(tl).effects[0].mask->invert = true;
        const QImage inverted = render(tl);
        QCOMPARE(alpha(inverted, 40, 90), 0);
        QVERIFY(near(px(inverted, 280, 90), 255, 0, 0, 255, 1));
        theClip(tl).effects[0].mask->invert = false;
        theClip(tl).effects[0].mask->params.setBase(maskkeys::Opacity, 50);
        const int half = alpha(render(tl), 40, 90);
        QVERIFY2(half > 120 && half < 136, QByteArray::number(half));
        // Disabled: the picture is whole.
        theClip(tl).effects[0].enabled = false;
        QCOMPARE(alpha(render(tl), 280, 90), 255);
    }

    /// Issue 48: Mask effects next to each other combine by their modes (two Add masks show both
    /// shapes, Subtract cuts the second out, Intersect keeps the overlap); a Mask effect after
    /// another effect still masks what that left.
    void maskEffectsCombine()
    {
        if (!m_gpu->isGpu())
            QSKIP("no OpenGL");
        const auto box = [](TimelineData& tl, double cx, MaskMode mode) {
            EffectInstance e = fx(tl, fxid::Mask);
            e.mask = makeMask(MaskShape::Rectangle, e.id, QSizeF(100, 100));
            e.mask->params.setBase(maskkeys::PosX, cx);
            e.mask->mode = mode;
            return e;
        };
        // Left box x 60..160 (cx -50), right box x 110..210 (cx 0 -> 110..210); overlap 110..160.
        const auto build = [&](MaskMode second) {
            TimelineData tl = redTimeline();
            theClip(tl).effects.append(box(tl, -50, MaskMode::Add));
            theClip(tl).effects.append(box(tl, 0, second));
            return render(tl);
        };
        QImage add = build(MaskMode::Add);
        QCOMPARE(alpha(add, 80, 90), 255); // only the first shape
        QCOMPARE(alpha(add, 135, 90), 255); // both
        QCOMPARE(alpha(add, 190, 90), 255); // only the second shape
        QCOMPARE(alpha(add, 20, 90), 0);
        QCOMPARE(alpha(add, 280, 90), 0);
        QImage sub = build(MaskMode::Subtract);
        QCOMPARE(alpha(sub, 80, 90), 255);
        QCOMPARE(alpha(sub, 135, 90), 0);
        QCOMPARE(alpha(sub, 190, 90), 0);
        QImage inter = build(MaskMode::Intersect);
        QCOMPARE(alpha(inter, 80, 90), 0);
        QCOMPARE(alpha(inter, 135, 90), 255);
        QCOMPARE(alpha(inter, 190, 90), 0);
    }

    /// Transform then Mask is not Mask then Transform, and swapping the two in the stack (the
    /// Inspector's up / down arrows, QVector::move) swaps the results.
    void transformAndMaskOrder()
    {
        if (!m_gpu->isGpu())
            QSKIP("no OpenGL");
        TimelineData a = redTimeline();
        theClip(a).effects.append(fx(a, fxid::Transform, {{k::OffsetX, 100.0}}));
        theClip(a).effects.append(leftHalfMask(a));
        const QImage transformFirst = render(a);
        // Moved 100 px right (red from x 100), then only x < 160 kept.
        QCOMPARE(alpha(transformFirst, 50, 90), 0);
        QVERIFY(near(px(transformFirst, 130, 90), 255, 0, 0, 255, 1));
        QCOMPARE(alpha(transformFirst, 200, 90), 0);

        TimelineData b = redTimeline();
        theClip(b).effects.append(leftHalfMask(b));
        theClip(b).effects.append(fx(b, fxid::Transform, {{k::OffsetX, 100.0}}));
        const QImage maskFirst = render(b);
        // x < 160 kept first, then moved 100 px right: red from 100 to 260.
        QCOMPARE(alpha(maskFirst, 50, 90), 0);
        QVERIFY(near(px(maskFirst, 130, 90), 255, 0, 0, 255, 1));
        QVERIFY(near(px(maskFirst, 200, 90), 255, 0, 0, 255, 1));
        QCOMPARE(alpha(maskFirst, 290, 90), 0);
        QVERIFY(transformFirst != maskFirst);

        // The same stack with its two effects swapped renders the other picture.
        theClip(a).effects.move(0, 1);
        QCOMPARE(render(a), maskFirst);
        theClip(a).effects.move(1, 0);
        QCOMPARE(render(a), transformFirst);
    }

    /// Crop then Blur keeps a soft cut edge; Blur then Crop cuts the blurred picture hard.
    void cropAndBlurOrder()
    {
        if (!m_gpu->isGpu())
            QSKIP("no OpenGL");
        auto stack = [&](bool cropFirst) {
            TimelineData tl = redTimeline();
            EffectInstance crop = fx(tl, fxid::FeatheredCrop, {{k::Left, 50.0}, {k::Feather, 0.0}});
            EffectInstance blur = fx(tl, "gaussian_blur", {{QStringLiteral("radius"), 12.0}});
            if (cropFirst)
                theClip(tl).effects = {crop, blur};
            else
                theClip(tl).effects = {blur, crop};
            return tl;
        };
        TimelineData cropBlur = stack(true);
        TimelineData blurCrop = stack(false);
        const QImage soft = render(cropBlur);
        const QImage hard = render(blurCrop);
        // The kept side starts at x = 160. Five pixels inside, the blurred cut is still thin.
        const int softEdge = alpha(soft, 165, 90);
        const int hardEdge = alpha(hard, 165, 90);
        QVERIFY2(softEdge < 235, QByteArray::number(softEdge));
        QVERIFY2(hardEdge > 250, QByteArray::number(hardEdge));
        QVERIFY(soft != hard);
        // And the soft one reaches over the cut into the cropped half.
        QVERIFY(alpha(soft, 155, 90) > 0);
        QCOMPARE(alpha(hard, 155, 90), 0);
        // Swapping the stack order swaps the pictures.
        theClip(cropBlur).effects.move(0, 1);
        QCOMPARE(render(cropBlur), hard);
    }

    /// "Move to Effects": the Transform section becomes the Transform effect and the picture
    /// stays the same; the section is reset.
    void moveTransformKeepsThePicture()
    {
        if (!m_gpu->isGpu())
            QSKIP("no OpenGL");
        TimelineData fixed = redTimeline();
        theClip(fixed).transform.setBase(keys::PosX, 40);
        theClip(fixed).transform.setBase(keys::ZoomX, 0.5);
        theClip(fixed).transform.setBase(keys::ZoomY, 0.5);
        const QImage before = render(fixed);
        TimelineData moved = fixed;
        const auto made = movetoeffects::move(theClip(moved), movetoeffects::Section::Transform,
            moved, QSizeF(kW, kH));
        QCOMPARE(made.size(), 1);
        QVERIFY(!movetoeffects::hasContent(theClip(moved), movetoeffects::Section::Transform));
        QCOMPARE(theClip(moved).effects.last().type, QLatin1String(fxid::Transform));
        const QImage after = render(moved);
        // The solid is now centred at x 200, 160 x 90: x 120..280, y 45..135.
        for (const QImage* img : {&before, &after}) {
            QVERIFY(near(px(*img, 200, 90), 255, 0, 0, 255, 2));
            QVERIFY(near(px(*img, 130, 50), 255, 0, 0, 255, 2));
            QCOMPARE(alpha(*img, 110, 90), 0);
            QCOMPARE(alpha(*img, 290, 90), 0);
            QCOMPARE(alpha(*img, 200, 30), 0);
            QCOMPARE(alpha(*img, 200, 150), 0);
        }
    }

    /// A clip mask moved to the effects masks the same pixels.
    void moveMaskKeepsThePicture()
    {
        if (!m_gpu->isGpu())
            QSKIP("no OpenGL");
        TimelineData fixed = redTimeline();
        MaskData m = makeMask(MaskShape::Ellipse, fixed.allocateId(), QSizeF(200, 100));
        m.params.setBase(maskkeys::PosX, -40);
        theClip(fixed).masks.append(m);
        const QImage before = render(fixed);
        TimelineData moved = fixed;
        const auto made = movetoeffects::move(theClip(moved), movetoeffects::Section::Masks, moved, {});
        QCOMPARE(made.size(), 1);
        QVERIFY(theClip(moved).masks.isEmpty());
        const QImage after = render(moved);
        QCOMPARE(before.size(), after.size());
        for (const QPoint p : {QPoint(120, 90), QPoint(40, 90), QPoint(10, 10), QPoint(250, 90)})
            QCOMPARE(alpha(after, p.x(), p.y()), alpha(before, p.x(), p.y()));
        QVERIFY(alpha(after, 120, 90) == 255 && alpha(after, 250, 90) == 0);
    }
};

int main(int argc, char** argv)
{
    return kk::test::glTestMain<TestEffectOrder>(argc, argv);
}

#include "test_effectorder.moc"
