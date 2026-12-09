// SPDX-License-Identifier: GPL-3.0-or-later
// The MultiMerge node of the Compositing page: several layers over a background in one node, each
// with its own blend mode and opacity (user request, roadmap). It must draw the same picture as
// the chain of Merge nodes it stands for, in the GPU and the CPU renderer.
#include "RenderTestUtil.h"
#include "core/CompLinks.h"
#include "core/CompOps.h"
#include "core/NodeRegistry.h"
#include "render/Compositor.h"

#include <QTest>

#include <memory>

using namespace kk;
using namespace kk::test;
namespace co = kk::compops;

namespace {

constexpr int kW = 160;
constexpr int kH = 90;

TimelineData compTimeline(const Composition& comp)
{
    TimelineData tl = emptyTimeline(kW, kH);
    ClipData c = solidClip(tl, QColor(255, 0, 0), 0, 50);
    c.composition = comp;
    addClip(tl, TrackType::Video, 0, c);
    return tl;
}

quint64 mediaIn(const Composition& c)
{
    for (const CompNode& n : c.nodes)
        if (n.type == nodetypes::MediaIn)
            return n.id;
    return 0;
}

quint64 colorNode(Composition& c, QColor color)
{
    const quint64 id = co::addNode(c, nodetypes::Background, {});
    c.node(id)->params.setStatic(nodekeys::Color, color);
    return id;
}

/// MediaIn (red) -> MultiMerge with a green layer 1 and a blue layer 2 at half opacity.
Composition multi(quint64* node)
{
    Composition c = co::defaultComposition();
    *node = co::addNode(c, nodetypes::MultiMerge, {});
    co::connect(c, mediaIn(c), 0, *node, nodeports::Background);
    co::connect(c, colorNode(c, QColor(0, 255, 0)), 0, *node, multimerge::port(1));
    co::connect(c, colorNode(c, QColor(0, 0, 255)), 0, *node, multimerge::port(2));
    c.node(*node)->params.setBase(multimerge::key(2, "opacity"), 0.5);
    co::connect(c, *node, 0, c.mediaOutId, nodeports::Input);
    return c;
}

} // namespace

class TestMultiMerge : public QObject
{
    Q_OBJECT
    std::unique_ptr<Compositor> m_gpu;
    std::unique_ptr<Compositor> m_cpu;

private slots:
    void initTestCase()
    {
        m_gpu = std::make_unique<Compositor>();
        Compositor::Options cpu;
        cpu.forceCpu = true;
        m_cpu = std::make_unique<Compositor>(cpu);
    }
    void cleanupTestCase()
    {
        m_gpu.reset();
        m_cpu.reset();
    }

    void expandsIntoAChainOfMerges()
    {
        quint64 node = 0;
        const Composition c = multi(&node);
        QVERIFY(complinks::hasLinks(c));
        const Composition out = complinks::resolved(c, 0, 25.0, 0.0);
        QCOMPARE(out.nodes.size(), c.nodes.size() + 1); // one more Merge for the two layers
        QCOMPARE(out.node(node)->type, nodetypes::Merge);
        const NodeLink below = out.node(node)->inputs.value(nodeports::Background);
        QVERIFY(below.isConnected());
        QCOMPARE(out.node(below.nodeId)->type, nodetypes::Merge);
        // The edited composition itself keeps the MultiMerge.
        QCOMPARE(c.node(node)->type, nodetypes::MultiMerge);
    }

    void stacksTheLayersInBothRenderers()
    {
        quint64 node = 0;
        Composition c = multi(&node);
        const TimelineData tl = compTimeline(c);
        for (const QImage& img : {m_gpu->renderImage(snap(tl), 0), m_cpu->renderImage(snap(tl), 0)}) {
            const Px p = px(img, kW / 2, kH / 2);
            // green fully over red, then blue at 50 %: (0, 128, 128)
            QVERIFY2(near(p, 0, 128, 128, 255, 6), describe(p).constData());
        }
        // Layer 1 off: red, then blue at 50 % -> (128, 0, 128)
        c.node(node)->params.setStatic(multimerge::key(1, "on"), false);
        const TimelineData tl2 = compTimeline(c);
        for (const QImage& img : {m_gpu->renderImage(snap(tl2), 0), m_cpu->renderImage(snap(tl2), 0)}) {
            const Px p = px(img, kW / 2, kH / 2);
            QVERIFY2(near(p, 128, 0, 128, 255, 6), describe(p).constData());
        }
        // No layer connected: the background alone.
        Composition empty = co::defaultComposition();
        const quint64 n2 = co::addNode(empty, nodetypes::MultiMerge, {});
        co::connect(empty, mediaIn(empty), 0, n2, nodeports::Background);
        co::connect(empty, n2, 0, empty.mediaOutId, nodeports::Input);
        const QImage img = m_cpu->renderImage(snap(compTimeline(empty)), 0);
        QVERIFY2(near(px(img, 5, 5), 255, 0, 0, 255, 4), describe(px(img, 5, 5)).constData());
    }
};

QTEST_MAIN(TestMultiMerge)
#include "test_multimerge.moc"
