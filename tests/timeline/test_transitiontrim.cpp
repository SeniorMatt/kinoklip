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
    void init() { resetPrefs(); }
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
        QVERIFY(ask->isChecked()); // asks by default
        freeze->setChecked(true);
        QVERIFY(!notice->isHidden());
        ask->setChecked(false);
        page->apply();
        QVERIFY(EditBehaviour::fromSettings().transitionFreezeFrames);
        QVERIFY(!EditBehaviour::askBeforeTrimmingForTransition());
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
