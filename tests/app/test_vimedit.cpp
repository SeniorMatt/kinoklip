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
