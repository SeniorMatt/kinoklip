// SPDX-License-Identifier: GPL-3.0-or-later
// Transitions trim clips for missing handles (issue 45, spec 257): where the clips have no media
// beyond the cut, adding a transition asks Resolve's "Insufficient handles" question; Trim Clips
// ripple-trims the outgoing tail and the incoming head, Cancel adds nothing, and the preference
// "Transitions without enough media use freeze frames" keeps the clips and holds frames.
#include "ParityTestUtils.h"
#include "TimelineTestUtils.h"
#include "core/EditBehaviour.h"
#include "core/EffectRegistry.h"
#include "ui/common/SettingsPages.h"
#include "ui/dialogs/PreferencesDialog.h"
#include "ui/effects/EffectActions.h"

#include <QAction>
#include <QCheckBox>
#include <QLabel>
#include <QSettings>
#include <QTest>
#include <QUndoStack>

using namespace kk;
using namespace kk::test;
using namespace kk::test::parity;

namespace {

/// A media clip whose source is exactly what it shows: no handles on either side.
ClipData bareClip(int64_t start, int64_t duration)
{
    ClipData c = mediaClip(start, duration, 0);
    c.sourceDurationUs = duration * 40000;
    return c;
}

void resetPrefs()
{
    QSettings s;
    s.remove(QStringLiteral("edit/transitionFreezeFrames"));
    s.remove(QStringLiteral("edit/transitionTrimAsk"));
    s.remove(QStringLiteral("edit/overlapTransitions"));
}

TransitionData dissolve(int64_t frames, TransitionAlignment alignment = TransitionAlignment::Centre)
{
    TransitionData t = EffectRegistry::instance().createTransition(QStringLiteral("cross_dissolve"), frames);
    t.alignment = alignment;
    return t;
}

} // namespace

class TestTransitionTrim : public QObject
{
    Q_OBJECT
private slots:
    // Most tests here are about the question itself, so they switch it on (it is off by default
    // since 1.16.9, spec 273.1).
    void init()
    {
        resetPrefs();
        QSettings().setValue(QStringLiteral("edit/transitionTrimAsk"), true);
    }
    void cleanup() { resetPrefs(); }

    // No handles: both clips lose half of the transition each and the timeline gets shorter by
    // the transition's length; one undo step brings everything back.
    void trimClipsRipplesBothClipsAndUndoRestores()
    {
        Ctl t;
        const quint64 a = t.put(kV1, bareClip(0, 40));
        const quint64 b = t.put(kV1, bareClip(40, 40));
        const quint64 c = t.put(kV1, bareClip(80, 40));
        int asked = 0;
        t.c.setHandlePrompt([&] {
            ++asked;
            return HandleChoice::TrimClips;
        });
        const int before = t.undoCount();
        QVERIFY(effectactions::applyTransition(
            t.f.project, b, QStringLiteral("cross_dissolve"), true, 10));
        QCOMPARE(asked, 1);
        QCOMPARE(layout(t.f.view(), kV1), QStringLiteral("0:35 35:35 70:40")); // 120 -> 110
        QCOMPARE(ops::clipById(t.f.view(), b)->transitionIn->duration, int64_t(10));
        QCOMPARE(ops::clipById(t.f.view(), a)->sourceInUs, int64_t(0));
        QCOMPARE(ops::clipById(t.f.view(), b)->sourceInUs, int64_t(5 * 40000)); // head trimmed
        QVERIFY(!ops::transitionShortfall(t.f.view(), b, true, 10, TransitionAlignment::Centre).any());
        QCOMPARE(t.undoCount(), before + 1);
        t.f.project.undoStack()->undo();
        QCOMPARE(layout(t.f.view(), kV1), QStringLiteral("0:40 40:40 80:40"));
        QVERIFY(!ops::clipById(t.f.view(), b)->transitionIn);
        QCOMPARE(ops::clipById(t.f.view(), b)->sourceInUs, int64_t(0));
        QCOMPARE(ops::clipById(t.f.view(), c)->start, int64_t(80));
    }

    // #45: after Trim Clips every new length moves the second clip and all after it along.
    void lengthAfterTrimClipsMovesTheClips()
    {
        QSettings().setValue(QStringLiteral("edit/transitionTrimAsk"), false); // as installed: no question
        Ctl t;
        t.put(kV1, bareClip(0, 40));
        const quint64 b = t.put(kV1, bareClip(40, 40));
        t.put(kV1, bareClip(80, 40));
        QVERIFY(effectactions::applyTransition(
            t.f.project, b, QStringLiteral("cross_dissolve"), true, 10));
        QCOMPARE(layout(t.f.view(), kV1), QStringLiteral("0:35 35:35 70:40"));
        QVERIFY(t.c.setTransitionDuration(b, true, 20));
        QCOMPARE(layout(t.f.view(), kV1), QStringLiteral("0:30 30:30 60:40"));
        QVERIFY(!ops::transitionShortfall(t.f.view(), b, true, 20, TransitionAlignment::Centre).any());
        QVERIFY(t.c.setTransitionDuration(b, true, 6));
        QCOMPARE(layout(t.f.view(), kV1), QStringLiteral("0:37 37:37 74:40"));
    }

    // The split follows the alignment: centred half each, start on cut the outgoing tail only,
    // end on cut the incoming head only.
    void splitFollowsTheAlignment()
    {
        struct Case
        {
            TransitionAlignment alignment;
            const char* layout;
        };
        for (const Case& k : {Case {TransitionAlignment::Centre, "0:35 35:35"},
                 Case {TransitionAlignment::StartOnCut, "0:30 30:40"},
                 Case {TransitionAlignment::EndOnCut, "0:40 40:30"}}) {
            Ctl t;
            t.put(kV1, bareClip(0, 40));
            const quint64 b = t.put(kV1, bareClip(40, 40));
            TimelineData& d = t.f.data();
            QVERIFY(ops::placeTransition(d, b, true, dissolve(10, k.alignment)));
            QVERIFY(ops::trimForTransition(d, b, true));
            QCOMPARE(layout(t.f.view(), kV1), QString::fromLatin1(k.layout));
            QVERIFY(!ops::transitionShortfall(d, b, true, 10, k.alignment).any());
            QCOMPARE(ops::clipById(d, b)->transitionIn->duration, int64_t(10));
        }
    }

    // Cancel adds nothing, not even an undo step.
    void cancelAddsNothing()
    {
        Ctl t;
        t.put(kV1, bareClip(0, 40));
        const quint64 b = t.put(kV1, bareClip(40, 40));
        t.c.setHandlePrompt([] { return HandleChoice::Cancel; });
        const int before = t.undoCount();
        QVERIFY(!effectactions::applyTransition(
            t.f.project, b, QStringLiteral("cross_dissolve"), true, 10));
        QCOMPARE(t.undoCount(), before);
        QCOMPARE(layout(t.f.view(), kV1), QStringLiteral("0:40 40:40"));
        QVERIFY(!ops::clipById(t.f.view(), b)->transitionIn);
    }

    // The preference keeps the 1.16.6 behaviour: no question, clips untouched, frames hold.
    void freezePreferenceHoldsFramesAndDoesNotAsk()
    {
        QSettings().setValue(QStringLiteral("edit/transitionFreezeFrames"), true);
        Ctl t;
        t.put(kV1, bareClip(0, 40));
        const quint64 b = t.put(kV1, bareClip(40, 40));
        int asked = 0;
        t.c.setHandlePrompt([&] {
            ++asked;
            return HandleChoice::TrimClips;
        });
        QVERIFY(effectactions::applyTransition(
            t.f.project, b, QStringLiteral("cross_dissolve"), true, 10));
        QCOMPARE(asked, 0);
        QCOMPARE(layout(t.f.view(), kV1), QStringLiteral("0:40 40:40"));
        QCOMPARE(ops::clipById(t.f.view(), b)->transitionIn->duration, int64_t(10));
    }

    // "Don't ask again" (edit/transitionTrimAsk off) trims without a question.
    void dontAskAgainTrimsWithoutAsking()
    {
        QSettings().setValue(QStringLiteral("edit/transitionTrimAsk"), false);
        Ctl t;
        t.put(kV1, bareClip(0, 40));
        const quint64 b = t.put(kV1, bareClip(40, 40));
        int asked = 0;
        t.c.setHandlePrompt([&] {
            ++asked;
            return HandleChoice::Cancel;
        });
        QVERIFY(effectactions::applyTransition(
            t.f.project, b, QStringLiteral("cross_dissolve"), true, 10));
        QCOMPARE(asked, 0);
        QCOMPARE(layout(t.f.view(), kV1), QStringLiteral("0:35 35:35"));
    }

    // Enough handles: no question, nothing trimmed.
    void clipsWithHandlesAreNotTrimmed()
    {
        Ctl t;
        t.put(kV1, mediaClip(0, 40, 50));
        const quint64 b = t.put(kV1, mediaClip(40, 40, 50));
        int asked = 0;
        t.c.setHandlePrompt([&] {
            ++asked;
            return HandleChoice::Cancel;
        });
        QVERIFY(effectactions::applyTransition(
            t.f.project, b, QStringLiteral("cross_dissolve"), true, 10));
        QCOMPARE(asked, 0);
        QCOMPARE(layout(t.f.view(), kV1), QStringLiteral("0:40 40:40"));
    }

    // Ctrl+T on several edits asks once; one undo step.
    void ctrlTAsksOnceForAllEdits()
    {
        Ctl t;
        const quint64 a = t.put(kV1, bareClip(0, 40));
        const quint64 b = t.put(kV1, bareClip(40, 40));
        const quint64 c = t.put(kV1, bareClip(80, 40));
        t.f.selection.setClips({a, b, c});
        int asked = 0;
        t.c.setHandlePrompt([&] {
            ++asked;
            return HandleChoice::TrimClips;
        });
        const int before = t.undoCount();
        t.action("timeline.add_transition")->trigger();
        QCOMPARE(asked, 1);
        QCOMPARE(layout(t.f.view(), kV1), QStringLiteral("0:27 27:15 42:28")); // 120 -> 70
        QVERIFY(ops::clipById(t.f.view(), b)->transitionIn);
        QVERIFY(ops::clipById(t.f.view(), c)->transitionIn);
        QCOMPARE(t.undoCount(), before + 1);
        t.f.project.undoStack()->undo();
        QCOMPARE(layout(t.f.view(), kV1), QStringLiteral("0:40 40:40 80:40"));
    }

    // Switching the freeze preference tells the user once (the box's notice appears) and writes
    // the setting; no transition is touched.
    void preferenceTogglesShowANotice()
    {
        SettingsPageRegistry registry;
        registerStandardSettingsPages(registry, nullptr);
        QWidget parent;
        SettingsPage* page = nullptr;
        for (const SettingsPageInfo& info : registry.pages()) {
            if (info.id == QLatin1String("editing"))
                page = info.create(&parent);
        }
        QVERIFY(page);
        auto* freeze = page->findChild<QCheckBox*>(QStringLiteral("TransitionFreezeFrames"));
        auto* notice = page->findChild<QLabel*>(QStringLiteral("TransitionFreezeNotice"));
        auto* ask = page->findChild<QCheckBox*>(QStringLiteral("TransitionTrimAsk"));
        QVERIFY(freeze && notice && ask);
        QVERIFY(notice->isHidden());
        QVERIFY(ask->isChecked()); // as set by init()
        freeze->setChecked(true);
        QVERIFY(!notice->isHidden());
        ask->setChecked(false);
        page->apply();
        QVERIFY(EditBehaviour::fromSettings().transitionFreezeFrames);
        QVERIFY(!EditBehaviour::askBeforeTrimmingForTransition());
    }

    // Spec 273.1: untouched settings do not ask; the clips are trimmed at once.
    void defaultIsNoDialog()
    {
        QSettings().remove(QStringLiteral("edit/transitionTrimAsk"));
        QVERIFY(!EditBehaviour::askBeforeTrimmingForTransition());
        Ctl t;
        t.put(kV1, bareClip(0, 40));
        const quint64 b = t.put(kV1, bareClip(40, 40));
        int asked = 0;
        t.c.setHandlePrompt([&] {
            ++asked;
            return HandleChoice::Cancel;
        });
        QVERIFY(effectactions::applyTransition(
            t.f.project, b, QStringLiteral("cross_dissolve"), true, 10));
        QCOMPARE(asked, 0);
        QCOMPARE(layout(t.f.view(), kV1), QStringLiteral("0:35 35:35"));
        // The question stays available as a preference.
        QSettings().setValue(QStringLiteral("edit/transitionTrimAsk"), true);
        QVERIFY(EditBehaviour::askBeforeTrimmingForTransition());
    }

    // #45: the Overlap Clips switch of one transition, with the preference off. Switching it on
    // moves the second clip and everything after at once, lengths follow, off gives it all back.
    void overlapSwitchActsOnOneTransition()
    {
        Ctl t;
        t.put(kV1, bareClip(0, 40));
        const quint64 vb = t.put(kV1, bareClip(40, 40));
        t.put(kV1, bareClip(80, 40));
        QVERIFY(ops::placeTransition(t.f.data(), vb, true, dissolve(10), false));
        QVERIFY(t.c.setTransitionDuration(vb, true, 12)); // off: nothing moves
        QCOMPARE(layout(t.f.view(), kV1), QStringLiteral("0:40 40:40 80:40"));
        const int before = t.undoCount();
        QVERIFY(t.c.setTransitionOverlap(vb, true, true));
        QCOMPARE(layout(t.f.view(), kV1), QStringLiteral("0:34 34:34 68:40"));
        QCOMPARE(t.undoCount(), before + 1);
        QVERIFY(t.c.setTransitionDuration(vb, true, 20));
        QCOMPARE(layout(t.f.view(), kV1), QStringLiteral("0:30 30:30 60:40"));
        QVERIFY(t.c.setTransitionOverlap(vb, true, false));
        QCOMPARE(layout(t.f.view(), kV1), QStringLiteral("0:40 40:40 80:40"));
        QCOMPARE(ops::clipById(t.f.view(), vb)->transitionIn->duration, int64_t(20));
        // Switched off by hand: the preference does not move it again.
        QSettings().setValue(QStringLiteral("edit/overlapTransitions"), true);
        QVERIFY(t.c.setTransitionDuration(vb, true, 16));
        QCOMPARE(layout(t.f.view(), kV1), QStringLiteral("0:40 40:40 80:40"));
    }

    // #45: a transition made before the preference was switched on gets its whole length as the
    // overlap on the next change.
    void transitionFromBeforeThePreferenceCatchesUp()
    {
        Ctl t;
        t.put(kV1, bareClip(0, 40));
        const quint64 vb = t.put(kV1, bareClip(40, 40));
        QVERIFY(ops::placeTransition(t.f.data(), vb, true, dissolve(10), false));
        QSettings().setValue(QStringLiteral("edit/overlapTransitions"), true);
        QVERIFY(t.c.setTransitionDuration(vb, true, 20));
        QCOMPARE(layout(t.f.view(), kV1), QStringLiteral("0:30 30:30"));
        QCOMPARE(ops::clipById(t.f.view(), vb)->transitionIn->overlap, TransitionOverlap::On);
    }

    // Spec 273.2: overlap transitions. Longer pulls the later clips left by exactly the change,
    // shorter pushes them back; linked audio stays in step; one undo step restores it all.
    void overlapModeRipplesLaterClips()
    {
        QSettings().setValue(QStringLiteral("edit/overlapTransitions"), true);
        Ctl t;
        const quint64 va = t.put(kV1, bareClip(0, 40));
        const quint64 vb = t.put(kV1, bareClip(40, 40));
        t.put(kV1, bareClip(80, 40));
        const quint64 aa = t.put(kA1, bareClip(0, 40));
        const quint64 ab = t.put(kA1, bareClip(40, 40));
        t.put(kA1, bareClip(80, 40));
        t.link({va, aa});
        t.link({vb, ab});
        QVERIFY(ops::placeTransition(t.f.data(), vb, true, dissolve(10), false));
        // As a project of an earlier version loads it: the preference decides, only changes ripple.
        ops::clipById(t.f.data(), vb)->transitionIn->overlap = TransitionOverlap::Unset;
        QCOMPARE(layout(t.f.view(), kV1), QStringLiteral("0:40 40:40 80:40"));
        const int before = t.undoCount();
        QVERIFY(t.c.setTransitionDuration(vb, true, 20)); // +10
        QCOMPARE(ops::clipById(t.f.view(), vb)->transitionIn->duration, int64_t(20));
        QCOMPARE(layout(t.f.view(), kV1), QStringLiteral("0:35 35:35 70:40"));
        QCOMPARE(layout(t.f.view(), kA1), QStringLiteral("0:35 35:35 70:40"));
        QCOMPARE(t.undoCount(), before + 1);
        QVERIFY(t.c.setTransitionDuration(vb, true, 14)); // -6
        QCOMPARE(layout(t.f.view(), kV1), QStringLiteral("0:38 38:38 76:40"));
        QCOMPARE(layout(t.f.view(), kA1), QStringLiteral("0:38 38:38 76:40"));
        t.f.project.undoStack()->undo();
        QCOMPARE(layout(t.f.view(), kV1), QStringLiteral("0:35 35:35 70:40"));
        t.f.project.undoStack()->undo();
        QCOMPARE(layout(t.f.view(), kV1), QStringLiteral("0:40 40:40 80:40"));
        QCOMPARE(layout(t.f.view(), kA1), QStringLiteral("0:40 40:40 80:40"));
        QCOMPARE(ops::clipById(t.f.view(), vb)->transitionIn->duration, int64_t(10));
        QCOMPARE(ops::clipById(t.f.view(), vb)->sourceInUs, int64_t(0));
    }

    // Spec 275 (#45, malnaanah): in overlap mode applying a transition already overlaps the clips
    // by its length, a later length change moves the second clip again, delete and undo are exact,
    // so the overlap always equals the length.
    void overlapAlwaysEqualsTheLength()
    {
        QSettings().setValue(QStringLiteral("edit/overlapTransitions"), true);
        Ctl t;
        t.put(kV1, bareClip(0, 40));
        const quint64 vb = t.put(kV1, bareClip(40, 40));
        const quint64 vc = t.put(kV1, bareClip(80, 40));
        const quint64 aa = t.put(kA1, bareClip(0, 40));
        const quint64 ab = t.put(kA1, bareClip(40, 40));
        t.put(kA1, bareClip(80, 40));
        t.link({vb, ab});
        Q_UNUSED(aa)
        t.c.setHandlePrompt([] { return HandleChoice::Cancel; }); // never asked in overlap mode
        const int u0 = t.undoCount();
        QVERIFY(effectactions::applyTransition(
            t.f.project, vb, QStringLiteral("cross_dissolve"), true, 10));
        QCOMPARE(t.undoCount(), u0 + 1);
        QCOMPARE(layout(t.f.view(), kV1), QStringLiteral("0:35 35:35 70:40"));
        QCOMPARE(layout(t.f.view(), kA1), QStringLiteral("0:35 35:35 70:40"));
        // Longer: the second clip and everything after move left by the change.
        QVERIFY(t.c.setTransitionDuration(vb, true, 20));
        QCOMPARE(layout(t.f.view(), kV1), QStringLiteral("0:30 30:30 60:40"));
        QCOMPARE(ops::clipById(t.f.view(), vc)->start, int64_t(60));
        // Shorter: they move back right.
        QVERIFY(t.c.setTransitionDuration(vb, true, 4));
        QCOMPARE(layout(t.f.view(), kV1), QStringLiteral("0:38 38:38 76:40"));
        // Undo / redo of each step.
        t.f.project.undoStack()->undo();
        QCOMPARE(layout(t.f.view(), kV1), QStringLiteral("0:30 30:30 60:40"));
        t.f.project.undoStack()->redo();
        QCOMPARE(layout(t.f.view(), kV1), QStringLiteral("0:38 38:38 76:40"));
        // Delete gives the overlap back: the cut is as before the transition.
        QVERIFY(t.c.deleteTransition(TransitionRef {vb, true}));
        QVERIFY(!ops::clipById(t.f.view(), vb)->transitionIn);
        QCOMPARE(layout(t.f.view(), kV1), QStringLiteral("0:40 40:40 80:40"));
        QCOMPARE(ops::clipById(t.f.view(), vb)->sourceInUs, int64_t(0));
        t.f.project.undoStack()->undo();
        QCOMPARE(layout(t.f.view(), kV1), QStringLiteral("0:38 38:38 76:40"));
        QVERIFY(ops::clipById(t.f.view(), vb)->transitionIn);
        // Everything undone returns to the start.
        while (t.undoCount() > u0 && t.f.project.undoStack()->index() > u0)
            t.f.project.undoStack()->undo();
        QCOMPARE(layout(t.f.view(), kV1), QStringLiteral("0:40 40:40 80:40"));
        QVERIFY(!ops::clipById(t.f.view(), vb)->transitionIn);
    }

    // Issue 45: with Linked Selection off, deleting (or changing) an overlapping transition gave
    // the frames back to the picture only and left a hole in the linked sound.
    void overlapMovesTheSoundWithLinkedSelectionOff()
    {
        QSettings().setValue(QStringLiteral("edit/overlapTransitions"), true);
        Ctl t;
        const quint64 va = t.put(kV1, bareClip(0, 40));
        const quint64 vb = t.put(kV1, bareClip(40, 40));
        const quint64 aa = t.put(kA1, bareClip(0, 40));
        const quint64 ab = t.put(kA1, bareClip(40, 40));
        t.link({va, aa});
        t.link({vb, ab});
        t.c.setLinkedSelection(false);
        QVERIFY(effectactions::applyTransition(
            t.f.project, vb, QStringLiteral("cross_dissolve"), true, 10));
        QCOMPARE(layout(t.f.view(), kV1), QStringLiteral("0:35 35:35"));
        QCOMPARE(layout(t.f.view(), kA1), QStringLiteral("0:35 35:35"));
        QVERIFY(t.c.setTransitionDuration(vb, true, 20));
        QCOMPARE(layout(t.f.view(), kV1), QStringLiteral("0:30 30:30"));
        QCOMPARE(layout(t.f.view(), kA1), QStringLiteral("0:30 30:30"));
        QVERIFY(t.c.deleteTransition(TransitionRef {vb, true}));
        QCOMPARE(layout(t.f.view(), kV1), QStringLiteral("0:40 40:40"));
        QCOMPARE(layout(t.f.view(), kA1), QStringLiteral("0:40 40:40"));
        QCOMPARE(ops::clipById(t.f.view(), ab)->sourceInUs, int64_t(0));
    }

    // Spec 275: dropping a transition on an existing one keeps its length, so no new ripple; a
    // changed alignment keeps the overlap equal to the length.
    void overlapSurvivesRetypeAndAlignment()
    {
        QSettings().setValue(QStringLiteral("edit/overlapTransitions"), true);
        Ctl t;
        t.put(kV1, bareClip(0, 40));
        const quint64 vb = t.put(kV1, bareClip(40, 40));
        t.put(kV1, bareClip(80, 40));
        QVERIFY(effectactions::applyTransition(
            t.f.project, vb, QStringLiteral("cross_dissolve"), true, 10));
        QCOMPARE(layout(t.f.view(), kV1), QStringLiteral("0:35 35:35 70:40"));
        QVERIFY(ops::retypeTransition(t.f.data(), vb, true, QStringLiteral("cross_dissolve")));
        QCOMPARE(layout(t.f.view(), kV1), QStringLiteral("0:35 35:35 70:40"));
        QVERIFY(ops::placeTransitionOverlap(
            t.f.data(), vb, true, dissolve(10), true)); // same length again: nothing moves
        QCOMPARE(layout(t.f.view(), kV1), QStringLiteral("0:35 35:35 70:40"));
        QVERIFY(ops::setTransitionAlignment(
            t.f.data(), vb, true, TransitionAlignment::StartOnCut));
        QCOMPARE(ops::clipById(t.f.view(), vb)->start, int64_t(30)); // all 10 off the tail
        QCOMPARE(layout(t.f.view(), kV1), QStringLiteral("0:30 30:40 70:40"));
    }

    // Spec 275: with the option off nothing of this applies.
    void overlapOffApplyAndDeleteMoveNothing()
    {
        Ctl t;
        t.put(kV1, bareClip(0, 40));
        const quint64 vb = t.put(kV1, bareClip(40, 40));
        t.put(kV1, bareClip(80, 40));
        QSettings().setValue(QStringLiteral("edit/transitionTrimAsk"), false);
        QVERIFY(ops::placeTransitionOverlap(t.f.data(), vb, true, dissolve(10), true));
        QCOMPARE(layout(t.f.view(), kV1), QStringLiteral("0:40 40:40 80:40"));
        QVERIFY(t.c.deleteTransition(TransitionRef {vb, true}));
        QCOMPARE(layout(t.f.view(), kV1), QStringLiteral("0:40 40:40 80:40"));
    }

    // Spec 273.2: with the option off (Resolve) the length moves no clip.
    void overlapOffLeavesTheTrackAlone()
    {
        Ctl t;
        t.put(kV1, bareClip(0, 40));
        const quint64 vb = t.put(kV1, bareClip(40, 40));
        t.put(kV1, bareClip(80, 40));
        QVERIFY(ops::placeTransition(t.f.data(), vb, true, dissolve(10), false));
        QVERIFY(t.c.setTransitionDuration(vb, true, 20));
        QCOMPARE(ops::clipById(t.f.view(), vb)->transitionIn->duration, int64_t(20));
        QCOMPARE(layout(t.f.view(), kV1), QStringLiteral("0:40 40:40 80:40"));
    }

    // Spec 273.2: the alignment decides which clip gives the frames; the total change is the same.
    void overlapFollowsTheAlignment()
    {
        for (const TransitionAlignment a :
            {TransitionAlignment::StartOnCut, TransitionAlignment::EndOnCut}) {
            Ctl t;
            t.put(kV1, bareClip(0, 40));
            const quint64 vb = t.put(kV1, bareClip(40, 40));
            const quint64 vc = t.put(kV1, bareClip(80, 40));
            QVERIFY(ops::placeTransition(t.f.data(), vb, true, dissolve(10, a), false));
            ops::clipById(t.f.data(), vb)->transitionIn->overlap = TransitionOverlap::On; // as if overlapped
            QCOMPARE(ops::setTransitionDurationOverlap(t.f.data(), vb, true, 16, true), int64_t(16));
            QCOMPARE(ops::clipById(t.f.view(), vc)->start, int64_t(74));
            QCOMPARE(ops::clipById(t.f.view(), vb)->transitionIn->duration, int64_t(16));
        }
    }

    // Linked audio follows the trims like any ripple trim.
    void linkedAudioFollows()
    {
        Ctl t;
        const quint64 va = t.put(kV1, bareClip(0, 40));
        const quint64 vb = t.put(kV1, bareClip(40, 40));
        const quint64 aa = t.put(kA1, bareClip(0, 40));
        const quint64 ab = t.put(kA1, bareClip(40, 40));
        t.link({va, aa});
        t.link({vb, ab});
        t.c.setHandlePrompt([] { return HandleChoice::TrimClips; });
        QVERIFY(effectactions::applyTransition(
            t.f.project, vb, QStringLiteral("cross_dissolve"), true, 10));
        QCOMPARE(layout(t.f.view(), kV1), QStringLiteral("0:35 35:35"));
        QCOMPARE(layout(t.f.view(), kA1), QStringLiteral("0:35 35:35"));
    }
};

QTEST_MAIN(TestTransitionTrim)
#include "test_transitiontrim.moc"
