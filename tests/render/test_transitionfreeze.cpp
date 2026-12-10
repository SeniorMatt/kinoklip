// SPDX-License-Identifier: GPL-3.0-or-later
// Transitions on clips without spare frames (user issue #52, after #45): with the preference
// "Transitions without enough media use freeze frames" a newly placed transition may be longer
// than the clips' handles and the missing frames hold the outgoing clip's last and the incoming
// clip's first frame; off (default) the length stays limited by the handles. The render holds the
// frame instead of showing the track below, with the preference on or off.
#include "../timeline/TimelineTestUtils.h"
#include "RenderTestUtil.h"
#include "core/EditBehaviour.h"
#include "core/EffectRegistry.h"
#include "core/MediaPool.h"
#include "render/Compositor.h"
#include "ui/effects/EffectActions.h"

#include <QProcess>
#include <QSettings>
#include <QTemporaryDir>
#include <QUndoStack>

using namespace kk;
using namespace kk::test;
using namespace kk::render;

namespace {
constexpr int kW = 320, kH = 180;
}

class TestTransitionFreeze : public QObject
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

    /// V1: a red solid under everything. V2: clip A [0, 20) showing source frames 0..19 and clip B
    /// [20, 40) showing source frames 0..19 of the same file, no media beyond either (the file
    /// has 40 frames but both clips' sources end / start where they show), a centred dissolve of
    /// @p duration frames on B.
    TimelineData timeline(int duration)
    {
        TimelineData tl = emptyTimeline(kW, kH);
        addClip(tl, TrackType::Video, 0, solidClip(tl, QColor(255, 0, 0), 0, 60));
        ClipData a = mediaClip(tl, QStringLiteral("motion"), 0, 20, 0, 20 * 40000);
        ClipData b = mediaClip(tl, QStringLiteral("motion"), 20, 20, 0, 20 * 40000);
        b.transitionIn = EffectRegistry::instance().createTransition(
            QStringLiteral("cross_dissolve"), duration);
        addClip(tl, TrackType::Video, 1, a);
        addClip(tl, TrackType::Video, 1, b);
        return tl;
    }

private slots:
    void initTestCase()
    {
        initTimelineTestCase("test_transitionfreeze");
        QVERIFY(m_dir.isValid());
        if (!makeFootage())
            QSKIP("ffmpeg cannot make the footage");
        m_gpu = std::make_unique<Compositor>();
        auto map = std::make_shared<MediaPathMap>();
        map->insert(QStringLiteral("motion"), m_dir.filePath(QStringLiteral("motion.mkv")));
        m_gpu->setMediaPaths(map);
    }

    // The issue's picture: past the cut the outgoing clip has no frames left; it shows its last
    // frame, the track below (red) never shows through the dissolve. Before the cut the same for
    // the incoming clip and its first frame.
    void bothSidesHoldTheirEdgeFrame()
    {
        QSettings().setValue(QStringLiteral("edit/transitionFreezeFrames"), true);
        const TimelineData tl = timeline(10); // window [15, 25) around the cut at 20
        for (const int frame : {15, 17, 19, 20, 22, 24}) {
            const QImage img = m_gpu->renderImage(snap(tl), frame);
            const Px p = px(img, 300, 20); // background of the footage
            QVERIFY2(p.r < 0x50 && p.g < 0x50, qPrintable(QStringLiteral("frame %1: %2,%3,%4")
                                                              .arg(frame).arg(p.r).arg(p.g).arg(p.b)));
        }
        // The held frame is the last one: at frame 24 (4 past the cut) the outgoing side still shows
        // source frame 19 (square at x 144..183), the incoming one its frame 4 (x 24..63).
        const QImage late = m_gpu->renderImage(snap(tl), 24);
        QVERIFY(qGray(late.pixel(160, 90)) > 0x30 + 5); // the held last frame of A, 1 - 5/11 faded
        QSettings().remove(QStringLiteral("edit/transitionFreezeFrames"));
    }

    // GitHub issue 52 (second round): the preference is read live. A transition made longer than
    // its media keeps its length when the preference is off, but the side without media is then
    // left out and the track below (red) shows instead of the held edge frame.
    void offShowsTheTrackBelowAndKeepsTheLength()
    {
        const TimelineData tl = timeline(10); // window [15, 25) around the cut at 20, no handles
        QSettings().setValue(QStringLiteral("edit/transitionFreezeFrames"), true);
        // (a different frame each time: the compositor keeps what it rendered for a frame)
        const QImage held = m_gpu->renderImage(snap(tl), 19); // B has no frames before the cut
        QVERIFY(px(held, 300, 20).r < 0x50);
        QSettings().setValue(QStringLiteral("edit/transitionFreezeFrames"), false);
        const QImage off = m_gpu->renderImage(snap(tl), 18);
        const Px p = px(off, 300, 20);
        const QImage off22 = m_gpu->renderImage(snap(tl), 22); // A has no frames after the cut
        const Px q = px(off22, 300, 20);
        const QString seen = QStringLiteral("limit=%1 f18=%2,%3,%4 f22=%5,%6,%7")
                                 .arg(EditBehaviour::limitTransitionsByHandles()).arg(p.r).arg(p.g).arg(p.b)
                                 .arg(q.r).arg(q.g).arg(q.b);
        QVERIFY2(p.r > 0x60 && p.g < 0x50, qPrintable(seen));
        QCOMPARE(tl.videoTracks[1].clips[1].transitionIn->duration, int64_t(10)); // length kept
        QSettings().setValue(QStringLiteral("edit/transitionFreezeFrames"), true);
        const QImage back = m_gpu->renderImage(snap(tl), 17); // switching back restores it
        QVERIFY(px(back, 300, 20).r < 0x50);
        QSettings().remove(QStringLiteral("edit/transitionFreezeFrames"));
    }

    // Issue 45, fourth round: with the clips trimmed for the transition (Resolve's Trim Clips)
    // both clips really play through it: the squares of both move between two transition frames
    // instead of one side holding its edge frame.
    void trimmedClipsPlayBothThroughTheTransition()
    {
        TimelineData tl = emptyTimeline(kW, kH);
        ClipData a = mediaClip(tl, QStringLiteral("motion"), 0, 20, 0, 20 * 40000);
        ClipData b = mediaClip(tl, QStringLiteral("motion"), 20, 20, 0, 20 * 40000);
        addClip(tl, TrackType::Video, 0, a);
        addClip(tl, TrackType::Video, 0, b);
        TransitionData t = EffectRegistry::instance().createTransition(QStringLiteral("cross_dissolve"), 10);
        QVERIFY(editops::placeTransition(tl, b.id, true, t));
        QVERIFY(editops::trimForTransition(tl, b.id, true));
        QCOMPARE(tl.videoTracks[0].clips[0].duration, int64_t(15));
        QCOMPARE(tl.videoTracks[0].clips[1].start, int64_t(15));
        // The window is [10, 20). Outgoing source = frame; incoming source = frame - 10 (its head
        // lost 5 frames).
        const auto bright = [&](const QImage& img, int x) { return px(img, x, 90).r > 0x30 + 10; };
        const QImage f16 = m_gpu->renderImage(snap(tl), 16);
        const QImage f18 = m_gpu->renderImage(snap(tl), 18);
        // The footage's square sits at x = 8 * source frame (40 wide): outgoing frame 16 -> 128..167,
        // frame 18 -> 144..183; incoming source 6 -> 48..87, source 8 -> 64..103.
        QString seen;
        for (const int x : {50, 95, 135, 175})
            seen += QStringLiteral(" x%1: %2 -> %3;").arg(x).arg(px(f16, x, 90).r).arg(px(f18, x, 90).r);
        QVERIFY2(bright(f16, 135) && !bright(f18, 135), qPrintable(seen)); // outgoing moved on
        QVERIFY2(!bright(f16, 175) && bright(f18, 175), qPrintable(seen));
        QVERIFY2(bright(f16, 50) && !bright(f18, 50), qPrintable(seen)); // incoming moved on
        QVERIFY2(!bright(f16, 95) && bright(f18, 95), qPrintable(seen));
    }

    // Placement: off (default) the handles limit a new transition, but where there are none (or
    // under half of the length asked for) it is still added with its full length; on, the whole length the clips allow is placed (1 s centred = 25 frames at 25 fps).
    void placementFollowsThePreference()
    {
        QSettings().remove(QStringLiteral("edit/transitionFreezeFrames"));
        QVERIFY(EditBehaviour::limitTransitionsByHandles());
        QVERIFY(!EditBehaviour::fromSettings().transitionFreezeFrames);
        const auto place = [&](bool freeze) {
            QSettings().setValue(QStringLiteral("edit/transitionFreezeFrames"), freeze);
            TimelineFixture f;
            QString mediaId;
            for (const char* name : {"left", "right"}) {
                MediaItem item;
                item.path = m_dir.filePath(QStringLiteral("motion.mkv"));
                item.name = QString::fromLatin1(name);
                item.info.valid = true;
                item.info.durationUs = 125 * 40000;
                mediaId = f.project.mediaPool()->addItem(item);
                Q_UNUSED(mediaId)
            }
            quint64 right = 0;
            f.project.beginEdit(QStringLiteral("setup"));
            for (int i = 0; i < 2; ++i) {
                ClipData c;
                c.kind = ClipKind::Media;
                c.mediaId = f.project.mediaPool()->items().at(i).id;
                c.start = i * 125; // two 5 s clips, whole media, side by side
                c.duration = 125;
                c.sourceDurationUs = 125 * 40000;
                const quint64 id = editops::overwriteClip(f.data(), {TrackType::Video, 0}, c);
                if (i == 1)
                    right = id;
            }
            f.project.endEdit();
            const bool ok = effectactions::applyTransition(
                f.project, right, QStringLiteral("cross_dissolve"), true, 25);
            const ClipData* clip = editops::clipById(f.view(), right);
            return ok && clip->transitionIn ? clip->transitionIn->duration : int64_t(0);
        };
        QCOMPARE(place(false), int64_t(25)); // no handles: still added, edge frames hold (issue 45 follow-up)
        QCOMPARE(place(true), int64_t(25)); // 1 s centred, 12 frames before and 13 after the cut
        QSettings().remove(QStringLiteral("edit/transitionFreezeFrames"));
    }

    // With partial handles the option lifts the limit and nothing else changes: the frames beyond
    // the handles are held.
    void offKeepsTheHandleLimit()
    {
        QSettings().setValue(QStringLiteral("edit/transitionFreezeFrames"), false);
        TimelineData tl = emptyTimeline(kW, kH);
        ClipData a = mediaClip(tl, QStringLiteral("motion"), 0, 20, 0, 24 * 40000); // 4 frames after
        ClipData b = mediaClip(tl, QStringLiteral("motion"), 20, 20, 4 * 40000, 40 * 40000); // 4 before
        addClip(tl, TrackType::Video, 0, a);
        addClip(tl, TrackType::Video, 0, b);
        const TransitionData t = EffectRegistry::instance().createTransition(QStringLiteral("cross_dissolve"), 14);
        TimelineData limited = tl;
        QVERIFY(editops::placeTransition(limited, b.id, true, t, EditBehaviour::limitTransitionsByHandles()));
        QCOMPARE(editops::clipById(limited, b.id)->transitionIn->duration, int64_t(8)); // 2 x 4
        QSettings().setValue(QStringLiteral("edit/transitionFreezeFrames"), true);
        TimelineData frozen = tl;
        QVERIFY(editops::placeTransition(frozen, b.id, true, t, EditBehaviour::limitTransitionsByHandles()));
        QCOMPARE(editops::clipById(frozen, b.id)->transitionIn->duration, int64_t(14));
        QSettings().remove(QStringLiteral("edit/transitionFreezeFrames"));
    }
};

QTEST_MAIN(TestTransitionFreeze)
#include "test_transitionfreeze.moc"
