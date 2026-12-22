// SPDX-License-Identifier: GPL-3.0-or-later
// Spec 343 (#106): the Loader's clip timing on a MediaIn node: the clip's own picture (also
// retimed and through a proxy) and another media pool item, GPU and CPU, and no decoding while
// a frame is held.
#include "RenderTestUtil.h"
#include "core/CompOps.h"
#include "core/NodeRegistry.h"
#include "render/Compositor.h"

#include <QTest>

using namespace kk;
using namespace kk::test;
namespace co = kk::compops;

namespace {

constexpr int kW = 320;
constexpr int kH = 180;

CompNode* mediaIn(Composition& c)
{
    for (CompNode& n : c.nodes) {
        if (n.type == nodetypes::MediaIn)
            return &n;
    }
    return nullptr;
}

struct Timing
{
    int globalIn = 0, trimIn = 0, trimOut = 0, holdFirst = 0, holdLast = 0;
    bool loop = false, reverse = false;
};

Composition timed(const Timing& t, const QString& mediaId = {})
{
    Composition c = co::defaultComposition();
    CompNode* n = mediaIn(c);
    n->mediaId = mediaId;
    n->params.setBase(nodekeys::GlobalIn, t.globalIn);
    n->params.setBase(nodekeys::TrimIn, t.trimIn);
    n->params.setBase(nodekeys::TrimOut, t.trimOut);
    n->params.setBase(nodekeys::HoldFirst, t.holdFirst);
    n->params.setBase(nodekeys::HoldLast, t.holdLast);
    n->params.setStatic(nodekeys::Loop, t.loop);
    n->params.setStatic(nodekeys::Reverse, t.reverse);
    return c;
}

/// V1: 50 frames of h264_25fps.mp4 (250 frames, each with its number drawn in) carrying @p comp.
TimelineData timeline(const Composition& comp, double speed = 1.0)
{
    TimelineData tl = emptyTimeline(kW, kH);
    ClipData c = mediaClip(tl, QStringLiteral("clip"), 0, 50, 0, 10'000'000);
    c.speed = speed;
    c.composition = comp;
    addClip(tl, TrackType::Video, 0, c);
    return tl;
}

} // namespace

class TestMediaInTiming : public QObject
{
    Q_OBJECT

    std::unique_ptr<Compositor> m_gpu;
    std::unique_ptr<Compositor> m_cpu;

    /// The frame number shown at timeline frame @p f (-1: nothing), the same on GPU and CPU.
    int shown(const TimelineData& tl, int64_t f)
    {
        const int a = readFrameIndex(m_gpu->renderImage(snap(tl), f));
        const int b = readFrameIndex(m_cpu->renderImage(snap(tl), f));
        return a == b ? a : -1000 - a;
    }

private slots:
    void initTestCase()
    {
        QString why;
        if (!ensureFixtures(&why))
            QSKIP(qPrintable(why));
        m_gpu = std::make_unique<Compositor>();
        Compositor::Options cpu;
        cpu.forceCpu = true;
        m_cpu = std::make_unique<Compositor>(cpu);
        auto paths = std::make_shared<MediaPathMap>();
        paths->insert(QStringLiteral("clip"), fixture("h264_25fps.mp4"));
        paths->insert(QStringLiteral("other"), fixture("h264_25fps.mp4"));
        m_gpu->setMediaPaths(paths);
        m_cpu->setMediaPaths(paths);
    }
    void cleanupTestCase()
    {
        m_gpu.reset();
        m_cpu.reset();
    }

    void unsetTimingPassesThrough()
    {
        QVERIFY(co::isPassThrough(co::defaultComposition()));
        QVERIFY(co::isPassThrough(timed({}))); // parameters stored at their defaults
        Timing t;
        t.reverse = true;
        QVERIFY(!co::isPassThrough(timed(t)));
    }

    void ownClip()
    {
        Timing reverse;
        reverse.reverse = true;
        QCOMPARE(shown(timeline(timed(reverse)), 0), 49);
        QCOMPARE(shown(timeline(timed(reverse)), 9), 40);

        Timing late;
        late.globalIn = 5;
        late.trimIn = 10;
        QCOMPARE(shown(timeline(timed(late)), 4), -1);
        QCOMPARE(shown(timeline(timed(late)), 5), 10);
        QCOMPARE(shown(timeline(timed(late)), 8), 13);

        Timing held;
        held.holdFirst = 3;
        QCOMPARE(shown(timeline(timed(held)), 2), 0);
        QCOMPARE(shown(timeline(timed(held)), 4), 1);

        Timing loop;
        loop.trimOut = 40; // ten frames
        loop.loop = true;
        QCOMPARE(shown(timeline(timed(loop)), 23), 3);
    }

    void retimedClip()
    {
        Timing reverse;
        reverse.reverse = true;
        // Twice the speed: the clip's frame 49 is frame 98 of the file.
        QCOMPARE(shown(timeline(timed(reverse), 2.0), 0), 98);
    }

    void proxy()
    {
        Timing reverse;
        reverse.reverse = true;
        TimelineData tl = timeline(timed(reverse));
        const quint64 clipId = tl.videoTracks[0].clips[0].id;
        const quint64 out = tl.videoTracks[0].clips[0].composition->mediaOutId;
        // The original is gone: only the proxy can show the frame.
        auto paths = std::make_shared<MediaPathMap>();
        paths->insert(QStringLiteral("clip"), QStringLiteral("/nonexistent/original.mp4"));
        auto proxies = std::make_shared<ProxyMap>();
        proxies->insert(QStringLiteral("clip"), ProxyRef {fixture("h264_25fps.mp4"), QSizeF(kW, kH)});
        for (Compositor* c : {m_gpu.get(), m_cpu.get()}) {
            const RenderedFramePtr r = c->renderCompositionNode(snap(tl), clipId, out, 4, {},
                                            Quality::Full, OutputImage, paths, proxies)
                                           .get();
            QVERIFY(r && r->ok);
            QCOMPARE(readFrameIndex(r->image), 45);
        }
    }

    void otherPoolItem()
    {
        Timing reverse;
        reverse.reverse = true; // over the item's own length, not the clip's
        QCOMPARE(shown(timeline(timed(reverse, QStringLiteral("other"))), 0), 249);
        Timing trimmed;
        trimmed.trimIn = 100;
        trimmed.globalIn = 2;
        QCOMPARE(shown(timeline(timed(trimmed, QStringLiteral("other"))), 1), -1);
        QCOMPARE(shown(timeline(timed(trimmed, QStringLiteral("other"))), 6), 104);
    }

    void heldFrameIsDecodedOnce()
    {
        Timing still; // one frame of the clip, again and again
        still.trimIn = 30;
        still.trimOut = 19;
        still.loop = true;
        for (const QString& id : {QString(), QStringLiteral("other")}) {
            Timing t = still;
            if (!id.isEmpty())
                t.trimOut = 219;
            TimelineData tl = timeline(timed(t, id));
            if (!id.isEmpty()) // only the other item is video: count its decodes alone
                tl.videoTracks[0].clips[0].kind = ClipKind::Solid;
            const auto s = snap(tl);
            for (Compositor* c : {m_gpu.get(), m_cpu.get()}) {
                QCOMPARE(readFrameIndex(c->renderImage(s, 0)), 30);
                const int64_t after = c->decodedFrames();
                for (int f = 1; f <= 10; ++f)
                    QCOMPARE(readFrameIndex(c->renderImage(s, f)), 30);
                QCOMPARE(c->decodedFrames(), after);
            }
        }
    }
};

int main(int argc, char** argv)
{
    return kk::test::glTestMain<TestMediaInTiming>(argc, argv);
}

#include "test_mediaintiming.moc"
