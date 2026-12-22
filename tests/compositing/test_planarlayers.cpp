// SPDX-License-Identifier: GPL-3.0-or-later
// Tests of the Planar Tracker's spline layers and surface (spec 348): the stored form, the
// matte with occlusion, the motion choices against known motion, corrections and the outputs.
#include "../render/RenderTestUtil.h"
#include "compositing/tracking/PlanarLayers.h"
#include "compositing/tracking/PlanarTracker.h"
#include "compositing/tracking/TrackStore.h"
#include "compositing/tracking/TrackerRunner.h"
#include "core/CompOps.h"
#include "core/NodeRegistry.h"
#include "render/CompMath.h"
#include "render/Compositor.h"

#include <QPainter>
#include <QSignalSpy>
#include <QTest>
#include <QTransform>

#include <cmath>

using namespace kk;
using namespace kk::test;
using namespace kk::tracking;
namespace co = kk::compops;
namespace compmath = kk::render::compmath;

namespace {

constexpr int kW = 320;
constexpr int kH = 200;

/// Smooth random texture, the same for the same seed.
QImage texture(int seed)
{
    QImage small(kW / 5, kH / 5, QImage::Format_ARGB32_Premultiplied);
    uint32_t state = uint32_t(seed) * 2654435761u + 1;
    for (int y = 0; y < small.height(); ++y) {
        for (int x = 0; x < small.width(); ++x) {
            state = state * 1664525u + 1013904223u;
            const int v = int(state >> 24);
            small.setPixel(x, y, qRgb(v, v, v));
        }
    }
    return small.scaled(kW, kH, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
}

QImage moved(const QImage& picture, const QTransform& by)
{
    QImage out(picture.size(), picture.format());
    out.fill(Qt::black);
    QPainter p(&out);
    p.setRenderHint(QPainter::SmoothPixmapTransform);
    p.setTransform(by);
    p.drawImage(0, 0, picture);
    return out;
}

/// A shape given in picture pixels (y down).
PlanarLayer shape(const QVector<QPointF>& pixels)
{
    PlanarLayer layer;
    layer.name = QStringLiteral("Shape");
    for (const QPointF& p : pixels)
        layer.points.append(QPointF(p.x() / kW, 1 - p.y() / kH));
    layer.box = shapeBox(layer);
    return layer;
}

} // namespace

class TestPlanarLayers : public QObject
{
    Q_OBJECT

private slots:
    void layersAreStoredAndOccluded()
    {
        PlanarLayers layers;
        layers.append(shape({{100, 60}, {160, 60}, {160, 120}, {100, 120}}));
        layers.append(shape({{60, 40}, {220, 40}, {220, 160}, {60, 160}}));
        layers[1].refFrame = 4;
        layers[1].track[4] = {0.1, 0.9, 0.9, 0.9, 0.9, 0.1, 0.1, 0.1};
        const PlanarLayers again = decodeLayers(encodeLayers(layers));
        QCOMPARE(int(again.size()), 2);
        QCOMPARE(again[1].refFrame, int64_t(4));
        QCOMPARE(int(again[1].track.size()), 1);
        QVERIFY(std::abs(again[0].points[1].x() - 0.5) < 1e-5);
        layers[1].track.clear();
        const QImage front = layerMatte(layers, 0, 0, QSize(kW, kH));
        const QImage back = layerMatte(layers, 1, 0, QSize(kW, kH));
        QCOMPARE(qAlpha(front.pixel(130, 90)), 255);
        QCOMPARE(qAlpha(back.pixel(130, 90)), 0); // covered by the layer in front
        QCOMPARE(qAlpha(back.pixel(80, 90)), 255);
        QCOMPARE(qAlpha(back.pixel(20, 20)), 0);
    }

    void motionChoicesLimitTheMap_data()
    {
        QTest::addColumn<bool>("scale");
        QTest::addColumn<bool>("rotation");
        QTest::addColumn<QTransform>("motion");
        QTest::newRow("translation") << false << false << QTransform::fromTranslate(5.5, -3);
        QTransform turn;
        turn.translate(163, 101);
        turn.rotate(3);
        turn.translate(-160, -100);
        QTest::newRow("rotation") << false << true << turn;
        QTransform grow;
        grow.translate(162, 99);
        grow.scale(1.04, 1.04);
        grow.translate(-160, -100);
        QTest::newRow("scale") << true << false << grow;
    }
    void motionChoicesLimitTheMap()
    {
        QFETCH(bool, scale);
        QFETCH(bool, rotation);
        QFETCH(QTransform, motion);
        const QImage first = texture(3);
        PlanarSettings settings;
        settings.scale = scale;
        settings.rotation = rotation;
        settings.shear = settings.perspective = false;
        PlanarTracker tracker(settings);
        const Quad quad {{{80, 50}, {240, 50}, {240, 150}, {80, 150}}};
        QVERIFY(tracker.reset(grayFromImage(first), quad));
        const PlanarResult r = tracker.track(grayFromImage(moved(first, motion)));
        QVERIFY(r.ok);
        for (const Vec2& c : quad) {
            const QPointF want = motion.map(QPointF(c.x + 0.5, c.y + 0.5)) - QPointF(0.5, 0.5);
            const Vec2 got = r.motion.map(c);
            QVERIFY2(std::hypot(got.x - want.x(), got.y - want.y()) < 0.6,
                qPrintable(QStringLiteral("%1 %2 instead of %3 %4")
                        .arg(got.x).arg(got.y).arg(want.x()).arg(want.y())));
        }
        // The map is of the allowed kind.
        QVERIFY(std::abs(r.motion.m[6]) < 1e-12 && std::abs(r.motion.m[7]) < 1e-12);
        if (!rotation)
            QVERIFY(std::abs(r.motion.m[1]) < 1e-12);
        if (!scale)
            QVERIFY(std::abs(std::hypot(r.motion.m[0], r.motion.m[3]) - 1) < 1e-9);
    }

    void theShapeKeepsAPassingObjectOut()
    {
        // A background that moves right behind a still block in front of it: with the block's
        // shape as the layer above, the background's motion is found.
        const QImage back = texture(5), front = texture(9);
        const auto picture = [&](int step) {
            QImage out = moved(back, QTransform::fromTranslate(4.0 * step, 1.0 * step));
            QPainter p(&out);
            p.drawImage(QRect(110, 60, 90, 80), front, QRect(0, 0, 90, 80));
            return out;
        };
        PlanarLayers layers;
        layers.append(shape({{108, 58}, {202, 58}, {202, 142}, {108, 142}}));
        layers[0].track[0] = {layers[0].box[0], layers[0].box[3], layers[0].box[2],
            layers[0].box[3], layers[0].box[2], layers[0].box[1], layers[0].box[0],
            layers[0].box[1]};
        layers.append(shape({{50, 30}, {270, 30}, {270, 170}, {50, 170}}));

        TrackJob job;
        job.planar = true;
        job.firstFrame = 0;
        job.lastFrame = 6;
        job.patternFraction = 21.0 / kW;
        job.searchFraction = 48.0 / kW;
        const std::array<double, 4>& b = layers[1].box;
        job.startCorners = {b[0], b[3], b[2], b[3], b[2], b[1], b[0], b[1]};
        job.source = [&](int64_t f) {
            std::promise<RenderedFramePtr> promise;
            auto frame = std::make_shared<RenderedFrame>();
            frame->ok = true;
            frame->frame = f;
            frame->image = picture(int(f));
            frame->size = frame->image.size();
            promise.set_value(frame);
            return promise.get_future();
        };
        job.shapeMask = [layers](int64_t f, const Homography& m, QSize size) {
            const QTransform t(m.m[0], m.m[3], m.m[6], m.m[1], m.m[4], m.m[7], m.m[2], m.m[5],
                m.m[8]);
            return layerMatte(layers, 1, f, size, &t);
        };
        TrackerRunner runner;
        QSignalSpy done(&runner, &TrackerRunner::finished);
        QVERIFY(runner.start(std::move(job)));
        QVERIFY(done.count() > 0 || done.wait(60000));
        QCOMPARE(done.first().first().value<TrackOutcome>(), TrackOutcome::Finished);
        QCOMPARE(int(runner.samples().size()), 7);
        const TrackSample& last = runner.samples().back();
        const double x = last.corners[0] * kW, y = (1 - last.corners[1]) * kH;
        const double wantX = b[0] * kW + 24, wantY = (1 - b[3]) * kH + 6;
        QVERIFY2(std::hypot(x - wantX, y - wantY) < 1.0,
            qPrintable(QStringLiteral("%1 %2 instead of %3 %4").arg(x).arg(y).arg(wantX).arg(wantY)));
    }

    void correctionsOutputsAndRetracking()
    {
        Composition c = co::defaultComposition();
        const quint64 id = co::addNode(c, nodetypes::PlanarTracker, {});
        CompNode& n = *c.node(id);
        std::vector<TrackSample> samples;
        for (int f = 0; f <= 10; ++f) {
            TrackSample s;
            s.frame = f;
            s.planar = true;
            const double dx = 0.01 * f;
            s.corners = {0.25 + dx, 0.75, 0.75 + dx, 0.75, 0.75 + dx, 0.25, 0.25 + dx, 0.25};
            samples.push_back(s);
        }
        QVERIFY(storeTrack(n, samples, 0));
        AnimatedValue& adjust = n.params.animated(nodekeys::planarAdjust(0, false), 0);
        adjust.setKey(0, 0, Interp::Linear);
        adjust.setKey(10, 0.05, Interp::Linear);
        QVERIFY(std::abs(surfaceCorner(n.params, 0, false, 10, 0) - 0.40) < 1e-9);
        QVERIFY(std::abs(surfaceCorner(n.params, 0, false, 0, 0) - 0.25) < 1e-9);
        const QSizeF frame(kW, kH);
        QVERIFY(std::abs(compmath::planarCorners(n.params, 10, frame)[0].x() - 0.40 * kW) < 1e-6);
        // Tracking over a correction: what was found is what shows.
        QVERIFY(storeTrack(n, samples, 0));
        QVERIFY(std::abs(surfaceCorner(n.params, 0, false, 10, 0) - 0.35) < 1e-9);
        // Stabilised View: where the surface is now goes back to where it was.
        n.params.setStatic(nodekeys::TrackMode, trackmodes::SteadySurface);
        const QTransform t = compmath::planarMatrix(n.params, 10, frame);
        const QPointF now = compmath::planarCorners(n.params, 10, frame)[0];
        const QPointF then = compmath::planarCorners(n.params, 0, frame)[0];
        QVERIFY(QLineF(t.map(now), then).length() < 1e-6);
    }

    void shapeMaskRendersOnBothBackends()
    {
        Composition c = co::defaultComposition();
        const quint64 id = co::addNode(c, nodetypes::PlanarTracker, {});
        const quint64 bg = co::addNode(c, nodetypes::Background, {});
        co::connect(c, bg, 0, id, nodeports::Input);
        co::connect(c, id, 0, c.mediaOutId, nodeports::Input);
        CompNode& n = *c.node(id);
        PlanarLayers layers {shape({{40, 40}, {140, 40}, {140, 160}, {40, 160}})};
        layers[0].track[0] = {layers[0].box[0], layers[0].box[3], layers[0].box[2],
            layers[0].box[3], layers[0].box[2], layers[0].box[1], layers[0].box[0],
            layers[0].box[1]};
        layers[0].track[5] = layers[0].track[0];
        for (int i = 0; i < 8; i += 2)
            layers[0].track[5][size_t(i)] += 0.25; // 80 px to the right
        n.params.setStatic(nodekeys::PlanarLayerList, encodeLayers(layers));
        n.params.setStatic(nodekeys::TrackMode, trackmodes::ShapeMask);
        TimelineData tl = emptyTimeline(kW, kH);
        ClipData clip = solidClip(tl, QColor(0, 0, 0), 0, 50);
        clip.composition = c;
        addClip(tl, TrackType::Video, 0, clip);
        Compositor gpu;
        Compositor::Options options;
        options.forceCpu = true;
        Compositor cpu(options);
        for (Compositor* comp : {&gpu, &cpu}) {
            const QImage first = comp->renderImage(snap(tl), 0);
            QVERIFY2(px(first, 90, 100).r > 250, describe(px(first, 90, 100)));
            QVERIFY2(px(first, 200, 100).r < 5, describe(px(first, 200, 100)));
            const QImage later = comp->renderImage(snap(tl), 5);
            QVERIFY2(px(later, 60, 100).r < 5, describe(px(later, 60, 100)));
            QVERIFY2(px(later, 200, 100).r > 250, describe(px(later, 200, 100)));
        }
    }
};

QTEST_MAIN(TestPlanarLayers)
#include "test_planarlayers.moc"
