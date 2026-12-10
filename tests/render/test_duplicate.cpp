// SPDX-License-Identifier: GPL-3.0-or-later
// The Duplicate node of the Compositing page (GitHub issue 54): N copies of the foreground over
// the background, each moved, scaled and turned more than the one before, with a time offset and
// seeded jitter. It must draw the same in the GPU and the CPU renderer.
#include "RenderTestUtil.h"
#include "core/CompLinks.h"
#include "core/CompOps.h"
#include "core/NodeRegistry.h"
#include "core/Serialization.h"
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
    ClipData c = solidClip(tl, QColor(255, 0, 0), 0, 100);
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

/// A small blue square (a blue Background shrunk by a Transform) at x position @p cx.
quint64 square(Composition& c, double size, double cx, quint64* transform = nullptr)
{
    const quint64 bg = co::addNode(c, nodetypes::Background, {});
    c.node(bg)->params.setStatic(nodekeys::Color, QColor(0, 0, 255));
    const quint64 xf = co::addNode(c, nodetypes::Transform, {});
    c.node(xf)->params.setBase(nodekeys::Size, size);
    c.node(xf)->params.setBase(nodekeys::CenterX, cx);
    co::connect(c, bg, 0, xf, nodeports::Input);
    if (transform)
        *transform = xf;
    return xf;
}

/// Red background -> Duplicate with a blue square as foreground -> output.
Composition dupComp(quint64* dup, double size = 0.1, double cx = 0.5, quint64* transform = nullptr)
{
    Composition c = co::defaultComposition();
    *dup = co::addNode(c, nodetypes::Duplicate, {});
    co::connect(c, mediaIn(c), 0, *dup, nodeports::Background);
    co::connect(c, square(c, size, cx, transform), 0, *dup, nodeports::Foreground);
    co::connect(c, *dup, 0, c.mediaOutId, nodeports::Input);
    return c;
}

/// The x runs (start, end) of blue-ish pixels on row @p y.
QVector<QPair<int, int>> blueRuns(const QImage& img, int y)
{
    QVector<QPair<int, int>> runs;
    int start = -1;
    for (int x = 0; x <= img.width(); ++x) {
        const bool blue = x < img.width() && qBlue(img.pixel(x, y)) > 90 && qRed(img.pixel(x, y)) < 200;
        if (blue && start < 0)
            start = x;
        if (!blue && start >= 0) {
            runs.append({start, x});
            start = -1;
        }
    }
    return runs;
}

bool isBlue(const QImage& img, int x, int y)
{
    const QRgb v = img.pixel(x, y);
    return qBlue(v) > 90 && qRed(v) < 200;
}

} // namespace

class TestDuplicate : public QObject
{
    Q_OBJECT
    std::unique_ptr<Compositor> m_gpu;
    std::unique_ptr<Compositor> m_cpu;

    QVector<QImage> render(const Composition& c, int64_t frame = 0)
    {
        const TimelineData tl = compTimeline(c);
        return {m_gpu->renderImage(snap(tl), frame), m_cpu->renderImage(snap(tl), frame)};
    }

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

    void registered()
    {
        const NodeDescriptor* d = NodeRegistry::instance().find(nodetypes::Duplicate);
        QVERIFY(d);
        QCOMPARE(d->shortName, QStringLiteral("Dup"));
        QCOMPARE(d->category, NodeCategory::Transform);
        QCOMPARE(d->controls, ViewerControls::Transform);
        QVERIFY(d->input(nodeports::Background));
        QVERIFY(d->input(nodeports::Foreground));
    }

    void expandsIntoAChainOfMerges()
    {
        quint64 dup = 0;
        const Composition c = dupComp(&dup);
        QVERIFY(complinks::hasLinks(c));
        const Composition out = complinks::resolved(c, 0, 25.0, 0.0);
        QCOMPARE(out.nodes.size(), c.nodes.size() + 2); // 3 copies = 3 Merges, one is the node
        QCOMPARE(out.node(dup)->type, nodetypes::Merge);
        QCOMPARE(c.node(dup)->type, nodetypes::Duplicate); // the edited composition keeps it
    }

    void threeCopiesWithAnXOffset()
    {
        quint64 dup = 0;
        Composition c = dupComp(&dup, 0.06);
        c.node(dup)->params.setBase(nodekeys::CenterX, 0.6); // a step of 0.1 of the frame width
        for (const QImage& img : render(c)) {
            const auto runs = blueRuns(img, kH / 2);
            QCOMPARE(runs.size(), 3);
            for (int i = 0; i < 3; ++i) {
                const double centre = 0.5 * kW + i * 0.1 * kW;
                QVERIFY2(std::abs((runs[i].first + runs[i].second) / 2.0 - centre) <= 2.0,
                    qPrintable(QString::number(i) + ": " + QString::number(runs[i].first)));
                QVERIFY(std::abs(runs[i].second - runs[i].first - 0.06 * kW) <= 2);
            }
        }
        // First copy not at zero: the copies sit one step further.
        c.node(dup)->params.setStatic(nodekeys::DupFirstAtZero, false);
        for (const QImage& img : render(c)) {
            const auto runs = blueRuns(img, kH / 2);
            QVERIFY(runs.size() >= 2);
            QVERIFY(std::abs((runs[0].first + runs[0].second) / 2.0 - 0.6 * kW) <= 2.0);
        }
    }

    void sizeIsCumulative()
    {
        quint64 dup = 0;
        Composition c = dupComp(&dup);
        c.node(dup)->params.setBase(nodekeys::CenterX, 0.3); // step -0.2
        c.node(dup)->params.setBase(nodekeys::Size, 1.5);
        for (const QImage& img : render(c)) {
            const auto runs = blueRuns(img, kH / 2);
            QVERIFY2(runs.size() >= 3, qPrintable(QString::number(runs.size())));
            // From the right: widths 16, 24, 36 (1, 1.5, 1.5^2 times).
            const int w0 = runs.last().second - runs.last().first;
            QVERIFY2(std::abs(w0 - 16) <= 2, qPrintable(QString::number(w0)));
            const int w1 = runs[runs.size() - 2].second - runs[runs.size() - 2].first;
            QVERIFY2(std::abs(w1 - 24) <= 2, qPrintable(QString::number(w1)));
            const int w2 = runs[runs.size() - 3].second - runs[runs.size() - 3].first;
            QVERIFY2(std::abs(w2 - 36) <= 3, qPrintable(QString::number(w2)));
        }
    }

    void angleIsCumulative()
    {
        quint64 dup = 0;
        Composition c = dupComp(&dup, 0.1, 0.8); // the square is right of the middle
        c.node(dup)->params.setBase(nodekeys::Angle, 90);
        const auto imgs = render(c);
        for (const QImage& img : imgs) {
            QVERIFY(isBlue(img, 0.8 * kW, kH / 2)); // copy 1: unturned
            // Copy 2 is a quarter turn about the middle, copy 3 a half turn: left of the middle.
            QVERIFY(isBlue(img, 0.2 * kW, kH / 2));
            int above = 0, below = 0; // blue pixels in the column of the middle, above and below it
            for (int y = 0; y < kH; ++y)
                if (isBlue(img, kW / 2, y))
                    (y < kH / 2 ? above : below)++;
            const bool up = above > 0, down = below > 0;
            QVERIFY(up != down); // one quarter turn, the other direction stays empty
        }
    }

    void blendIsCumulative()
    {
        quint64 dup = 0;
        Composition c = dupComp(&dup);
        c.node(dup)->params.setBase(nodekeys::CenterX, 0.7);
        c.node(dup)->params.setBase(nodekeys::Opacity, 0.5);
        for (const QImage& img : render(c)) {
            const Px a = px(img, 0.5 * kW, kH / 2);
            const Px b = px(img, 0.7 * kW, kH / 2);
            const Px d = px(img, 0.9 * kW, kH / 2);
            QVERIFY2(near(a, 0, 0, 255, 255, 6), describe(a).constData());
            QVERIFY2(near(b, 128, 0, 128, 255, 6), describe(b).constData());
            QVERIFY2(near(d, 191, 0, 64, 255, 6), describe(d).constData());
        }
    }

    void applyModeIsUsed()
    {
        quint64 dup = 0;
        Composition c = dupComp(&dup);
        c.node(dup)->params.setBase(nodekeys::CenterX, 0.7);
        c.node(dup)->params.setStatic(nodekeys::BlendMode, blendmodes::Multiply);
        for (const QImage& img : render(c)) {
            // blue x red = black in every copy
            const Px a = px(img, 0.5 * kW, kH / 2);
            const Px b = px(img, 0.7 * kW, kH / 2);
            QVERIFY2(near(a, 0, 0, 0, 255, 6), describe(a).constData());
            QVERIFY2(near(b, 0, 0, 0, 255, 6), describe(b).constData());
        }
    }

    void jitterSeedIsDeterministic()
    {
        quint64 dup = 0;
        Composition c = dupComp(&dup);
        c.node(dup)->params.setBase(nodekeys::DupJitterCx, 0.2);
        c.node(dup)->params.setBase(nodekeys::DupJitterCy, 0.2);
        c.node(dup)->params.setBase(nodekeys::DupSeed, 7);
        const auto a = render(c);
        const auto b = render(c);
        QCOMPARE(a[0], b[0]);
        QCOMPARE(a[1], b[1]);
        // The expanded copies carry the same numbers again, and other numbers for another seed.
        const auto centres = [](const Composition& comp, quint64 id) {
            const Composition out = complinks::resolved(comp, 0, 25.0, 0.0);
            QList<double> v;
            for (const CompNode& n : out.nodes)
                if (n.type == nodetypes::Merge && n.inputs.contains(nodeports::Foreground)
                    && n.id != 0 && n.name != QString())
                    v << n.params.value(nodekeys::CenterX, 0, -1);
            Q_UNUSED(id)
            return v;
        };
        QCOMPARE(centres(c, dup), centres(c, dup));
        QVERIFY(!qFuzzyCompare(centres(c, dup).value(0) + 1, centres(c, dup).value(1) + 1));
        Composition other = c;
        other.node(dup)->params.setBase(nodekeys::DupSeed, 8);
        QVERIFY(centres(c, dup) != centres(other, dup));
        // Jitter off: nothing moves.
        Composition flat = c;
        flat.node(dup)->params.setBase(nodekeys::DupJitterCx, 0);
        flat.node(dup)->params.setBase(nodekeys::DupJitterCy, 0);
        QCOMPARE(blueRuns(render(flat)[1], kH / 2).size(), 1); // all three on top of each other
    }

    void timeOffsetDelaysEachCopy()
    {
        quint64 dup = 0, xf = 0;
        Composition c = dupComp(&dup, 0.06, 0.5, &xf);
        AnimatedValue& x = c.node(xf)->params.animated(nodekeys::CenterX, 0.5);
        x.setKey(0, 0.2, Interp::Linear);
        x.setKey(50, 0.7, Interp::Linear); // 0.01 of the width per frame
        c.node(dup)->params.setBase(nodekeys::DupTimeOffset, 10);
        // At frame 30: the foreground is at 0.5; copy 2 shows frame 20 (0.4), copy 3 frame 10 (0.3).
        // The Dup keeps the foreground's own position (centre step 0), so the copies sit at its place.
        for (const QImage& img : render(c, 30)) {
            const auto runs = blueRuns(img, kH / 2);
            QCOMPARE(runs.size(), 3);
            const double want[3] = {0.3, 0.4, 0.5};
            for (int i = 0; i < 3; ++i) {
                const double mid = (runs[i].first + runs[i].second) / 2.0;
                QVERIFY2(std::abs(mid - want[i] * kW) <= 2.5,
                    qPrintable(QString::number(i) + ": " + QString::number(mid)));
            }
        }
    }

    void keyframedControls()
    {
        quint64 dup = 0;
        Composition c = dupComp(&dup, 0.06);
        AnimatedValue& cx = c.node(dup)->params.animated(nodekeys::CenterX, 0.5);
        cx.setKey(0, 0.5, Interp::Linear); // no step at frame 0
        cx.setKey(10, 0.6, Interp::Linear); // a step of 0.1 at frame 10
        QCOMPARE(blueRuns(render(c, 0)[1], kH / 2).size(), 1);
        QCOMPARE(blueRuns(render(c, 10)[1], kH / 2).size(), 3);
        for (const QImage& img : render(c, 5)) { // half way: steps of 0.05
            const auto runs = blueRuns(img, kH / 2);
            QVERIFY(!runs.isEmpty());
            QVERIFY(std::abs(runs.last().second - 0.6 * kW) <= 12);
        }
    }

    void saveAndLoadRoundTrip()
    {
        quint64 dup = 0;
        Composition c = dupComp(&dup);
        ParamSet& p = c.node(dup)->params;
        p.setBase(nodekeys::DupCopies, 6);
        p.setBase(nodekeys::DupSeed, 42);
        p.setBase(nodekeys::DupJitterAngle, 15);
        p.setBase(nodekeys::DupTimeOffset, 3);
        p.setStatic(nodekeys::DupFirstAtZero, false);
        p.animated(nodekeys::Angle, 0).setKey(5, 30, Interp::Linear);
        const Composition back = serialization::compositionFromJson(serialization::compositionToJson(c));
        QCOMPARE(back, c);
        QCOMPARE(back.node(dup)->type, nodetypes::Duplicate);
        QCOMPARE(back.node(dup)->params.value(nodekeys::DupSeed, 0, 0), 42.0);
        QCOMPARE(blueRuns(render(back)[1], kH / 2), blueRuns(render(c)[1], kH / 2));
    }
};

QTEST_MAIN(TestDuplicate)
#include "test_duplicate.moc"
