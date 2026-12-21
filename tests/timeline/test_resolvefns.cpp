// SPDX-License-Identifier: GPL-3.0-or-later
// More Resolve functions (docs/behavior-spec.md section 287): slip / slide by one frame from the
// keyboard, Delete All Markers, Reset Clip Speed, Lock / Unlock All Tracks.
#include "ParityTestUtils.h"
#include "TimelineTestUtils.h"

#include <QAction>
#include <QTest>
#include <QUndoStack>

using namespace kk;
using namespace kk::test;
using namespace kk::test::parity;

class TestResolveFns : public QObject
{
    Q_OBJECT
private slots:
    void spec287_1_slipOneFrame()
    {
        Ctl t;
        const quint64 id = t.put(kV1, mediaClip(0, 50, 50));
        t.f.selection.setClips({id});
        const int before = t.undoCount();
        t.action("trim.slip_left")->trigger();
        QCOMPARE(ops::clipById(t.f.view(), id)->sourceInUs, int64_t(51 * 40000));
        QCOMPARE(layout(t.f.view(), kV1), QStringLiteral("0:50"));
        t.action("trim.slip_right")->trigger();
        t.action("trim.slip_right")->trigger();
        QCOMPARE(ops::clipById(t.f.view(), id)->sourceInUs, int64_t(49 * 40000));
        QCOMPARE(t.undoCount(), before + 3);
        QCOMPARE(t.f.project.undoStack()->text(t.undoCount() - 1), QStringLiteral("Slip Clip"));
    }

    void spec287_2_slideOneFrame()
    {
        Ctl t;
        t.put(kV1, mediaClip(0, 30, 50));
        const quint64 mid = t.put(kV1, mediaClip(30, 20, 50));
        t.put(kV1, mediaClip(50, 30, 50));
        t.f.selection.setClips({mid});
        t.action("trim.slide_right")->trigger();
        QCOMPARE(layout(t.f.view(), kV1), QStringLiteral("0:31 31:20 51:29"));
        t.action("trim.slide_left")->trigger();
        QCOMPARE(layout(t.f.view(), kV1), QStringLiteral("0:30 30:20 50:30"));
        QCOMPARE(t.f.project.undoStack()->text(t.undoCount() - 1), QStringLiteral("Slide Clip"));
    }

    void spec287_3_deleteAllMarkers()
    {
        Ctl t;
        t.f.project.beginEdit(QStringLiteral("setup"));
        for (int64_t f : {5, 40, 90}) {
            Marker m;
            m.frame = f;
            t.f.data().markers.append(m);
        }
        t.f.project.endEdit();
        const int before = t.undoCount();
        t.action("mark.delete_all_markers")->trigger();
        QVERIFY(t.f.view().markers.isEmpty());
        QCOMPARE(t.undoCount(), before + 1);
        t.action("mark.delete_all_markers")->trigger(); // nothing left: no new undo step
        QCOMPARE(t.undoCount(), before + 1);
        t.f.project.undoStack()->undo();
        QCOMPARE(t.f.view().markers.size(), 3);
    }

    void spec287_4_resetClipSpeed()
    {
        Ctl t;
        const quint64 id = t.put(kV1, mediaClip(0, 60, 50));
        t.f.selection.setClips({id});
        QVERIFY(t.c.setSelectionSpeed(2.0));
        QCOMPARE(ops::clipById(t.f.view(), id)->speed, 2.0);
        t.action("clip.reset_speed")->trigger();
        QCOMPARE(ops::clipById(t.f.view(), id)->speed, 1.0);
        QCOMPARE(t.f.project.undoStack()->text(t.undoCount() - 1), QStringLiteral("Reset Clip Speed"));
    }

    void spec287_5_lockAllTracks()
    {
        Ctl t;
        t.put(kV1, mediaClip(0, 30, 50));
        t.action("timeline.lock_all_tracks")->trigger();
        for (const TrackType type : {TrackType::Video, TrackType::Audio})
            for (const TrackData& tr : t.f.view().tracks(type))
                QVERIFY(tr.locked);
        const int before = t.undoCount();
        t.action("timeline.lock_all_tracks")->trigger(); // already locked: no new step
        QCOMPARE(t.undoCount(), before);
        t.action("timeline.unlock_all_tracks")->trigger();
        for (const TrackType type : {TrackType::Video, TrackType::Audio})
            for (const TrackData& tr : t.f.view().tracks(type))
                QVERIFY(!tr.locked);
    }
};

QTEST_MAIN(TestResolveFns)
#include "test_resolvefns.moc"
