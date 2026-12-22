// SPDX-License-Identifier: GPL-3.0-or-later
// Tests of the Puppet node (spec 347): the mesh, the as-rigid-as-possible solve against known
// motions, the pins' editing, the project file and the render on the GPU and on the CPU.
#include "../render/RenderTestUtil.h"
#include "compositing/puppet/Puppet.h"
#include "core/CompOps.h"
#include "core/NodeRegistry.h"
#include "core/Serialization.h"
#include "render/CompPuppet.h"
#include "render/Compositor.h"

#include <QJsonDocument>
#include <QPainter>
#include <QTest>

#include <functional>

#include <cmath>
#include <memory>

using namespace kk;
using namespace kk::test;
namespace co = kk::compops;
namespace compmath = kk::render::compmath;

namespace {

constexpr int kW = 320;
constexpr int kH = 180;

/// Largest distance between the solved vertices and the rest vertices moved by @p motion.
double worstError(const puppet::Deformer& d, const std::vector<QPointF>& now,
    const std::function<QPointF(QPointF)>& motion)
{
    double worst = 0;
    for (size_t i = 0; i < now.size(); ++i) {
        const QPointF e = now[i] - motion(d.mesh().vertices[i]);
        worst = std::max(worst, std::hypot(e.x(), e.y()));
    }
    return worst;
}

quint64 addPuppet(Composition& c)
{
    const quint64 bg = co::addNode(c, nodetypes::Background, {});
    c.node(bg)->params.setStatic(nodekeys::Color, QColor(255, 0, 0));
    const quint64 crop = co::addNode(c, nodetypes::Crop, {});
    c.node(crop)->params.setBase(nodekeys::Left, 100);
    c.node(crop)->params.setBase(nodekeys::Right, 100);
    c.node(crop)->params.setBase(nodekeys::Top, 50);
    c.node(crop)->params.setBase(nodekeys::Bottom, 50);
    co::connect(c, bg, 0, crop, nodeports::Input);
    const quint64 p = co::addNode(c, nodetypes::Puppet, {});
    co::connect(c, crop, 0, p, nodeports::Input);
    co::connect(c, p, 0, c.mediaOutId, nodeports::Input);
    return p;
}

TimelineData compTimeline(const Composition& comp)
{
    TimelineData tl = emptyTimeline(kW, kH);
    ClipData c = solidClip(tl, QColor(0, 0, 0), 0, 50);
    c.composition = comp;
    addClip(tl, TrackType::Video, 0, c);
    return tl;
}

} // namespace

class TestPuppet : public QObject
{
    Q_OBJECT

private slots:
    void meshFollowsTheOutline()
    {
        QImage disc(kW, kH, QImage::Format_ARGB32_Premultiplied);
        disc.fill(Qt::transparent);
        {
            QPainter p(&disc);
            p.setBrush(Qt::white);
            p.setPen(Qt::NoPen);
            p.drawEllipse(QPointF(160, 90), 50, 50);
        }
        const puppet::Outline outline = puppet::outlineFromAlpha(disc);
        QVERIFY(!outline.isEmpty());
        const puppet::Outline again = puppet::decodeOutline(puppet::encodeOutline(outline));
        QVERIFY(again.filled == outline.filled);
        const puppet::Mesh mesh = puppet::buildMesh(kW, kH, 32, outline, 4);
        const puppet::Mesh whole = puppet::buildMesh(kW, kH, 32, {}, 4);
        QVERIFY(mesh.triangleCount() > 50);
        QVERIFY(mesh.triangleCount() < whole.triangleCount() / 2);
        for (const QPointF& v : mesh.vertices) // nothing far from the disc
            QVERIFY(std::hypot(v.x() - 160, v.y() - 90) < 50 + 4 + 18);
        // An opaque picture has no outline: the whole frame.
        QImage opaque(kW, kH, QImage::Format_ARGB32_Premultiplied);
        opaque.fill(Qt::blue);
        QVERIFY(puppet::outlineFromAlpha(opaque).isEmpty());
    }

    void rigidMotionsStayRigid_data()
    {
        QTest::addColumn<double>("degrees");
        QTest::addColumn<QPointF>("shift");
        QTest::newRow("move") << 0.0 << QPointF(30, -12);
        QTest::newRow("turn 40") << 40.0 << QPointF(5, 5);
        QTest::newRow("turn 150") << 150.0 << QPointF(0, 0);
    }
    void rigidMotionsStayRigid()
    {
        QFETCH(double, degrees);
        QFETCH(QPointF, shift);
        const double a = degrees * M_PI / 180;
        const auto motion = [&](QPointF p) {
            const QPointF r = p - QPointF(160, 90);
            return QPointF(std::cos(a) * r.x() - std::sin(a) * r.y(),
                       std::sin(a) * r.x() + std::cos(a) * r.y())
                + QPointF(160, 90) + shift;
        };
        std::vector<puppet::PinRest> pins {{QPointF(80, 90), 0, false},
            {QPointF(240, 90), 0, false}, {QPointF(160, 40), 0, false}};
        const puppet::Deformer d(puppet::buildMesh(kW, kH, 32, {}, 0), pins);
        std::vector<puppet::PinNow> now;
        for (const puppet::PinRest& p : pins)
            now.push_back({motion(p.position), 0});
        const double worst = worstError(d, d.solve(now), motion);
        QVERIFY2(worst < 0.6, qPrintable(QStringLiteral("worst error %1 px").arg(worst)));
    }

    void bendKeepsPinsAndShape()
    {
        std::vector<puppet::PinRest> pins {{QPointF(40, 90), 0, false},
            {QPointF(160, 90), 0, false}, {QPointF(280, 90), 0, false}};
        const puppet::Deformer d(puppet::buildMesh(kW, kH, 32, {}, 0), pins);
        const std::vector<puppet::PinNow> now {
            {QPointF(40, 90), 0}, {QPointF(160, 90), 0}, {QPointF(250, 30), 0}};
        const std::vector<QPointF> out = d.solve(now);
        const std::vector<QPointF> again = d.solve(now);
        QVERIFY(out == again); // no history: viewer = export
        double stretch = 0;
        int edges = 0;
        const puppet::Mesh& m = d.mesh();
        for (size_t t = 0; t < m.triangles.size(); t += 3) {
            for (int k = 0; k < 3; ++k) {
                const size_t i = size_t(m.triangles[t + size_t(k)]),
                             j = size_t(m.triangles[t + size_t((k + 1) % 3)]);
                const QPointF r = m.vertices[i] - m.vertices[j], n = out[i] - out[j];
                const double len = std::hypot(r.x(), r.y());
                stretch += std::abs(std::hypot(n.x(), n.y()) - len) / len;
                ++edges;
            }
        }
        QVERIFY2(stretch / edges < 0.06, qPrintable(QString::number(stretch / edges)));
        // The pins are where they were put (rest vertices next to them show where).
        for (size_t p = 0; p < pins.size(); ++p) {
            double best = 1e9;
            for (const QPointF& v : out)
                best = std::min(best, std::hypot(v.x() - now[p].position.x(),
                                          v.y() - now[p].position.y()));
            QVERIFY2(best < m.cell, qPrintable(QString::number(best)));
        }
    }

    void pinsAreAddedRemovedKeyedAndSaved()
    {
        Composition c = co::defaultComposition();
        const quint64 id = addPuppet(c);
        CompNode& n = *c.node(id);
        const QSizeF frame(kW, kH);
        QVERIFY(compmath::puppetWarp(n.params, 0, frame).isIdentity());
        const int first = compmath::addPuppetPin(n, 0, QPointF(0.35, 0.5), frame);
        const int second = compmath::addPuppetPin(n, 0, QPointF(0.65, 0.5), frame);
        QCOMPARE(first, 0);
        QCOMPARE(second, 1);
        QVERIFY(compmath::puppetWarp(n.params, 0, frame).isIdentity()); // nothing moved yet
        QVERIFY(compmath::keyPuppetPins(n, 0));
        n.params.animated(nodekeys::puppetPin(1, "X"), 0).setValue(10, 0.75);
        QVERIFY(compmath::puppetWarp(n.params, 0, frame).isIdentity());
        QVERIFY(!compmath::puppetWarp(n.params, 10, frame).isIdentity());
        // A pin put on the bent picture does not move it.
        const compmath::PuppetWarp before = compmath::puppetWarp(n.params, 10, frame);
        QCOMPARE(compmath::addPuppetPin(n, 10, QPointF(0.5, 0.55), frame), 2);
        const compmath::PuppetWarp after = compmath::puppetWarp(n.params, 10, frame);
        double worst = 0;
        for (size_t i = 0; i < before.deformed.size(); ++i) {
            const QPointF e = before.deformed[i] - after.deformed[i];
            worst = std::max(worst, std::hypot(e.x(), e.y()));
        }
        QVERIFY2(worst < 4, qPrintable(QString::number(worst)));
        QVERIFY(compmath::removePuppetPin(n, 2));
        QVERIFY(!compmath::removePuppetPin(n, 2));
        const QByteArray text
            = QJsonDocument(serialization::compositionToJson(c)).toJson(QJsonDocument::Compact);
        const Composition loaded
            = serialization::compositionFromJson(QJsonDocument::fromJson(text).object());
        QVERIFY(loaded.node(id));
        const compmath::PuppetWarp a = compmath::puppetWarp(n.params, 7, frame);
        const compmath::PuppetWarp b = compmath::puppetWarp(loaded.node(id)->params, 7, frame);
        QVERIFY(a.deformed == b.deformed);
    }

    void renderMovesThePictureOnBothBackends()
    {
        Composition c = co::defaultComposition();
        const quint64 id = addPuppet(c);
        CompNode& n = *c.node(id);
        const QSizeF frame(kW, kH);
        // The box [100, 220) x [50, 130), held by two pins, moved 40 px to the right.
        for (const double u : {0.4, 0.6}) {
            const int pin = compmath::addPuppetPin(n, 0, QPointF(u, 0.5), frame);
            n.params.setBase(nodekeys::puppetPin(pin, "X"), u + 40.0 / kW);
        }
        const TimelineData tl = compTimeline(c);
        Compositor gpu;
        Compositor::Options options;
        options.forceCpu = true;
        Compositor cpu(options);
        QImage images[2];
        int i = 0;
        for (Compositor* comp : {&gpu, &cpu}) {
            const QImage img = images[i++] = comp->renderImage(snap(tl), 0);
            QVERIFY2(px(img, 250, 90).r > 200, describe(px(img, 250, 90)));
            QVERIFY2(px(img, 120, 90).r < 40, describe(px(img, 120, 90)));
            QVERIFY2(px(img, 180, 60).r > 200, describe(px(img, 180, 60)));
        }
        int bad = 0;
        for (int y = 0; y < kH; ++y)
            for (int x = 0; x < kW; ++x)
                bad += std::abs(px(images[0], x, y).r - px(images[1], x, y).r) > 24;
        QVERIFY2(bad < 200, qPrintable(QString::number(bad)));
    }
};

QTEST_MAIN(TestPuppet)
#include "test_puppet.moc"
