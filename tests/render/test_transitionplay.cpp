// SPDX-License-Identifier: GPL-3.0-or-later
// Both clips keep playing through a transition (user issue #45): the outgoing clip plays on into its
// tail handle, the incoming one starts earlier from its head handle. The footage is a white square
// that moves 8 px right per frame, so a pixel tells which source frame a side shows.
#include "RenderTestUtil.h"
#include "core/EffectRegistry.h"
#include "render/Compositor.h"

#include <QProcess>
#include <QTemporaryDir>

using namespace kk;
using namespace kk::test;
using namespace kk::render;

namespace {
constexpr int kW = 320, kH = 180;
}

class TestTransitionPlay : public QObject
{
    Q_OBJECT
    QTemporaryDir m_dir;
    std::unique_ptr<Compositor> m_gpu;

    bool makeFootage()
    {
        QProcess ff;
        ff.start(QStringLiteral("ffmpeg"),
            {"-y", "-v", "error", "-f", "lavfi", "-i", "color=c=0x303030:s=320x180:r=25", "-f", "lavfi",
                "-i", "color=c=white:s=40x40:r=25", "-filter_complex",
                "[0][1]overlay=x='(n-1)*8':y=70[out]", "-map", "[out]", "-frames:v", "40", "-c:v",
                "ffv1", "-pix_fmt", "yuv420p", m_dir.filePath(QStringLiteral("motion.mkv"))});
        return ff.waitForFinished(120000) && ff.exitCode() == 0;
    }

    /// Cut at frame 20 between A (source frames 0..19) and B (source from frame 10), a dissolve of
    /// @p duration frames with @p alignment on B; @p handlesA / @p handlesB: the clips' source
    /// continues after / before what they show (otherwise their media ends / starts there).
    TimelineData timeline(int duration, TransitionAlignment alignment, bool handlesA, bool handlesB)
    {
        TimelineData tl = emptyTimeline(kW, kH);
        ClipData a = mediaClip(tl, QStringLiteral("motion"), 0, 20, 0, handlesA ? 0 : 20 * 40000);
        ClipData b = mediaClip(tl, QStringLiteral("motion"), 20, 20, handlesB ? 10 * 40000 : 0, 0);
        TransitionData t = EffectRegistry::instance().createTransition(QStringLiteral("cross_dissolve"), duration);
        t.alignment = alignment;
        b.transitionIn = t;
        addClip(tl, TrackType::Video, 0, a);
        addClip(tl, TrackType::Video, 0, b);
        return tl;
    }
    int grey(const QImage& img, int x) { return qGray(img.pixel(x, 90)); }

private slots:
    void initTestCase()
    {
        QVERIFY(m_dir.isValid());
        if (!makeFootage())
            QSKIP("ffmpeg cannot make the footage");
        m_gpu = std::make_unique<Compositor>();
        auto map = std::make_shared<MediaPathMap>();
        map->insert(QStringLiteral("motion"), m_dir.filePath(QStringLiteral("motion.mkv")));
        m_gpu->setMediaPaths(map);
    }

    void bothSidesPlayThroughACentredTransition()
    {
        const TimelineData tl = timeline(10, TransitionAlignment::Centre, true, true);
        // Frame 22 is 2 frames after the cut. A shows its source frame 22 (square at x 168..207), not
        // its last frame 19 (144..183); B shows source frame 12 (x 88..127), not its first, 10 (72..111).
        const QImage img = m_gpu->renderImage(snap(tl), 22);
        qInfo("A ahead %d, B ahead %d", grey(img, 200), grey(img, 120));
        QVERIFY(grey(img, 200) > 0x30 + 15); // the outgoing clip plays on
        QVERIFY(grey(img, 120) > 0x30 + 15); // the incoming clip started early and keeps moving
    }

    // Issue 45: clips cut at the end of their media have no handles; the transition placed there
    // keeps its length, both sides show their edge frames and nothing shows through from below.
    void noHandlesStillTransitions()
    {
        TimelineData tl = emptyTimeline(kW, kH);
        addClip(tl, TrackType::Video, 0, mediaClip(tl, QStringLiteral("motion"), 0, 20, 0, 20 * 40000));
        ClipData c = mediaClip(tl, QStringLiteral("motion"), 20, 20, 0, 20 * 40000);
        addClip(tl, TrackType::Video, 0, c);
        TransitionData t
            = EffectRegistry::instance().createTransition(QStringLiteral("cross_dissolve"), 10);
        QVERIFY(editops::placeTransition(tl, c.id, true, t, true));
        const ClipData* clip = editops::clipById(tl, c.id);
        QVERIFY(clip->transitionIn);
        QCOMPARE(clip->transitionIn->duration, int64_t(10));
        // Frame 18 is 2 before the cut: a blend of A (square near x 144) and B's first frame (x 0).
        const QImage img = m_gpu->renderImage(snap(tl), 18);
        int held = 0; // A's last frame (square at x 144..183) keeps showing after the cut
        for (int frame = 20; frame <= 23; ++frame)
            held = std::max(held, grey(m_gpu->renderImage(snap(tl), frame), 150));
        QVERIFY(grey(img, 150) > 0x30 + 5);
        QVERIFY(grey(img, 8) > 0x30 + 5); // B's frame already shows in the window
        QVERIFY2(held > 0x30 + 5, QByteArray::number(held)); // A's held last frame still blends after the cut
    }

    // Resolve: a transition needs both clips' handles. Placed from the library or by a drop it is
    // limited by them (and refused where there are none) instead of freezing a clip's edge frame.
    void placementIsLimitedByTheHandles()
    {
        const auto place = [&](int aTail, int bHead, TransitionAlignment alignment, int frames) {
            TimelineData tl = emptyTimeline(kW, kH);
            addClip(tl, TrackType::Video, 0,
                mediaClip(tl, QStringLiteral("motion"), 0, 20, 0, (20 + aTail) * 40000));
            const quint64 b = [&] {
                ClipData c = mediaClip(tl, QStringLiteral("motion"), 20, 20, bHead * 40000, 100 * 40000);
                addClip(tl, TrackType::Video, 0, c);
                return c.id;
            }();
            TransitionData t
                = EffectRegistry::instance().createTransition(QStringLiteral("cross_dissolve"), frames);
            t.alignment = alignment;
            const bool ok = editops::placeTransition(tl, b, true, t, true);
            const ClipData* clip = editops::clipById(tl, b);
            return ok ? clip->transitionIn->duration : int64_t(0);
        };
        using A = TransitionAlignment;
        QCOMPARE(place(0, 0, A::Centre, 10), 10); // no handles at all: added with freeze frames (issue 45)
        QCOMPARE(place(0, 0, A::StartOnCut, 10), 10);
        QCOMPARE(place(0, 0, A::EndOnCut, 10), 10);
        QCOMPARE(place(10, 10, A::Centre, 10), 10); // both have enough: as asked
        QCOMPARE(place(3, 10, A::Centre, 10), 6); // the outgoing tail after the cut: 2 x 3
        QCOMPARE(place(10, 4, A::Centre, 10), 9); // the incoming head before the cut: 2 x 4 + 1
        QCOMPARE(place(6, 0, A::StartOnCut, 10), 6); // starts on the cut: needs the tail only
        QCOMPARE(place(0, 5, A::EndOnCut, 10), 5); // ends on the cut: needs the head only
        QCOMPARE(place(3, 0, A::StartOnCut, 10), 10); // under half of it: kept, edge frames hold
        QCOMPARE(place(0, 4, A::StartOnCut, 10), 10);
    }
};

QTEST_MAIN(TestTransitionPlay)
#include "test_transitionplay.moc"
