// SPDX-License-Identifier: GPL-3.0-or-later
// Offscreen UI tests for TimelineWidget: simulated mouse gestures (move, duplicate, trims,
// roll, slip, blade, rubber band, scrub, header buttons, Esc), drag and drop, zoom and undo.
// Every test asserts the resulting TimelineData and the undo behaviour.
#include "core/RemixOps.h"
#include "core/Retime.h"
#include "TimelineTestUtils.h"
#include "core/EditBehaviour.h"
#include "core/EffectRegistry.h"
#include "core/MediaPool.h"
#include "ui/common/DragMime.h"
#include "ui/timeline/TimelineController.h"
#include "ui/timeline/TimelineWidget.h"

#include <QMimeData>
#include <QTest>
#include <QUndoStack>

using namespace kk;
using namespace kk::test;
using namespace kk::timelinemetrics;
namespace ops = kk::editops;

namespace {
constexpr TrackRef kV1 {TrackType::Video, 0};
constexpr TrackRef kV2 {TrackType::Video, 1};
constexpr TrackRef kA1 {TrackType::Audio, 0};
constexpr TrackRef kA2 {TrackType::Audio, 1};

QString layout(const TimelineData& d, TrackRef ref)
{
    QStringList parts;
    for (const ClipData& c : d.track(ref)->clips)
        parts.append(QStringLiteral("%1:%2").arg(c.start).arg(c.duration));
    return parts.join(QLatin1Char(' '));
}

/// Fixture + controller + a shown 1200x500 widget at a known zoom (no media providers).
struct View
{
    TimelineFixture f;
    TimelineController c {f.ctx};
    TimelineWidget w {f.ctx, &c};

    explicit View(double ppf = 10.0)
    {
        c.connectActions();
        w.setThumbnailProvider({});
        w.setWaveformProvider({});
        w.resize(1200, 500);
        w.show();
        QVERIFY(QTest::qWaitForWindowExposed(&w));
        w.setPixelsPerFrame(ppf, kHeaderWidth);
        w.scrollToFrame(0);
    }
    QWidget* vp() { return w.viewport(); }
    /// View point at frame @p frame (fractional allowed) in the middle of track @p ref.
    QPoint at(double frame, TrackRef ref)
    {
        const TimelineLayout& L = w.layout();
        return QPoint(int(std::lround(L.frameToX(frame))), L.rowRect(L.rowOf(ref)).center().y());
    }
    quint64 put(TrackRef ref, ClipData clip)
    {
        f.project.beginEdit(QStringLiteral("setup"));
        const quint64 id = ops::overwriteClip(f.data(), ref, clip);
        f.project.endEdit();
        return id;
    }
    /// Press at @p from, move in a few steps to @p to, release.
    void drag(QPoint from, QPoint to, Qt::KeyboardModifiers mods = {})
    {
        QTest::mousePress(vp(), Qt::LeftButton, mods, from);
        for (int i = 1; i <= 4; ++i) {
            const QPointF p = from + (to - from) * i / 4;
            if (mods) { // QTest::mouseMove sends no modifiers
                QMouseEvent move(QEvent::MouseMove, p, vp()->mapToGlobal(p), Qt::NoButton,
                    Qt::LeftButton, mods);
                QApplication::sendEvent(vp(), &move);
            } else {
                QTest::mouseMove(vp(), p.toPoint());
            }
        }
        QTest::mouseRelease(vp(), Qt::LeftButton, mods, to);
    }
    /// Like drag(), but every step carries the modifiers (a real mouse move does).
    void dragWithModifiers(QPoint from, QPoint to, Qt::KeyboardModifiers mods)
    {
        QTest::mousePress(vp(), Qt::LeftButton, mods, from);
        for (int i = 1; i <= 4; ++i) {
            const QPointF p = from + (to - from) * i / 4;
            QMouseEvent move(QEvent::MouseMove, p, vp()->mapToGlobal(p), Qt::NoButton,
                Qt::LeftButton, mods);
            QApplication::sendEvent(vp(), &move);
        }
        QTest::mouseRelease(vp(), Qt::LeftButton, mods, to);
    }
    int undoCount() const { return f.project.undoStack()->count(); }
};

/// Sends a drag-enter + drop of @p mime at @p pos to the viewport.
bool drop(QWidget* viewport, QMimeData* mime, QPoint pos, Qt::KeyboardModifiers mods = {})
{
    // Qt 6.12 deprecates the QPoint constructors of the drag events; Qt 6.4 has no QPointF ones.
#if QT_VERSION >= QT_VERSION_CHECK(6, 12, 0)
    const QPointF dragPos(pos);
#else
    const QPoint dragPos(pos);
#endif
    QDragEnterEvent enter(dragPos, Qt::CopyAction, mime, Qt::LeftButton, mods);
    QCoreApplication::sendEvent(viewport, &enter);
    QDragMoveEvent move(dragPos, Qt::CopyAction, mime, Qt::LeftButton, mods);
    QCoreApplication::sendEvent(viewport, &move);
    QDropEvent dropEvent(pos, Qt::CopyAction, mime, Qt::LeftButton, mods);
    QCoreApplication::sendEvent(viewport, &dropEvent);
    return dropEvent.isAccepted();
}
} // namespace

class TestTimelineWidget : public QObject
{
    Q_OBJECT
private slots:
    void initTestCase() { initTimelineTestCase("test_timelinewidget"); }

    // ---- 386: Elastic Wave and the Music Remixer in the timeline ----
    void elasticWavePaintsAndTakesClicks()
    {
        View v(4.0);
        ClipData song = solidClip(0, 200);
        song.kind = ClipKind::Media;
        song.mediaId = QStringLiteral("song");
        song.sourceDurationUs = 60'000'000;
        const quint64 id = v.put(kA1, song);
        const QImage plain = v.vp()->grab().toImage();
        v.c.setElasticShown(id, true);
        QApplication::processEvents();
        const int undo = v.undoCount();
        QTest::mouseDClick(v.vp(), Qt::LeftButton, {}, v.at(100, kA1));
        const auto points = [&] { return retime::speedPoints(*ops::clipById(v.f.view(), id)); };
        QCOMPARE(points(), (QVector<int64_t> {100}));
        QCOMPARE(v.undoCount(), undo + 1);
        QVERIFY(v.vp()->grab().toImage() != plain);
        // Dragging the point stretches the sound; the clip keeps its length.
        v.drag(v.at(100, kA1), v.at(130, kA1));
        QCOMPARE(points(), (QVector<int64_t> {130}));
        QCOMPARE(layout(v.f.view(), kA1), QStringLiteral("0:200"));
        QCOMPARE(v.undoCount(), undo + 2);
        v.f.project.undo();
        QCOMPARE(points(), (QVector<int64_t> {100}));
    }

    void remixedSongShowsItsStripAndIsDraggedLonger()
    {
        View v(1.0);
        const Rational fps = v.f.view().fps;
        const int64_t bar = std::llround(2.0 * fps.num / fps.den); // 120 BPM: two seconds
        ClipData song = solidClip(0, 8 * bar);
        song.kind = ClipKind::Media;
        song.mediaId = QStringLiteral("song");
        song.sourceDurationUs = 60'000'000;
        const quint64 id = v.put(kA1, song);
        remix::Analysis analysis;
        analysis.bpm = 120.0;
        analysis.confidence = 1.0;
        for (int i = 0; i <= 8; ++i)
            analysis.barStarts.append(qint64(i) * 96000);
        analysis.features = QVector<float>(8 * remix::kFeatures, 0.5f);
        v.f.project.beginEdit(QStringLiteral("remix"));
        QVERIFY(remix::startRemix(v.f.data(), id, analysis));
        v.f.project.endEdit();
        const quint64 group = ops::clipById(v.f.view(), id)->remix->group;
        QApplication::processEvents();

        // The strip along the top of the clip, in the colour of the first eight bars.
        const QColor strip = QColor::fromHsv(200, 140, 190);
        auto hasStrip = [&] {
            const QImage image = v.vp()->grab().toImage();
            for (int y = 0; y < image.height(); ++y) {
                const QColor c = image.pixelColor(v.at(6 * bar, kA1).x(), y);
                if (std::abs(c.red() - strip.red()) + std::abs(c.green() - strip.green())
                        + std::abs(c.blue() - strip.blue()) < 12)
                    return true;
            }
            return false;
        };
        QVERIFY(hasStrip());

        const QPoint end = v.at(8 * bar, kA1) - QPoint(2, 0);
        const int undo = v.undoCount();
        v.c.setRemixMode(group, true);
        v.drag(end, v.at(12 * bar, kA1) - QPoint(2, 0));
        const std::vector<ClipData>& clips = v.f.view().track(kA1)->clips;
        QVERIFY(clips.size() > 1);
        const int64_t length = clips.back().start + clips.back().duration;
        QVERIFY2(std::abs(length - 12 * bar) <= 2, qPrintable(QString::number(length)));
        QCOMPARE(v.undoCount(), undo + 1);
        v.f.project.undo();
        QCOMPARE(v.f.view().track(kA1)->clips.size(), size_t(1));
    }

    void dragMoveIsOneUndoStep()
    {
        View v;
        v.put(kV1, solidClip(10, 20));
        const int before = v.undoCount();
        v.drag(v.at(20, kV1), v.at(50, kV1));
        QCOMPARE(layout(v.f.view(), kV1), QStringLiteral("40:20"));
        QCOMPARE(v.undoCount(), before + 1);
        v.f.project.undo();
        QCOMPARE(layout(v.f.view(), kV1), QStringLiteral("10:20"));
    }

    void dragMoveAcrossTracksAndOverwrite()
    {
        View v;
        v.put(kV1, solidClip(10, 20));
        v.put(kV2, solidClip(40, 20));
        // Up to V2, overlapping the clip there by 5 frames: it gets its head cut.
        v.drag(v.at(20, kV1), v.at(45, kV2));
        QCOMPARE(layout(v.f.view(), kV1), QString());
        QCOMPARE(layout(v.f.view(), kV2), QStringLiteral("35:20 55:5"));
        KK_VERIFY_TIMELINE(v.f.view());
    }

    void dragBackAndForthDoesNotChewNeighbours()
    {
        View v;
        v.put(kV1, solidClip(0, 10));
        v.put(kV1, solidClip(30, 10));
        // Move the first clip over the second and back within one gesture: the second clip
        // must be intact because every update starts again from the press-time state.
        const QPoint from = v.at(5, kV1);
        QTest::mousePress(v.vp(), Qt::LeftButton, {}, from);
        QTest::mouseMove(v.vp(), from + QPoint(50, 0));
        QTest::mouseMove(v.vp(), v.at(35, kV1));
        QTest::mouseMove(v.vp(), v.at(15, kV1));
        QTest::mouseRelease(v.vp(), Qt::LeftButton, {}, v.at(15, kV1));
        QCOMPARE(layout(v.f.view(), kV1), QStringLiteral("10:10 30:10"));
    }

    void linkedClipsMoveTogether()
    {
        View v;
        const quint64 a = v.put(kV1, solidClip(10, 20));
        const quint64 b = v.put(kA1, solidClip(10, 20));
        v.f.project.beginEdit(QStringLiteral("link"));
        ops::linkClips(v.f.data(), {a, b});
        v.f.project.endEdit();
        v.drag(v.at(20, kV1), v.at(30, kV1));
        QCOMPARE(layout(v.f.view(), kV1), QStringLiteral("20:20"));
        QCOMPARE(layout(v.f.view(), kA1), QStringLiteral("20:20"));
        // Linked selection off: only the grabbed clip moves.
        v.c.setLinkedSelection(false);
        v.f.selection.clear();
        v.drag(v.at(30, kV1), v.at(40, kV1));
        QCOMPARE(layout(v.f.view(), kV1), QStringLiteral("30:20"));
        QCOMPARE(layout(v.f.view(), kA1), QStringLiteral("20:20"));
    }

    void linkedClipsMoveAcrossTracksTogether()
    {
        // Like Resolve: dragging linked video from V1 to V2 takes its audio from A1 to A2.
        View v;
        const quint64 a = v.put(kV1, solidClip(10, 20));
        const quint64 b = v.put(kA1, solidClip(10, 20));
        v.f.project.beginEdit(QStringLiteral("link"));
        ops::linkClips(v.f.data(), {a, b});
        v.f.project.endEdit();
        v.drag(v.at(20, kV1), v.at(20, kV2));
        QCOMPARE(layout(v.f.view(), kV1), QString());
        QCOMPARE(layout(v.f.view(), kV2), QStringLiteral("10:20"));
        QCOMPARE(layout(v.f.view(), kA1), QString());
        QCOMPARE(layout(v.f.view(), kA2), QStringLiteral("10:20"));
        // And back down again.
        v.drag(v.at(20, kV2), v.at(20, kV1));
        QCOMPARE(layout(v.f.view(), kV1), QStringLiteral("10:20"));
        QCOMPARE(layout(v.f.view(), kA1), QStringLiteral("10:20"));
        KK_VERIFY_TIMELINE(v.f.view());
    }

    void linkedVideoMovesUpWhenAudioCannotFollow()
    {
        // Only one audio track: the video still moves up, the audio keeps its track.
        View v;
        v.f.project.beginEdit(QStringLiteral("tracks"));
        QVERIFY(ops::removeTrack(v.f.data(), kA2));
        v.f.project.endEdit();
        const quint64 a = v.put(kV1, solidClip(10, 20));
        const quint64 b = v.put(kA1, solidClip(10, 20));
        v.f.project.beginEdit(QStringLiteral("link"));
        ops::linkClips(v.f.data(), {a, b});
        v.f.project.endEdit();
        v.drag(v.at(20, kV1), v.at(30, kV2));
        QCOMPARE(layout(v.f.view(), kV2), QStringLiteral("20:20"));
        QCOMPARE(layout(v.f.view(), kA1), QStringLiteral("20:20"));
        KK_VERIFY_TIMELINE(v.f.view());
    }

    void movingPastOutermostTrackCreatesTrack()
    {
        // Like Resolve: dragging a clip above the top video track creates V3 for it; its linked
        // audio gets A3. One undo step removes both again.
        View v;
        const quint64 a = v.put(kV2, solidClip(10, 20));
        const quint64 b = v.put(kA2, solidClip(10, 20));
        v.f.project.beginEdit(QStringLiteral("link"));
        ops::linkClips(v.f.data(), {a, b});
        v.f.project.endEdit();
        const int steps = v.undoCount();
        const TimelineLayout& L = v.w.layout();
        const QRect top = L.rowRect(L.rowOf(kV2));
        QVERIFY(top.top() - 12 > kRulerHeight);
        v.drag(v.at(20, kV2), QPoint(v.at(20, kV2).x(), top.top() - 12));
        const TimelineData& d = v.f.project.timeline()->data();
        QCOMPARE(int(d.videoTracks.size()), 3);
        QCOMPARE(int(d.audioTracks.size()), 3);
        const TrackRef v3 {TrackType::Video, 2};
        const TrackRef a3 {TrackType::Audio, 2};
        QCOMPARE(layout(v.f.view(), v3), QStringLiteral("10:20"));
        QCOMPARE(layout(v.f.view(), a3), QStringLiteral("10:20"));
        QCOMPARE(layout(v.f.view(), kV2), QString());
        QCOMPARE(v.undoCount(), steps + 1);
        v.f.project.undoStack()->undo();
        QCOMPARE(int(v.f.project.timeline()->data().videoTracks.size()), 2);
        QCOMPARE(layout(v.f.view(), kV2), QStringLiteral("10:20"));

        // An audio clip dragged below the bottom audio track gets a new A3 (only one, however
        // far the pointer goes).
        const quint64 c = v.put(kA1, solidClip(40, 10));
        Q_UNUSED(c);
        const QRect bottom = L.rowRect(L.rowOf(kA2));
        QVERIFY(bottom.bottom() + 40 < v.vp()->height());
        v.drag(v.at(45, kA1), QPoint(v.at(45, kA1).x(), bottom.bottom() + 40));
        QCOMPARE(int(v.f.project.timeline()->data().audioTracks.size()), 3);
        QCOMPARE(int(v.f.project.timeline()->data().videoTracks.size()), 2);
        QCOMPARE(layout(v.f.view(), a3), QStringLiteral("40:10"));
        KK_VERIFY_TIMELINE(v.f.view());
    }

    void altDragDuplicates()
    {
        View v;
        const quint64 a = v.put(kV1, solidClip(10, 20));
        v.drag(v.at(20, kV1), v.at(60, kV1), Qt::AltModifier);
        QCOMPARE(layout(v.f.view(), kV1), QStringLiteral("10:20 50:20"));
        QVERIFY(!v.f.selection.isSelected(a)); // the copy is selected
        QCOMPARE(v.f.selection.clips().size(), 1);
        KK_VERIFY_TIMELINE(v.f.view());
    }

    // Owner bug: an Alt-drag onto another track showed no copy there (only on the same track).
    // Resolve: Alt-drag copies; the copy overwrites what lies under it on the target track.
    void altDragVideoOnlyToAnotherTrack_data()
    {
        QTest::addColumn<bool>("up");
        QTest::addColumn<bool>("occupied");
        QTest::newRow("up empty") << true << false;
        QTest::newRow("up occupied") << true << true;
        QTest::newRow("down empty") << false << false;
        QTest::newRow("down occupied") << false << true;
    }
    void altDragVideoOnlyToAnotherTrack()
    {
        QFETCH(bool, up);
        QFETCH(bool, occupied);
        View v;
        const TrackRef from = up ? kV1 : kV2;
        const TrackRef to = up ? kV2 : kV1;
        const quint64 a = v.put(from, solidClip(10, 20));
        if (occupied)
            v.put(to, solidClip(0, 50));
        v.dragWithModifiers(v.at(20, from), v.at(30, to), Qt::AltModifier);
        QCOMPARE(layout(v.f.view(), from), QStringLiteral("10:20")); // the original stays
        QVERIFY(ops::clipById(v.f.view(), a));
        QCOMPARE(layout(v.f.view(), to),
            occupied ? QStringLiteral("0:20 20:20 40:10") : QStringLiteral("20:20"));
        QCOMPARE(v.f.selection.clips().size(), 1);
        QVERIFY(v.f.selection.clips().first() != a); // the copy is selected
        const auto loc = ops::findClip(v.f.view(), v.f.selection.clips().first());
        QVERIFY(loc && loc->track == to);
        KK_VERIFY_TIMELINE(v.f.view());
        v.f.project.undo();
        QCOMPARE(layout(v.f.view(), to), occupied ? QStringLiteral("0:50") : QString());
    }

    void altDragLinkedPairToAnotherTrack()
    {
        for (const bool up : {true, false}) {
            View v;
            const TrackRef vf = up ? kV1 : kV2, vt = up ? kV2 : kV1;
            const TrackRef af = up ? kA1 : kA2, at = up ? kA2 : kA1;
            const quint64 a = v.put(vf, solidClip(10, 20));
            const quint64 b = v.put(af, solidClip(10, 20));
            ops::linkClips(v.f.data(), {a, b});
            v.put(vt, solidClip(0, 15)); // video target occupied, audio target empty
            v.dragWithModifiers(v.at(20, vf), v.at(30, vt), Qt::AltModifier);
            QCOMPARE(layout(v.f.view(), vf), QStringLiteral("10:20"));
            QCOMPARE(layout(v.f.view(), af), QStringLiteral("10:20"));
            QCOMPARE(layout(v.f.view(), vt), QStringLiteral("0:15 20:20"));
            QCOMPARE(layout(v.f.view(), at), QStringLiteral("20:20"));
            QCOMPARE(v.f.selection.clips().size(), 2);
            KK_VERIFY_TIMELINE(v.f.view());
        }
    }

    void altDragSeveralClipsToAnotherTrack()
    {
        for (const bool up : {true, false}) {
            View v;
            const TrackRef from = up ? kV1 : kV2, to = up ? kV2 : kV1;
            const quint64 a = v.put(from, solidClip(10, 10));
            const quint64 b = v.put(from, solidClip(30, 10));
            v.f.selection.setClips({a, b});
            v.dragWithModifiers(v.at(15, from), v.at(15, to), Qt::AltModifier);
            QCOMPARE(layout(v.f.view(), from), QStringLiteral("10:10 30:10"));
            QCOMPARE(layout(v.f.view(), to), QStringLiteral("10:10 30:10"));
            QCOMPARE(v.f.selection.clips().size(), 2);
            KK_VERIFY_TIMELINE(v.f.view());
        }
    }

    void altDragAudioOnlyToAnotherTrack()
    {
        for (const bool up : {true, false}) {
            View v;
            const TrackRef from = up ? kA1 : kA2, to = up ? kA2 : kA1;
            v.put(from, solidClip(10, 20));
            v.dragWithModifiers(v.at(20, from), v.at(30, to), Qt::AltModifier);
            QCOMPARE(layout(v.f.view(), from), QStringLiteral("10:20"));
            QCOMPARE(layout(v.f.view(), to), QStringLiteral("20:20"));
            KK_VERIFY_TIMELINE(v.f.view());
        }
    }

    void moveSnapsToEdges()
    {
        View v(2.0); // 8 px snap = 4 frames
        v.put(kV1, solidClip(0, 50));
        v.put(kV2, solidClip(100, 20));
        // Drop the V2 clip's start 3 frames after V1's end: it snaps to 50.
        v.drag(v.at(110, kV2), v.at(63, kV2));
        QCOMPARE(layout(v.f.view(), kV2), QStringLiteral("50:20"));
        v.c.setSnapping(false);
        v.drag(v.at(60, kV2), v.at(73, kV2)); // ends 3 frames past V1's end: no snap
        QCOMPARE(layout(v.f.view(), kV2), QStringLiteral("63:20"));
    }

    // Spec 11.10: holding Shift during a drag inverts snapping (off when it is on, on when off).
    void shiftInvertsSnapping()
    {
        View v(2.0); // 8 px snap = 4 frames
        v.put(kV1, solidClip(0, 50));
        v.put(kV2, solidClip(100, 20));
        v.drag(v.at(110, kV2), v.at(63, kV2), Qt::ShiftModifier); // snapping on, Shift: no snap
        QCOMPARE(layout(v.f.view(), kV2), QStringLiteral("53:20"));
        v.c.setSnapping(false);
        // 6 frames left would start it at 47, 3 frames before V1's end: Shift snaps it to 50.
        v.f.selection.clear(); // Shift-pressing a selected clip would deselect it
        v.drag(v.at(63, kV2), v.at(57, kV2), Qt::ShiftModifier);
        QCOMPARE(layout(v.f.view(), kV2), QStringLiteral("50:20"));
        QVERIFY(!v.c.snapping()); // the setting itself is unchanged
    }

    void trimWithGapInSelectTool()
    {
        View v;
        v.put(kV1, solidClip(10, 20));
        v.put(kV1, solidClip(50, 20));
        // Tail: grab 2 px inside the edge, drag +5 frames.
        const QPoint tail = v.at(30, kV1) - QPoint(2, 0);
        v.drag(tail, tail + QPoint(50, 0));
        QCOMPARE(layout(v.f.view(), kV1), QStringLiteral("10:25 50:20"));
        // Head of the second clip: -10 frames is limited by the first clip's new end.
        const QPoint head = v.at(50, kV1) + QPoint(2, 0);
        v.drag(head, head - QPoint(200, 0));
        QCOMPARE(layout(v.f.view(), kV1), QStringLiteral("10:25 35:35"));
    }

    void rippleTrimInTrimTool()
    {
        View v;
        v.put(kV1, solidClip(10, 20));
        v.put(kV1, solidClip(40, 20));
        v.c.setTool(TimelineTool::Trim);
        const QPoint tail = v.at(30, kV1) - QPoint(2, 0);
        v.drag(tail, tail - QPoint(50, 0));
        QCOMPARE(layout(v.f.view(), kV1), QStringLiteral("10:15 35:20"));
    }

    // Owner reports 1.8.2: a ripple trim by mouse moves every sync-locked track the same way
    // (Trim tool, Selection tool with ripple edge trims as on the Cut page), the locked and the
    // sync-off tracks stay; no gap or overlap appears.
    void rippleTrimByMouseKeepsSyncLockedTracksInSync_data()
    {
        QTest::addColumn<bool>("trimTool");
        QTest::addColumn<bool>("head");
        QTest::addColumn<int>("frames");
        QTest::newRow("trim tool tail shorter") << true << false << -6;
        QTest::newRow("trim tool tail longer") << true << false << 7;
        QTest::newRow("trim tool head shorter") << true << true << 5;
        QTest::newRow("selection tool tail shorter") << false << false << -6;
        QTest::newRow("selection tool head shorter") << false << true << 5;
    }
    void rippleTrimByMouseKeepsSyncLockedTracksInSync()
    {
        QFETCH(bool, trimTool);
        QFETCH(bool, head);
        QFETCH(int, frames);
        View v;
        TimelineViewOptions options;
        options.rippleEdgeTrims = true;
        v.w.setViewOptions(options);
        const quint64 a = v.put(kV1, solidClip(20, 30));
        const quint64 b = v.put(kA1, solidClip(20, 30));
        ops::linkClips(v.f.data(), {a, b});
        v.put(kV1, solidClip(60, 10));
        v.put(kV2, solidClip(10, 70)); // spans the whole edit
        v.put(kA2, solidClip(55, 20)); // starts after the edit point
        v.f.data().audioTracks[1].syncLock = false; // A2 holds its place
        v.f.data().videoTracks[1].syncLock = true;
        if (trimTool)
            v.c.setTool(TimelineTool::Trim);
        const QPoint edge = head ? v.at(20, kV1) + QPoint(2, 0) : v.at(50, kV1) - QPoint(2, 0);
        v.drag(edge, edge + QPoint(frames * 10, 0));
        const TimelineData& d = v.f.view();
        KK_VERIFY_TIMELINE(d);
        QCOMPARE(layout(d, kA2), QStringLiteral("55:20")); // sync lock off: untouched
        // The linked pair trims together and V1's next clip follows by the same amount.
        const int64_t shift = head ? -frames : frames;
        QCOMPARE(d.videoTracks[0].clips.back().start, int64_t(60 + shift));
        // V2 (sync lock on): shorter = the same frames leave it; longer = it is cut at the edit
        // point and the later half moves right, a gap opens.
        int64_t total = 0;
        for (const ClipData& c : d.videoTracks[1].clips)
            total += c.duration;
        QCOMPARE(total, shift < 0 ? int64_t(70 + shift) : int64_t(70));
        if (shift > 0)
            QCOMPARE(d.videoTracks[1].clips.back().start, int64_t(50 + shift));
        QCOMPARE(d.videoTracks[1].clips.front().start, int64_t(10));
    }

    void rollAtEditPointInTrimTool()
    {
        View v;
        v.put(kV1, solidClip(10, 20));
        v.put(kV1, solidClip(30, 20));
        v.c.setTool(TimelineTool::Trim);
        const QPoint cut = v.at(30, kV1) + QPoint(2, 0);
        v.drag(cut, cut + QPoint(70, 0));
        QCOMPARE(layout(v.f.view(), kV1), QStringLiteral("10:27 37:13"));
    }

    void slipInTrimTool()
    {
        View v;
        ClipData c = solidClip(10, 20);
        c.kind = ClipKind::Media;
        c.sourceInUs = 40 * 40000; // 40 frames into a 200 frame source
        c.sourceDurationUs = 200 * 40000;
        const quint64 id = v.put(kV1, c);
        v.c.setTool(TimelineTool::Trim);
        // Dragging right by 10 frames shows earlier material.
        v.drag(v.at(20, kV1), v.at(30, kV1));
        QCOMPARE(layout(v.f.view(), kV1), QStringLiteral("10:20"));
        QCOMPARE(ops::clipById(v.f.view(), id)->sourceInUs, int64_t(30 * 40000));
    }

    void bladeSplitsLinkedClips()
    {
        View v;
        const quint64 a = v.put(kV1, solidClip(10, 20));
        const quint64 b = v.put(kA1, solidClip(10, 20));
        v.f.project.beginEdit(QStringLiteral("link"));
        ops::linkClips(v.f.data(), {a, b});
        v.f.project.endEdit();
        v.c.setSnapping(false);
        v.f.actions.action(QStringLiteral("tool.blade"))->trigger();
        const int before = v.undoCount();
        QTest::mouseClick(v.vp(), Qt::LeftButton, {}, v.at(17, kV1));
        QCOMPARE(layout(v.f.view(), kV1), QStringLiteral("10:7 17:13"));
        QCOMPARE(layout(v.f.view(), kA1), QStringLiteral("10:7 17:13"));
        QCOMPARE(v.undoCount(), before + 1);
        v.f.project.undo();
        QCOMPARE(layout(v.f.view(), kV1), QStringLiteral("10:20"));
        QCOMPARE(layout(v.f.view(), kA1), QStringLiteral("10:20"));
    }

    void escapeCancelsDrag()
    {
        View v;
        v.put(kV1, solidClip(10, 20));
        const int before = v.undoCount();
        const QPoint from = v.at(20, kV1);
        QTest::mousePress(v.vp(), Qt::LeftButton, {}, from);
        QTest::mouseMove(v.vp(), from + QPoint(100, 0));
        QTest::mouseMove(v.vp(), from + QPoint(200, 0));
        QCOMPARE(layout(v.f.view(), kV1), QStringLiteral("30:20")); // live update
        QTest::keyClick(&v.w, Qt::Key_Escape);
        QCOMPARE(layout(v.f.view(), kV1), QStringLiteral("10:20"));
        QTest::mouseRelease(v.vp(), Qt::LeftButton, {}, from + QPoint(200, 0));
        QCOMPARE(layout(v.f.view(), kV1), QStringLiteral("10:20"));
        QCOMPARE(v.undoCount(), before);
    }

    void clickAndRubberBandSelection()
    {
        View v;
        const quint64 a = v.put(kV1, solidClip(10, 10));
        const quint64 b = v.put(kV2, solidClip(30, 10));
        const quint64 c = v.put(kV1, solidClip(60, 10));
        QTest::mouseClick(v.vp(), Qt::LeftButton, {}, v.at(15, kV1));
        QCOMPARE(v.f.selection.clips(), QVector<quint64> {a});
        QTest::mouseClick(v.vp(), Qt::LeftButton, Qt::ControlModifier, v.at(65, kV1));
        QCOMPARE(v.f.selection.clips().size(), 2);
        QTest::mouseClick(v.vp(), Qt::LeftButton, Qt::ShiftModifier, v.at(15, kV1));
        QCOMPARE(v.f.selection.clips(), QVector<quint64> {c});
        // Click on empty space clears; a band from empty space selects what it touches.
        QTest::mouseClick(v.vp(), Qt::LeftButton, {}, v.at(50, kV1));
        QVERIFY(v.f.selection.clips().isEmpty());
        v.drag(v.at(5, kV2) - QPoint(0, 10), v.at(35, kV1));
        QCOMPARE(v.f.selection.clips().size(), 2);
        QVERIFY(v.f.selection.isSelected(a));
        QVERIFY(v.f.selection.isSelected(b));
    }

    // 7.5: the band also starts in the empty space above the top track.
    void rubberBandFromAboveTheTracks()
    {
        View v;
        v.w.resize(v.w.width(), 900);
        QTest::qWait(0);
        const quint64 a = v.put(kV1, solidClip(10, 10));
        const quint64 b = v.put(kV1, solidClip(30, 10));
        const quint64 c = v.put(kV1, solidClip(60, 10));
        QPoint above = v.at(5, kV2);
        above.setY(kRulerHeight + 2);
        const auto hit = v.w.layout().hitTest(v.f.project.timeline()->data(), above);
        QCOMPARE(hit.area, TimelineHit::Area::None);

        v.drag(above, v.at(35, kV1));
        QCOMPARE(v.f.selection.clips().size(), 2);
        QVERIFY(v.f.selection.isSelected(a) && v.f.selection.isSelected(b));
        // A plain click there clears the selection.
        QTest::mouseClick(v.vp(), Qt::LeftButton, {}, above);
        QVERIFY(v.f.selection.clips().isEmpty());
        Q_UNUSED(c);
    }

    void scrubRulerMovesPlayhead()
    {
        View v;
        v.c.setSnapping(false);
        const int x = int(v.w.layout().frameToX(42.3));
        QTest::mousePress(v.vp(), Qt::LeftButton, {}, QPoint(x, 10));
        QCOMPARE(v.f.project.timeline()->playhead(), int64_t(42));
        QTest::mouseMove(v.vp(), QPoint(int(v.w.layout().frameToX(77)), 10));
        QTest::mouseRelease(v.vp(), Qt::LeftButton, {}, QPoint(int(v.w.layout().frameToX(77)), 10));
        QCOMPARE(v.f.project.timeline()->playhead(), int64_t(77));
    }

    void headerButtonsToggleTrackState()
    {
        View v;
        const TimelineLayout& L = v.w.layout();
        const int row = L.rowOf(kA1);
        QTest::mouseClick(
            v.vp(), Qt::LeftButton, {}, L.headerButtonRect(row, HeaderButton::Mute).center());
        QVERIFY(v.f.view().audioTracks[0].muted);
        QTest::mouseClick(
            v.vp(), Qt::LeftButton, {}, L.headerButtonRect(row, HeaderButton::Lock).center());
        QVERIFY(v.f.view().audioTracks[0].locked);
        QTest::mouseClick(
            v.vp(), Qt::LeftButton, {}, L.headerButtonRect(row, HeaderButton::Target).center());
        QCOMPARE(v.c.targetAudioTrack(), -1);
        // Locked: a drag does not move clips.
        v.put(kA1, solidClip(10, 20));
        v.drag(v.at(20, kA1), v.at(50, kA1));
        QCOMPARE(layout(v.f.view(), kA1), QString());
    }

    void headerToggleStatesAreClearlyDifferent()
    {
        // #85: on and off must differ by more than a slight tint of the glyph.
        View v;
        const TimelineLayout& L = v.w.layout();
        const int row = L.rowOf(kA1);
        auto shot = [&](HeaderButton b) {
            return v.vp()->grab(L.headerButtonRect(row, b)).toImage();
        };
        auto differing = [](const QImage& a, const QImage& b) {
            int n = 0;
            for (int y = 0; y < a.height(); ++y)
                for (int x = 0; x < a.width(); ++x)
                    if (a.pixel(x, y) != b.pixel(x, y))
                        ++n;
            return n;
        };
        for (HeaderButton b : {HeaderButton::Lock, HeaderButton::SyncLock, HeaderButton::AutoSelect}) {
            const QImage before = shot(b);
            QTest::mouseClick(v.vp(), Qt::LeftButton, {}, L.headerButtonRect(row, b).center());
            const QImage after = shot(b);
            QVERIFY2(differing(before, after) > 20, "on and off look nearly the same");
        }
    }

    void resizeTrackByDraggingHeaderEdge()
    {
        View v;
        const TimelineLayout& L = v.w.layout();
        const QRect r = L.rowRect(L.rowOf(kV2));
        // #37: video tracks stack upwards from the divider, so their free edge is the top one and
        // dragging it up makes the track taller (Resolve).
        const QPoint edge(100, r.top());
        v.drag(edge, edge - QPoint(0, 30));
        QCOMPARE(v.f.view().videoTracks[1].height, defaultVideoHeight() + 30);
        // The bottom edge of a video track is not a resize handle; an audio track resizes there.
        const QRect r1 = L.rowRect(L.rowOf(kV1));
        QCOMPARE(L.hitTest(v.f.view(), QPointF(100, r1.bottom() - 2)).area, TimelineHit::Area::Header);
        const QRect ra = L.rowRect(L.rowOf(kA1));
        const QPoint aEdge(100, ra.bottom());
        v.drag(aEdge, aEdge + QPoint(0, 12));
        QCOMPARE(v.f.view().audioTracks[0].height, defaultAudioHeight() + 12);
    }

    // #37: the gap between the video and the audio rows is a handle; it moves the divider and the
    // position is part of the timeline's view state.
    void dividerCanBeDraggedAndIsSaved()
    {
        View v;
        const TimelineLayout& L = v.w.layout();
        const int y0 = L.dividerY();
        QVERIFY(L.maxScrollY() == 0); // the rows fit: the divider can move
        const QPoint grab(100, y0 + 1);
        QCOMPARE(L.hitTest(v.f.view(), QPointF(grab)).area, TimelineHit::Area::Divider);
        v.drag(grab, grab - QPoint(0, 20));
        QCOMPARE(L.dividerY(), y0 - 20);
        QCOMPARE(v.f.project.viewState(v.f.project.activeTimelineUid()).dividerShift, -20);
        // The cursor shape follows the hit (a mouse move over the gap)
        QCOMPARE(L.hitTest(v.f.view(), QPointF(100, L.dividerY() + 1)).area,
            TimelineHit::Area::Divider);
    }

    // #27: Hide Audio Tracks gives the room to the video tracks and is saved per timeline.
    void audioTracksCanBeHidden()
    {
        View v;
        const TimelineLayout& L = v.w.layout();
        QVERIFY(L.rowOf(kA1) >= 0);
        const int videoBottom = L.rowRect(L.rowOf(kV1)).bottom();
        v.w.setAudioTracksHidden(true);
        QCOMPARE(L.rowOf(kA1), -1);
        QVERIFY(L.rowOf(kV1) >= 0);
        QVERIFY(L.rowRect(L.rowOf(kV1)).bottom() >= videoBottom - 1);
        QVERIFY(v.f.project.viewState(v.f.project.activeTimelineUid()).audioHidden);
        // The audio space goes too: V1 sits at the bottom of the track area (user issue #27).
        const int bottom = L.rowRect(L.rowOf(kV1)).bottom() + 1;
        QVERIFY2(bottom == v.w.viewport()->height(), qPrintable(QString::number(bottom)));
        v.w.setAudioTracksHidden(false);
        QVERIFY(L.rowOf(kA1) >= 0);
        QVERIFY(!v.f.project.viewState(v.f.project.activeTimelineUid()).audioHidden);
    }

    void dropMediaOverwritesAndCtrlInserts()
    {
        View v;
        MediaItem item;
        item.path = QStringLiteral("/nonexistent/a.mp4");
        item.name = QStringLiteral("a.mp4");
        item.info.valid = item.info.hasVideo = item.info.hasAudio = true;
        item.info.durationUs = 2'000'000; // 50 frames
        const QString id = v.f.project.mediaPool()->addItem(item);
        v.put(kV1, solidClip(0, 100));
        v.c.setSnapping(false);

        auto* mime = new QMimeData;
        mime->setData(QLatin1String(mime::MediaItems), id.toUtf8());
        QVERIFY(drop(v.vp(), mime, v.at(20, kV1)));
        QCOMPARE(layout(v.f.view(), kV1), QStringLiteral("0:20 20:50 70:30"));
        QCOMPARE(layout(v.f.view(), kA1), QStringLiteral("20:50"));
        const ClipData& clip = v.f.view().videoTracks[0].clips[1];
        QVERIFY(clip.linkGroup != 0);
        QCOMPARE(v.f.view().audioTracks[0].clips[0].linkGroup, clip.linkGroup);

        QVERIFY(drop(v.vp(), mime, v.at(0, kV1), Qt::ControlModifier));
        QCOMPARE(layout(v.f.view(), kV1), QStringLiteral("0:50 50:20 70:50 120:30"));
        delete mime;
        KK_VERIFY_TIMELINE(v.f.view());
    }

    void dropEffectsTransitionsAndTitles()
    {
        View v;
        const quint64 a = v.put(kV1, solidClip(0, 50));
        const quint64 b = v.put(kV1, solidClip(50, 50));
        v.c.setSnapping(false);
        QMimeData effect;
        effect.setData(QLatin1String(mime::Effect), "gaussian_blur");
        QVERIFY(drop(v.vp(), &effect, v.at(20, kV1)));
        QCOMPARE(ops::clipById(v.f.view(), a)->effects.size(), 1);
        QCOMPARE(ops::clipById(v.f.view(), a)->effects[0].type, QStringLiteral("gaussian_blur"));
        // A video effect is refused on an audio track.
        v.put(kA1, solidClip(0, 50));
        QVERIFY(!drop(v.vp(), &effect, v.at(20, kA1)));

        QMimeData transition;
        transition.setData(QLatin1String(mime::Effect), "cross_dissolve");
        QVERIFY(drop(v.vp(), &transition, v.at(45, kV1))); // tail of a touching b
        QVERIFY(ops::clipById(v.f.view(), b)->transitionIn);
        QCOMPARE(ops::clipById(v.f.view(), b)->transitionIn->duration, int64_t(25));

        QMimeData title;
        title.setData(QLatin1String(mime::Effect), "text_title");
        QVERIFY(drop(v.vp(), &title, v.at(10, kV2)));
        QCOMPARE(layout(v.f.view(), kV2), QStringLiteral("10:125"));
        QCOMPARE(v.f.view().videoTracks[1].clips[0].kind, ClipKind::Title);
    }

    void dropOnAnExistingTransitionOnlyChangesItsType_data()
    {
        QTest::addColumn<bool>("audio");
        QTest::addColumn<QString>("oldType");
        QTest::addColumn<QString>("newType");
        QTest::newRow("video") << false << QStringLiteral("cross_dissolve") << QStringLiteral("dip_to_color");
        QTest::newRow("audio") << true << QStringLiteral("audio_crossfade_0db")
                               << QStringLiteral("audio_crossfade_3db");
    }

    /// Issue 75: a drop on a cut that has a transition changes the type only; the length and the
    /// alignment stay (as with "Add to Selected Edit Point"); undo brings the old one back.
    void dropOnAnExistingTransitionOnlyChangesItsType()
    {
        QFETCH(bool, audio);
        QFETCH(QString, oldType);
        QFETCH(QString, newType);
        View v;
        const TrackRef track = audio ? kA1 : kV1;
        const quint64 left = v.put(track, solidClip(0, 100));
        const quint64 right = v.put(track, solidClip(100, 100));
        v.c.setSnapping(false);
        TransitionData old = EffectRegistry::instance().createTransition(oldType, 60);
        old.alignment = TransitionAlignment::StartOnCut;
        v.f.project.beginEdit(QStringLiteral("setup"));
        QVERIFY(ops::placeTransition(v.f.data(), right, true, old));
        v.f.project.endEdit();
        const TransitionData before = *ops::clipById(v.f.view(), right)->transitionIn;
        QCOMPARE(before.duration, int64_t(60));
        QMimeData mime;
        mime.setData(QLatin1String(mime::Effect), newType.toUtf8());
        // On the head half of the right clip and on the tail half of the left clip (the same cut).
        for (const double frame : {105.0, 95.0}) {
            const int undo = v.f.project.undoStack()->index();
            QVERIFY(drop(v.vp(), &mime, v.at(frame, track)));
            const auto& now = ops::clipById(v.f.view(), right)->transitionIn;
            QVERIFY(now);
            QCOMPARE(now->type, newType);
            QCOMPARE(now->duration, before.duration);
            QCOMPARE(now->alignment, before.alignment);
            QVERIFY(!ops::clipById(v.f.view(), left)->transitionOut);
            QCOMPARE(v.f.project.undoStack()->index(), undo + 1);
            v.f.project.undoStack()->undo();
            QCOMPARE(ops::clipById(v.f.view(), right)->transitionIn, std::optional<TransitionData>(before));
        }
    }

    void spec13_14_dropAudioTransitionOnAudioCut()
    {
        View v;
        const quint64 va = v.put(kV1, solidClip(0, 50));
        const quint64 vb = v.put(kV1, solidClip(50, 50));
        const quint64 aa = v.put(kA1, solidClip(0, 50));
        const quint64 ab = v.put(kA1, solidClip(50, 50));
        v.c.setSnapping(false);
        QMimeData audio;
        audio.setData(QLatin1String(mime::Effect), "audio_crossfade_0db");
        // On a video cut: refused, nothing changes.
        QVERIFY(!drop(v.vp(), &audio, v.at(45, kV1)));
        QVERIFY(!ops::clipById(v.f.view(), vb)->transitionIn);
        QVERIFY(!ops::clipById(v.f.view(), va)->transitionOut);
        // On the audio cut (tail of a touching clip): stored on the incoming clip, centred.
        QVERIFY(drop(v.vp(), &audio, v.at(45, kA1)));
        const auto& t = ops::clipById(v.f.view(), ab)->transitionIn;
        QVERIFY(t);
        QCOMPARE(t->type, QStringLiteral("audio_crossfade_0db"));
        QCOMPARE(t->duration, int64_t(25));
        QCOMPARE(t->alignment, TransitionAlignment::Centre);
        // At the free start of the first audio clip: a fade from silence.
        QVERIFY(drop(v.vp(), &audio, v.at(5, kA1)));
        QVERIFY(ops::clipById(v.f.view(), aa)->transitionIn);
        // A video transition is refused on audio.
        QMimeData video;
        video.setData(QLatin1String(mime::Effect), "cross_dissolve");
        QVERIFY(!drop(v.vp(), &video, v.at(95, kA1)));
        QVERIFY(!ops::clipById(v.f.view(), ab)->transitionOut);
    }

    void zoomControls()
    {
        View v(1.0);
        v.put(kV1, solidClip(0, 5000));
        v.w.zoomIn();
        QVERIFY(v.w.pixelsPerFrame() > 1.0);
        v.w.zoomToFit();
        QVERIFY(v.w.pixelsPerFrame() * 5000 <= v.w.layout().trackAreaWidth());
        const double fit = v.w.pixelsPerFrame();
        // Classic wheel scheme with "zoom around: mouse cursor": Ctrl+wheel zooms at the pointer.
        EditBehaviour::setWheelScheme(WheelScheme::Classic);
        EditBehaviour::setZoomAnchor(ZoomAnchor::Cursor);
        const QPoint pos(700, 200);
        const double frameBefore = v.w.layout().xToFrame(pos.x());
        QWheelEvent wheel(pos, v.vp()->mapToGlobal(pos), {}, QPoint(0, 240), Qt::NoButton,
            Qt::ControlModifier, Qt::NoScrollPhase, false);
        QCoreApplication::sendEvent(v.vp(), &wheel);
        QVERIFY(v.w.pixelsPerFrame() > fit);
        QVERIFY(qAbs(v.w.layout().xToFrame(pos.x()) - frameBefore) < 1.0);
        QSettings().remove(QStringLiteral("edit"));
    }

    // #39: the "Zoom" wheel scheme zooms with the plain wheel (no Alt / Ctrl); Alt scrolls tracks
    void zoomWheelSchemeZoomsWithThePlainWheel()
    {
        View v;
        v.put(kV1, solidClip(0, 5000));
        v.w.zoomToFit();
        const double fit = v.w.pixelsPerFrame();
        const QPoint pos(700, 200);
        auto wheel = [&](Qt::KeyboardModifiers mods) {
            QWheelEvent e(pos, v.vp()->mapToGlobal(pos), {}, QPoint(0, 240), Qt::NoButton, mods,
                Qt::NoScrollPhase, false);
            QCoreApplication::sendEvent(v.vp(), &e);
        };
        EditBehaviour::setWheelScheme(WheelScheme::Resolve);
        wheel({});
        QCOMPARE(v.w.pixelsPerFrame(), fit); // default: the plain wheel does not zoom
        EditBehaviour::setWheelScheme(WheelScheme::Zoom);
        wheel({});
        QVERIFY(v.w.pixelsPerFrame() > fit);
        QSettings().remove(QStringLiteral("edit"));
    }

    void followPlayheadPageScrolls()
    {
        View v;
        v.put(kV1, solidClip(0, 5000));
        v.f.project.timeline()->setPlayhead(3000);
        const double x = v.w.layout().frameToX(3000);
        QVERIFY(x >= kHeaderWidth && x <= v.vp()->width());
    }
};

QTEST_MAIN(TestTimelineWidget)
#include "test_timelinewidget.moc"
