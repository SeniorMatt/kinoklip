// SPDX-License-Identifier: GPL-3.0-or-later
// Tests of INSERT, the Vim mode that edits the clip under the cursor (i a I A o O; h l H L w b
// j k; Tab kinds; Enter; one undo step; dot repeat) and of PASS (Ctrl+\\). Keys go through the
// machine's key path on the real timeline host.
#include "../timeline/TimelineTestUtils.h"
#include "core/EditOps.h"
#include "ui/common/VimGrammar.h"
#include "ui/common/VimInput.h"
#include "ui/common/VimKeymap.h"
#include "ui/timeline/TimelineController.h"
#include "ui/timeline/VimTimelineHost.h"

#include <QAction>
#include <QApplication>
#include <QCloseEvent>
#include <QSettings>
#include <QTest>
#include <QUndoStack>

using namespace kk;
using namespace kk::test;
namespace ops = kk::editops;

namespace {


// ---- The real host ----

/// V1: [0,40) [40,80) [80,120) with linked audio on A1; V2: [20,60).
struct Rig
{
    TimelineFixture f;
    TimelineController controller {f.ctx};
    VimTimelineHost host {f.ctx, &controller};
    VimMachine m;
    QStringList messages;
    QVector<quint64> v1Ids;

    Rig()
    {
        controller.connectActions();
        m.setHost(&host);
        host.onMessage = [this](const QString& text) { messages.append(text); };
        f.project.beginEdit(QStringLiteral("setup"));
        for (int i = 0; i < 3; ++i) {
            const quint64 v = ops::overwriteClip(f.data(), kV1, solidClip(i * 40, 40));
            const quint64 a = ops::overwriteClip(f.data(), kA1, solidClip(i * 40, 40));
            ops::linkClips(f.data(), {v, a});
            v1Ids.append(v);
        }
        ops::overwriteClip(f.data(), kV2, solidClip(20, 40));
        f.project.endEdit();
        f.project.undoStack()->clear();
        host.showCursor(true);
        f.project.timeline()->setPlayhead(0);
    }

    static constexpr TrackRef kV1 {TrackType::Video, 0};
    static constexpr TrackRef kV2 {TrackType::Video, 1};
    static constexpr TrackRef kA1 {TrackType::Audio, 0};

    void type(const QString& keys)
    {
        for (const QChar c : keys) {
            const QString t(c);
            QVERIFY2(m.handleKey(c.unicode(), {}, t), qPrintable(keys));
        }
    }
    void key(int k, Qt::KeyboardModifiers mods = {}, const QString& text = {})
    {
        QVERIFY(m.handleKey(k, mods, text));
    }
    QString layout(TrackRef ref) const
    {
        QStringList parts;
        for (const ClipData& c : f.view().track(ref)->clips)
            parts.append(QStringLiteral("%1:%2").arg(c.start).arg(c.duration));
        return parts.join(QLatin1Char(' '));
    }
    /// Replaces the solids with media that has handles (25 fps, 40000 us a frame, 400 frames of
    /// source): V1 A [0,40) from frame 10, B [40,120) from frame 30, C [120,160) from frame 50.
    void media()
    {
        f.project.beginEdit(QStringLiteral("media"));
        f.data().videoTracks[0].clips.clear();
        f.data().videoTracks[1].clips.clear();
        f.data().audioTracks[0].clips.clear();
        const int64_t starts[] = {0, 40, 120};
        const int64_t lens[] = {40, 80, 40};
        const int64_t ins[] = {10, 30, 50};
        for (int i = 0; i < 3; ++i) {
            ClipData c = solidClip(starts[i], lens[i], QStringLiteral("M"));
            c.kind = ClipKind::Media;
            c.mediaId = QStringLiteral("m");
            c.sourceInUs = ins[i] * 40000;
            c.sourceDurationUs = 400 * 40000;
            v1Ids[i] = ops::overwriteClip(f.data(), kV1, c);
        }
        f.project.endEdit();
        f.project.undoStack()->clear();
    }
    int64_t sourceIn(int clip) const
    {
        return ops::clipById(f.view(), v1Ids[clip])->sourceInUs / 40000;
    }
    void at(int64_t frame) { f.project.timeline()->setPlayhead(frame); }
    /// Undo steps taken: the index of the stack (an undone step does not count).
    int steps() const { return f.project.undoStack()->index(); }
    void undo() { f.project.undoStack()->undo(); }
};

} // namespace

class TestVimEdit : public QObject
{
    Q_OBJECT
private slots:
    void initTestCase() { initTimelineTestCase("test_vimedit"); }
    void init() { QSettings().clear(); }

    void iTrimsTheHeadWithARipple()
    {
        Rig r;
        r.host.setCursorTrack(r.host.indexOf(Rig::kV1));
        r.at(50);
        r.type(QStringLiteral("i"));
        QCOMPARE(r.m.mode(), VimMachine::Mode::Insert);
        r.type(QStringLiteral("3l"));
        QCOMPARE(r.layout(Rig::kV1), QStringLiteral("0:40 40:37 77:40"));
        QVERIFY(r.m.statusText().contains(QStringLiteral("head +3")));
        r.key(Qt::Key_Escape);
        QCOMPARE(r.m.mode(), VimMachine::Mode::Normal);
        QCOMPARE(r.steps(), 1);
        r.undo();
        QCOMPARE(r.layout(Rig::kV1), QStringLiteral("0:40 40:40 80:40"));
    }

    void aTrimsTheTailAndHStepsBack()
    {
        Rig r;
        r.host.setCursorTrack(r.host.indexOf(Rig::kV1));
        r.at(50);
        r.type(QStringLiteral("a5l"));
        QCOMPARE(r.layout(Rig::kV1), QStringLiteral("0:40 40:45 85:40"));
        r.type(QStringLiteral("2h"));
        QCOMPARE(r.layout(Rig::kV1), QStringLiteral("0:40 40:43 83:40"));
        r.key(Qt::Key_Escape);
        QCOMPARE(r.steps(), 1); // the whole session is one undo step
    }

    void capitalLettersMoveTenFramesAndLimitsHold()
    {
        Rig r;
        r.host.setCursorTrack(r.host.indexOf(Rig::kV1));
        r.at(50);
        r.type(QStringLiteral("aL"));
        QCOMPARE(r.layout(Rig::kV1), QStringLiteral("0:40 40:50 90:40"));
        r.type(QStringLiteral("100H")); // down to one frame, not below
        QCOMPARE(r.layout(Rig::kV1), QStringLiteral("0:40 40:1 41:40"));
        r.key(Qt::Key_Escape);
    }

    void tabChangesTheKindToRoll()
    {
        Rig r;
        r.host.setCursorTrack(r.host.indexOf(Rig::kV1));
        r.at(50);
        r.type(QStringLiteral("a"));
        r.key(Qt::Key_Tab);
        QVERIFY(r.m.statusText().contains(QStringLiteral("roll")));
        r.type(QStringLiteral("4l"));
        QCOMPARE(r.layout(Rig::kV1), QStringLiteral("0:40 40:44 84:36"));
        r.key(Qt::Key_Backtab, Qt::ShiftModifier);
        QVERIFY(r.m.statusText().contains(QStringLiteral("ripple")));
        r.key(Qt::Key_Escape);
        QCOMPARE(r.steps(), 1);
    }

    void dotRepeatsTheEditOnAnotherClip()
    {
        Rig r;
        r.host.setCursorTrack(r.host.indexOf(Rig::kV1));
        r.at(50);
        r.type(QStringLiteral("a3l"));
        r.key(Qt::Key_Escape);
        QCOMPARE(r.layout(Rig::kV1), QStringLiteral("0:40 40:43 83:40"));
        r.at(10);
        r.type(QStringLiteral("."));
        QCOMPARE(r.layout(Rig::kV1), QStringLiteral("0:43 43:43 86:40"));
        QCOMPARE(r.steps(), 2);
    }




    void aRippleTrimsTheLinkedAudioToo()
    {
        Rig r;
        r.host.setCursorTrack(r.host.indexOf(Rig::kV1));
        r.at(50);
        r.type(QStringLiteral("a5l"));
        r.key(Qt::Key_Escape);
        QCOMPARE(r.layout(Rig::kV1), QStringLiteral("0:40 40:45 85:40"));
        QCOMPARE(r.layout(Rig::kA1), QStringLiteral("0:40 40:45 85:40")); // partner and what follows
    }

    void aHeadRippleTrimsTheLinkedAudioToo()
    {
        Rig r;
        r.host.setCursorTrack(r.host.indexOf(Rig::kV1));
        r.at(50);
        r.type(QStringLiteral("i3l"));
        r.key(Qt::Key_Escape);
        QCOMPARE(r.layout(Rig::kA1), QStringLiteral("0:40 40:37 77:40"));
    }

    void theEditPointStaysTheRealCutAfterAHeadRipple()
    {
        Rig r;
        r.host.setCursorTrack(r.host.indexOf(Rig::kV1));
        r.at(50);
        r.type(QStringLiteral("i3l"));
        QCOMPARE(r.f.project.timeline()->playhead(), int64_t(40)); // the cut did not move
        r.type(QStringLiteral("2l"));
        QCOMPARE(r.layout(Rig::kV1), QStringLiteral("0:40 40:35 75:40"));
        r.key(Qt::Key_Escape);
    }

    void enterGoesBackToWhereTheEditStarted()
    {
        Rig r;
        r.host.setCursorTrack(r.host.indexOf(Rig::kV1));
        r.at(50);
        r.type(QStringLiteral("a7l"));
        r.key(Qt::Key_Return);
        QCOMPARE(r.layout(Rig::kV1), QStringLiteral("0:40 40:40 80:40"));
        r.key(Qt::Key_Escape);
    }

    void insertKeepsEveryKeyFromTheShortcuts()
    {
        Rig r;
        r.host.setCursorTrack(r.host.indexOf(Rig::kV1));
        r.at(50);
        r.type(QStringLiteral("a"));
        QVERIFY(r.m.wouldConsume(Qt::Key_Z, Qt::ControlModifier, QStringLiteral("z")));
        QVERIFY(r.m.wouldConsume(Qt::Key_Delete, {}, {}));
        r.key(Qt::Key_Escape);
    }

    void placeInGapNeedsAGap()
    {
        Rig r;
        r.host.setCursorTrack(r.host.indexOf(Rig::kV1));
        r.at(50); // inside a clip
        QVERIFY(!r.host.placeInGap(QStringLiteral("none"), 1000000));
        QCOMPARE(r.layout(Rig::kV1), QStringLiteral("0:40 40:40 80:40"));
    }

    void capitalIAndATakeTheEndsOfTheTrack()
    {
        Rig r;
        r.host.setCursorTrack(r.host.indexOf(Rig::kV1));
        r.at(50);
        r.type(QStringLiteral("I3l"));
        r.key(Qt::Key_Escape);
        QCOMPARE(r.layout(Rig::kV1), QStringLiteral("0:37 37:40 77:40"));
        r.type(QStringLiteral("A2l"));
        r.key(Qt::Key_Escape);
        QCOMPARE(r.layout(Rig::kV1), QStringLiteral("0:37 37:40 77:42"));
    }

    void noClipNoInsert()
    {
        Rig r;
        r.host.setCursorTrack(r.host.indexOf(Rig::kV1));
        r.at(130);
        r.type(QStringLiteral("i"));
        QCOMPARE(r.m.mode(), VimMachine::Mode::Normal);
        QVERIFY(!r.messages.isEmpty());
    }

    void oAndOOpenATrack()
    {
        Rig r;
        r.host.setCursorTrack(r.host.indexOf(Rig::kV1));
        const int before = r.host.trackCount();
        r.type(QStringLiteral("o"));
        QCOMPARE(r.host.trackCount(), before + 1);
        QCOMPARE(r.host.cursorTrack(), r.host.indexOf({TrackType::Video, 0}));
        r.type(QStringLiteral("O"));
        QCOMPARE(r.host.trackCount(), before + 2);
    }


    void slipMovesTheSourceNotTheEdit()
    {
        Rig r;
        r.media();
        r.host.setCursorTrack(r.host.indexOf(Rig::kV1));
        r.at(50); // clip B
        r.type(QStringLiteral("i"));
        r.key(Qt::Key_Tab); // roll
        r.key(Qt::Key_Tab); // slip
        QVERIFY(r.m.statusText().contains(QStringLiteral("slip")));
        r.type(QStringLiteral("3l")); // the picture moves right: earlier source, 30 - 3
        QCOMPARE(r.sourceIn(1), int64_t(27));
        QCOMPARE(r.layout(Rig::kV1), QStringLiteral("0:40 40:80 120:40"));
        r.type(QStringLiteral("5h")); // net -2: 30 + 2
        QCOMPARE(r.sourceIn(1), int64_t(32));
        QVERIFY(r.m.statusText().contains(QStringLiteral("slip head -2")));
        QCOMPARE(r.f.project.timeline()->playhead(), int64_t(40)); // the edit point stays
        r.key(Qt::Key_Escape);
        QCOMPARE(r.steps(), 1);
        r.undo();
        QCOMPARE(r.sourceIn(1), int64_t(30));
    }

    void slipStopsAtTheHandles()
    {
        Rig r;
        r.media();
        r.host.setCursorTrack(r.host.indexOf(Rig::kV1));
        r.at(10); // clip A: 10 frames of media before it
        r.type(QStringLiteral("i"));
        r.key(Qt::Key_Tab); // A has no left neighbour: roll is skipped
        QVERIFY(r.m.statusText().contains(QStringLiteral("slip")));
        r.type(QStringLiteral("500h")); // later source: 400 - 10 - 40 = 350 frames after the clip
        QCOMPARE(r.sourceIn(0), int64_t(360));
        r.type(QStringLiteral("500l")); // back to the start of the media
        QCOMPARE(r.sourceIn(0), int64_t(0));
        r.key(Qt::Key_Escape);
    }

    void slideMovesTheClipAndItsNeighbours()
    {
        Rig r;
        r.media();
        r.host.setCursorTrack(r.host.indexOf(Rig::kV1));
        r.at(50);
        r.type(QStringLiteral("a"));
        r.key(Qt::Key_Tab);
        r.key(Qt::Key_Tab);
        r.key(Qt::Key_Tab); // slide
        QVERIFY(r.m.statusText().contains(QStringLiteral("slide")));
        r.type(QStringLiteral("3l")); // A grows by 3, C loses 3 from its head
        QCOMPARE(r.layout(Rig::kV1), QStringLiteral("0:43 43:80 123:37"));
        QCOMPARE(r.sourceIn(2), int64_t(53));
        QCOMPARE(r.f.project.timeline()->playhead(), int64_t(123)); // B's tail moved with it
        r.type(QStringLiteral("2h"));
        QCOMPARE(r.layout(Rig::kV1), QStringLiteral("0:41 41:80 121:39"));
        QCOMPARE(r.sourceIn(2), int64_t(51));
        r.key(Qt::Key_Escape);
        QCOMPARE(r.steps(), 1);
    }

    void wAndBJumpToTheNextEditPointOrMarker()
    {
        Rig r;
        r.media();
        r.f.project.beginEdit(QStringLiteral("marker"));
        Marker marker;
        marker.frame = 100;
        r.f.data().markers.push_back(marker);
        r.f.project.endEdit();
        r.f.project.undoStack()->clear();
        r.host.setCursorTrack(r.host.indexOf(Rig::kV1));
        r.at(50);
        r.type(QStringLiteral("a")); // B's tail at 120
        r.type(QStringLiteral("b")); // back to the marker at 100 (the points are 0 40 100 120 160)
        QCOMPARE(r.layout(Rig::kV1), QStringLiteral("0:40 40:60 100:40"));
        QCOMPARE(r.f.project.timeline()->playhead(), int64_t(100));
        r.type(QStringLiteral("w")); // next point after 100 is the end of C, at 140
        QCOMPARE(r.layout(Rig::kV1), QStringLiteral("0:40 40:100 140:40"));
        r.key(Qt::Key_Escape);
        QCOMPARE(r.steps(), 1);
    }

    void jAndKMoveToTheNextAndPreviousEdit()
    {
        Rig r;
        r.media();
        r.host.setCursorTrack(r.host.indexOf(Rig::kV1));
        r.at(50);
        r.type(QStringLiteral("a")); // B's tail
        r.type(QStringLiteral("j")); // C's tail, still INSERT
        QCOMPARE(r.m.mode(), VimMachine::Mode::Insert);
        QCOMPARE(r.f.project.timeline()->playhead(), int64_t(160));
        r.type(QStringLiteral("3l"));
        QCOMPARE(r.layout(Rig::kV1), QStringLiteral("0:40 40:80 120:43"));
        r.type(QStringLiteral("j")); // there is no next clip: stays
        QCOMPARE(r.f.project.timeline()->playhead(), int64_t(163));
        r.type(QStringLiteral("k"));
        QCOMPARE(r.f.project.timeline()->playhead(), int64_t(120));
        r.type(QStringLiteral("2l"));
        QCOMPARE(r.layout(Rig::kV1), QStringLiteral("0:40 40:82 122:43"));
        r.key(Qt::Key_Escape);
        QCOMPARE(r.steps(), 1);
        r.undo();
        QCOMPARE(r.layout(Rig::kV1), QStringLiteral("0:40 40:80 120:40"));
    }

    void spacePlaysAroundTheEdit()
    {
        Rig r;
        r.media();
        r.host.setCursorTrack(r.host.indexOf(Rig::kV1));
        QVERIFY(r.f.actions.contains(QStringLiteral("transport.play_around")));
        int played = 0;
        int64_t where = -1;
        QObject::connect(r.f.actions.action(QStringLiteral("transport.play_around")),
            &QAction::triggered, &r.f.project, [&] {
                ++played;
                where = r.f.project.timeline()->playhead();
            });
        r.at(50);
        r.type(QStringLiteral("a4l"));
        r.key(Qt::Key_Space, {}, QStringLiteral(" "));
        QCOMPARE(played, 1);
        QCOMPARE(where, int64_t(124)); // around the moved edit point
        QCOMPARE(r.m.mode(), VimMachine::Mode::Insert); // the session goes on
        r.type(QStringLiteral("l"));
        QCOMPARE(r.layout(Rig::kV1), QStringLiteral("0:40 40:85 125:40"));
        r.key(Qt::Key_Escape);
        QCOMPARE(r.steps(), 1);
    }

    void aChangeFromOutsideEndsTheSession()
    {
        Rig r;
        r.host.setCursorTrack(r.host.indexOf(Rig::kV1));
        r.at(50);
        r.type(QStringLiteral("a3l"));
        // The mouse trims something else: our step closes first, the mouse edit has its own.
        r.f.project.beginEdit(QStringLiteral("mouse"));
        ops::overwriteClip(r.f.data(), Rig::kV2, solidClip(200, 10));
        r.f.project.endEdit();
        QCOMPARE(r.m.mode(), VimMachine::Mode::Normal);
        QVERIFY(!r.f.project.isEditing());
        QCOMPARE(r.steps(), 2);
        r.undo();
        QCOMPARE(r.layout(Rig::kV1), QStringLiteral("0:40 40:43 83:40")); // the trim stays
        r.undo();
        QCOMPARE(r.layout(Rig::kV1), QStringLiteral("0:40 40:40 80:40"));
    }

    void aSecondTimelineEndsTheSession()
    {
        Rig r;
        r.host.setCursorTrack(r.host.indexOf(Rig::kV1));
        r.at(50);
        r.type(QStringLiteral("a3l"));
        const quint64 other = r.f.project.createTimeline(QStringLiteral("Other"));
        QVERIFY(r.f.project.setActiveTimeline(other));
        QCOMPARE(r.m.mode(), VimMachine::Mode::Normal);
        QVERIFY(!r.f.project.isEditing());
        QCOMPARE(r.steps(), 2); // the session's step, then the new timeline's
    }

    void aNewProjectEndsTheSession()
    {
        Rig r;
        r.host.setCursorTrack(r.host.indexOf(Rig::kV1));
        r.at(50);
        r.type(QStringLiteral("a3l"));
        r.f.project.newProject();
        QCOMPARE(r.m.mode(), VimMachine::Mode::Normal);
        QVERIFY(!r.f.project.isEditing());
    }

    void closingTheWindowEndsTheSession()
    {
        Rig r;
        VimInput input(&r.f.actions);
        input.setHost(&r.host);
        input.machine().setContextProvider([] { return QStringLiteral("timeline"); });
        r.host.setCursorTrack(r.host.indexOf(Rig::kV1));
        r.at(50);
        input.machine().handleKey(Qt::Key_A, {}, QStringLiteral("a"));
        QCOMPARE(input.machine().mode(), VimMachine::Mode::Insert);
        QVERIFY(r.f.project.isEditing());
        QWidget window;
        QCloseEvent close;
        QApplication::sendEvent(&window, &close);
        QCOMPARE(input.machine().mode(), VimMachine::Mode::Normal);
        QVERIFY(!r.f.project.isEditing());
    }

    void leavingThePageEndsTheSession()
    {
        Rig r;
        r.host.setCursorTrack(r.host.indexOf(Rig::kV1));
        r.at(50);
        r.type(QStringLiteral("a3l"));
        r.m.endEditSession(); // what the page change and the focus change call
        QCOMPARE(r.m.mode(), VimMachine::Mode::Normal);
        QVERIFY(!r.f.project.isEditing());
        QCOMPARE(r.steps(), 1);
    }

    void ctrlBackslashIsPass()
    {
        Rig r;
        r.key(Qt::Key_Backslash, Qt::ControlModifier, QString(QChar(0x1c)));
        QCOMPARE(r.m.mode(), VimMachine::Mode::Pass);
        QCOMPARE(VimMachine::modeName(VimMachine::Mode::Pass), QStringLiteral("PASS"));
        r.key(Qt::Key_Escape);
        QCOMPARE(r.m.mode(), VimMachine::Mode::Normal);
    }
};

QTEST_MAIN(TestVimEdit)
#include "test_vimedit.moc"
