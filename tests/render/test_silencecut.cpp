// SPDX-License-Identifier: GPL-3.0-or-later
// Tests for Edit > Ripple Delete Silence (issue 50): the cuts found in generated WAV files
// (threshold, minimum length, padding), the ripple of the audio clip and its linked video clip,
// several selected clips (each analysed on its own, also on different tracks at the same time),
// the fades at the new cuts, the dialog (count, one undo step, cancel) and the undo.
#include "../export/ExportTestUtil.h"
#include "../timeline/TimelineTestUtils.h"
#include "core/AudioTransitions.h"
#include "core/EffectRegistry.h"
#include "core/MediaPool.h"
#include "render/SilenceCut.h"
#include "ui/dialogs/RippleDeleteSilenceDialog.h"
#include "ui/timeline/TimelineController.h"
#include "ui/timeline/TimelineWidget.h"

#include <QComboBox>
#include <QLabel>
#include <QSpinBox>
#include <QImage>
#include <QTemporaryDir>
#include <QTest>
#include <QUndoStack>

#include <cmath>
#include <numbers>

using namespace kk;
using namespace kk::test;
namespace ops = kk::editops;

namespace {

constexpr int kRate = 48000;

/// A 1 kHz tone (amplitude 0.5) with the silent stretches @p gaps (seconds), @p seconds long.
bool writeGappy(const QString& path, double seconds, std::vector<std::pair<double, double>> gaps)
{
    return writeWav(path, int(seconds * kRate), [gaps](int i) {
        const double t = double(i) / kRate;
        for (const auto& [a, b] : gaps) {
            if (t >= a && t < b)
                return 0.0;
        }
        return 0.5 * std::sin(2.0 * std::numbers::pi * 1000.0 * i / kRate);
    });
}

using Cuts = std::vector<std::pair<int64_t, int64_t>>;

} // namespace

class TestSilenceCut : public QObject
{
    Q_OBJECT
private slots:
    void initTestCase()
    {
        initTimelineTestCase("test_silencecut");
        QVERIFY(m_dir.isValid());
        s_dir = m_dir.path();
        // 5 s: tone, 1.5 s silence at 1.0, tone, 0.5 s silence at 3.5, tone.
        QVERIFY(writeGappy(path("a.wav"), 5.0, {{1.0, 2.5}, {3.5, 4.0}}));
        // 5 s: tone, 1.5 s silence at 2.0, tone.
        QVERIFY(writeGappy(path("b.wav"), 5.0, {{2.0, 3.5}}));
    }

    void findsSilencesWithPadding()
    {
        silencecut::Levels levels = analyseFile("a.wav");
        QVERIFY(levels.valid);
        QCOMPARE(int(levels.db.size()), 500);
        silencecut::Params p;
        p.minSilenceSec = 0.4;
        auto s = silencecut::findSilences(levels, p);
        QCOMPARE(int(s.size()), 2);
        QVERIFY(std::abs(s[0].first - 1.1) < 0.011 && std::abs(s[0].second - 2.4) < 0.011);
        QVERIFY(std::abs(s[1].first - 3.6) < 0.011 && std::abs(s[1].second - 3.9) < 0.011);
        p.minSilenceSec = 1.0; // the short one stays
        QCOMPARE(int(silencecut::findSilences(levels, p).size()), 1);
        p.minSilenceSec = 0.4;
        p.thresholdDb = -90.0; // digital silence is still below it
        QCOMPARE(int(silencecut::findSilences(levels, p).size()), 2);
        p.padBeforeSec = p.padAfterSec = 0.0;
        s = silencecut::findSilences(levels, p);
        QVERIFY(std::abs(s[0].first - 1.0) < 0.011 && std::abs(s[0].second - 2.5) < 0.011);
    }

    void planGivesFrames()
    {
        Rig r;
        const auto plan = planFor(r, r.audioA, "a.wav");
        QCOMPARE(plan.cuts, (Cuts {{28, 60}, {90, 97}}));
        QCOMPARE(int(plan.frames()), 39);
        // A clip without audio levels cannot be cut.
        QVERIFY(!silencecut::planClip(r.f.view(), r.audioA, silencecut::Levels {}, {}).skipReason.isEmpty());
    }

    void spedUpAndSlowedClipsMapSourceTimeThroughTheSpeed()
    {
        // Issue 50: Ripple Delete Silence works on retimed clips. The silences are in source
        // time (1.1 - 2.4 s and 3.6 - 3.9 s of a.wav); a frame is cut when all the source audio
        // it shows is silent.
        {
            Rig r;
            ClipData& a = r.f.data().audioTracks[0].clips[0];
            a.speed = 2.0; // 25 frames = 2 s of source: 62 frames show 4.96 s
            a.duration = 62;
            const auto plan = planFor(r, r.audioA, "a.wav");
            QVERIFY2(plan.skipReason.isEmpty(), qPrintable(plan.skipReason));
            QCOMPARE(plan.cuts, (Cuts {{14, 30}, {45, 48}}));
        }
        {
            Rig r;
            ClipData& a = r.f.data().audioTracks[0].clips[0];
            a.speed = 0.5; // 250 frames show the 5 s
            a.duration = 250;
            const auto plan = planFor(r, r.audioA, "a.wav");
            QVERIFY2(plan.skipReason.isEmpty(), qPrintable(plan.skipReason));
            QCOMPARE(plan.cuts, (Cuts {{55, 120}, {180, 195}}));
        }
    }

    void cutsASpedUpClipAndItsLinkedVideo()
    {
        Rig r;
        for (const TrackRef ref : {TrackRef {TrackType::Audio, 0}, TrackRef {TrackType::Video, 0}}) {
            ClipData& c = r.f.data().track(ref)->clips[0];
            c.speed = 2.0;
            c.duration = 62;
        }
        silencecut::Params p;
        p.minSilenceSec = 0.4;
        const auto plans = std::vector {planFor(r, r.audioA, "a.wav", p)};
        QCOMPARE(silencecut::apply(r.f.data(), plans, p), 2);
        for (const TrackRef ref : {TrackRef {TrackType::Audio, 0}, TrackRef {TrackType::Video, 0}}) {
            const TrackData& t = *r.f.view().track(ref);
            QCOMPARE(int(t.clips.size()), 3);
            QCOMPARE(t.end(), 62 - 16 - 3);
            QCOMPARE(t.clips[1].sourceInUs, 2'400'000); // the speech after the first silence
            QCOMPARE(t.clips[1].speed, 2.0);
        }
    }

    void reverseClipsAreCutToo()
    {
        Rig r;
        ClipData& a = r.f.data().audioTracks[0].clips[0];
        a.speed = -1.0;
        a.sourceInUs = 5'000'000; // plays 5 s backwards
        a.duration = 125;
        const auto plan = planFor(r, r.audioA, "a.wav");
        QVERIFY2(plan.skipReason.isEmpty(), qPrintable(plan.skipReason));
        // Mirrored silences: 2.6 - 3.9 s and 1.1 - 1.4 s of the playing time.
        QVERIFY(!plan.cuts.empty());
        QCOMPARE(int(plan.frames()), 39);
    }

    void cutsAudioAndLinkedVideo()
    {
        Rig r;
        silencecut::Params p;
        p.minSilenceSec = 0.4;
        const auto plans = std::vector {planFor(r, r.audioA, "a.wav", p)};
        const int steps = r.f.project.undoStack()->count();
        r.f.project.beginEdit(QStringLiteral("Ripple Delete Silence"));
        QCOMPARE(silencecut::apply(r.f.data(), plans, p), 2);
        r.f.project.endEdit();
        QCOMPARE(r.f.project.undoStack()->count(), steps + 1);
        for (const TrackRef ref : {TrackRef {TrackType::Audio, 0}, TrackRef {TrackType::Video, 0}}) {
            const TrackData& t = *r.f.view().track(ref);
            QCOMPARE(int(t.clips.size()), 3);
            QCOMPARE(t.clips[0].start, 0);
            QCOMPARE(t.clips[0].duration, 28);
            QCOMPARE(t.clips[1].start, 28);
            QCOMPARE(t.clips[1].duration, 30);
            QCOMPARE(t.clips[2].start, 58);
            QCOMPARE(t.clips[2].duration, 28);
        }
        // The media that remains is tone: the second piece shows the source from 2.4 s.
        QCOMPARE(r.f.view().audioTracks[0].clips[1].sourceInUs, 2'400'000);
        // Undo restores everything in one step.
        r.f.project.undoStack()->undo();
        QCOMPARE(int(r.f.view().audioTracks[0].clips.size()), 1);
        QCOMPARE(r.f.view().audioTracks[0].clips[0].duration, 125);
        QCOMPARE(r.f.view().videoTracks[0].clips[0].duration, 125);
    }

    void fadesAtTheCuts()
    {
        Rig r;
        silencecut::Params p;
        p.minSilenceSec = 0.4;
        p.fadeFrames = 3;
        const auto plans = std::vector {planFor(r, r.audioA, "a.wav", p)};
        silencecut::apply(r.f.data(), plans, p);
        const auto& a = r.f.view().audioTracks[0].clips;
        QCOMPARE(a[0].fadeInFrames, 0);
        QCOMPARE(a[0].fadeOutFrames, 3);
        QCOMPARE(a[1].fadeInFrames, 3);
        QCOMPARE(a[1].fadeOutFrames, 3);
        QCOMPARE(a[2].fadeInFrames, 3);
        QCOMPARE(a[2].fadeOutFrames, 0);
        for (const ClipData& v : r.f.view().videoTracks[0].clips) {
            QCOMPARE(v.fadeInFrames, 0);
            QCOMPARE(v.fadeOutFrames, 0);
        }
    }

    void anAudioTransitionIsPlacedAtEveryCut()
    {
        // Issue 50: "Audio Transition" and "Audio fade/transition length" replace the fade.
        Rig r;
        silencecut::Params p;
        p.minSilenceSec = 0.4;
        p.fadeFrames = 3;
        p.audioTransition = QString::fromLatin1(audiotransitions::kExponential);
        const auto plans = std::vector {planFor(r, r.audioA, "a.wav", p)};
        QCOMPARE(silencecut::apply(r.f.data(), plans, p), 2);
        const auto& a = r.f.view().audioTracks[0].clips;
        QCOMPARE(int(a.size()), 3);
        QVERIFY(!a[0].transitionIn && !a[0].transitionOut);
        for (const size_t i : {size_t(1), size_t(2)}) {
            QVERIFY2(a[i].transitionIn.has_value(), "a transition on the cut");
            QCOMPARE(a[i].transitionIn->type, QString::fromLatin1(audiotransitions::kExponential));
            QVERIFY(a[i].transitionIn->duration >= 1 && a[i].transitionIn->duration <= 3);
            QCOMPARE(a[i].fadeInFrames, 0); // a transition, not a fade
        }
        QCOMPARE(a[0].fadeOutFrames, 0);
        for (const ClipData& v : r.f.view().videoTracks[0].clips)
            QVERIFY(!v.transitionIn && !v.transitionOut); // the video stays as it is
    }

    void twoClipsInSeries()
    {
        Rig r;
        const quint64 audioB = r.addPair(125, "b.wav");
        silencecut::Params p;
        p.minSilenceSec = 0.4;
        const std::vector<silencecut::Plan> plans
            = {planFor(r, r.audioA, "a.wav", p), planFor(r, audioB, "b.wav", p)};
        QCOMPARE(plans[1].cuts, (Cuts {{125 + 53, 125 + 85}}));
        QCOMPARE(silencecut::apply(r.f.data(), plans, p), 3);
        for (const TrackRef ref : {TrackRef {TrackType::Audio, 0}, TrackRef {TrackType::Video, 0}}) {
            const TrackData& t = *r.f.view().track(ref);
            QCOMPARE(int(t.clips.size()), 5);
            QCOMPARE(t.end(), 250 - 39 - 32);
            // Clip B follows A (86 frames), cut at 53 frames in.
            QCOMPARE(t.clips[3].start, 86);
            QCOMPARE(t.clips[3].duration, 53);
            QCOMPARE(t.clips[4].start, 86 + 53);
            QCOMPARE(t.clips[4].duration, 40);
            QCOMPARE(t.clips[4].sourceInUs, 3'400'000);
        }
    }

    void clipsOnDifferentTracksCutOnlyTheirOwn()
    {
        Rig r;
        // A second pair on A2 / V2 over the same time, with other silences.
        const quint64 audioB = r.addPair(0, "b.wav", 1);
        silencecut::Params p;
        p.minSilenceSec = 0.4;
        const std::vector<silencecut::Plan> plans
            = {planFor(r, r.audioA, "a.wav", p), planFor(r, audioB, "b.wav", p)};
        silencecut::apply(r.f.data(), plans, p);
        QCOMPARE(r.f.view().audioTracks[0].end(), 125 - 39);
        QCOMPARE(r.f.view().videoTracks[0].end(), 125 - 39);
        QCOMPARE(r.f.view().audioTracks[1].end(), 125 - 32); // only B's own cut
        QCOMPARE(r.f.view().videoTracks[1].end(), 125 - 32);
        QCOMPARE(int(r.f.view().audioTracks[1].clips.size()), 2);
        QCOMPARE(r.f.view().audioTracks[1].clips[1].sourceInUs, 3'400'000);
    }

    void dialogCountsAndAppliesAsOneStep()
    {
        Rig r;
        r.f.selection.setClips({r.videoA}); // the video clip selected: its audio is analysed
        const QVector<quint64> targets = silenceTargets(r.f.project, r.f.selection);
        QCOMPARE(targets, QVector<quint64> {r.audioA});
        RippleDeleteSilenceDialog dialog(&r.f.project, targets);
        dialog.show();
        dialog.waitForAnalysis();
        silencecut::Params p;
        p.minSilenceSec = 0.4;
        dialog.setParams(p);
        QCOMPARE(dialog.previewText(), QStringLiteral("2 silent parts, 1.6 s"));
        p.minSilenceSec = 1.0;
        dialog.setParams(p);
        QCOMPARE(dialog.previewText(), QStringLiteral("1 silent part, 1.3 s"));
        const int steps = r.f.project.undoStack()->count();
        QCOMPARE(dialog.applyCuts(), 1);
        QCOMPARE(r.f.project.undoStack()->count(), steps + 1);
        QCOMPARE(r.f.view().audioTracks[0].end(), 125 - 32);
    }

    void dialogOffersTheAudioTransitionsAndAThreeFrameLength()
    {
        Rig r;
        QSettings().remove(QStringLiteral("rippleDeleteSilence"));
        RippleDeleteSilenceDialog dialog(&r.f.project, {r.audioA});
        auto* transition = dialog.findChild<QComboBox*>(QStringLiteral("SilenceTransition"));
        QVERIFY(transition);
        // A plain fade first, then every audio transition of the effects library.
        const auto audio
            = EffectRegistry::instance().byCategory(EffectCategory::AudioTransition);
        QVERIFY(audio.size() >= 6);
        QCOMPARE(transition->count(), int(audio.size()) + 1);
        QCOMPARE(transition->itemText(0), QStringLiteral("Fade"));
        for (size_t i = 0; i < audio.size(); ++i) {
            QCOMPARE(transition->itemData(int(i) + 1).toString(), audio[i]->id);
            QCOMPARE(transition->itemText(int(i) + 1), audio[i]->name);
        }
        QCOMPARE(dialog.params().fadeFrames, 3); // the default length
        QCOMPARE(dialog.params().audioTransition, audiotransitions::defaultId());
        QCOMPARE(dialog.findChild<QSpinBox*>(QStringLiteral("SilenceFade"))->suffix(), QStringLiteral(" frames"));
        silencecut::Params p = dialog.params();
        p.audioTransition = QString::fromLatin1(audiotransitions::kSCurve);
        p.fadeFrames = 5;
        dialog.setParams(p);
        QCOMPARE(dialog.params().audioTransition, QString::fromLatin1(audiotransitions::kSCurve));
        QCOMPARE(dialog.params().fadeFrames, 5);
        p.audioTransition.clear();
        dialog.setParams(p);
        QCOMPARE(transition->currentIndex(), 0);
        dialog.reject();
    }

    void dialogCutsWithTheChosenTransition()
    {
        Rig r;
        RippleDeleteSilenceDialog dialog(&r.f.project, {r.audioA});
        dialog.show();
        dialog.waitForAnalysis();
        silencecut::Params p;
        p.minSilenceSec = 0.4;
        p.fadeFrames = 3;
        p.audioTransition = QString::fromLatin1(audiotransitions::kCrossFade0dB);
        dialog.setParams(p);
        QCOMPARE(dialog.applyCuts(), 2);
        const auto& a = r.f.view().audioTracks[0].clips;
        QVERIFY(a[1].transitionIn.has_value());
        QCOMPARE(a[1].transitionIn->type, QString::fromLatin1(audiotransitions::kCrossFade0dB));
    }

    void silentAreasAreRedOnTheTimelineWhileTheDialogIsOpen()
    {
        // Issue 50: the silent areas that will be cut, in red on the selected clips (and the
        // clips linked to them), live while the settings change.
        Rig r;
        TimelineController controller(r.f.ctx);
        QWidget host;
        auto* view = new TimelineWidget(r.f.ctx, &controller, &host);
        view->setThumbnailProvider({});
        view->setWaveformProvider({});
        host.resize(1300, 400);
        view->resize(1300, 400);
        host.show();
        QVERIFY(QTest::qWaitForWindowExposed(&host));
        view->setPixelsPerFrame(8.0, 0);
        view->scrollToFrame(0);
        const auto redPixels = [&] {
            const QImage img = view->viewport()->grab().toImage();
            int n = 0;
            for (int y = 0; y < img.height(); ++y) {
                for (int x = 0; x < img.width(); ++x) {
                    const QColor c = img.pixelColor(x, y);
                    if (c.red() > 120 && c.red() > c.green() + 50 && c.red() > c.blue() + 40)
                        ++n;
                }
            }
            return n;
        };
        const int before = redPixels();
        QVERIFY(view->silenceHighlight().isEmpty());
        {
            RippleDeleteSilenceDialog dialog(&r.f.project, {r.audioA}, &host);
            dialog.show();
            dialog.waitForAnalysis();
            silencecut::Params p;
            p.minSilenceSec = 0.4;
            dialog.setParams(p);
            // The audio clip and its linked video clip show the same two ranges.
            QCOMPARE(view->silenceHighlight().size(), 2);
            QCOMPARE(view->silenceHighlight().value(r.audioA), (Cuts {{28, 60}, {90, 97}}));
            QCOMPARE(view->silenceHighlight().value(r.videoA), (Cuts {{28, 60}, {90, 97}}));
            QCOMPARE(dialog.highlight(), view->silenceHighlight());
            const int shown = redPixels();
            QVERIFY2(shown > before + 1000, qPrintable(QString::number(shown - before)));
            // A higher minimum length drops the short one, live.
            p.minSilenceSec = 1.0;
            dialog.setParams(p);
            QCOMPARE(view->silenceHighlight().value(r.audioA), (Cuts {{28, 60}}));
            QVERIFY(redPixels() < shown);
            // Cancel: the timeline is as before, and the red is gone.
            dialog.reject();
        }
        QVERIFY(view->silenceHighlight().isEmpty());
        QCOMPARE(redPixels(), before);
    }

    void silenceCutsTheMixedDownAudioOfACompoundClip()
    {
        // Issue 50: Ripple Delete Silence works on compound clips (their mixed-down audio).
        Rig r;
        QString error;
        const quint64 uid = r.f.project.createCompoundClip({r.audioA, r.videoA},
            QStringLiteral("Compound"), {}, &error);
        QVERIFY2(uid != 0, qPrintable(error));
        // The compound clip is a Nested clip on the audio track, linked to the video one.
        const ClipData& inst = r.f.view().audioTracks[0].clips[0];
        QCOMPARE(int(inst.kind), int(ClipKind::Nested));
        r.f.selection.setClips({inst.id});
        const QVector<quint64> targets = silenceTargets(r.f.project, r.f.selection);
        QCOMPARE(targets.size(), 1);
        // Its levels come from the real mixer over the clip's frames.
        const auto snapshot = r.f.project.timeline()->snapshot();
        const silencecut::Levels levels = silencecut::analyseMix(*snapshot, inst.id,
            makeMediaPathMap(r.f.project.mediaPool()->state()));
        QVERIFY2(levels.valid, qPrintable(levels.error));
        QVERIFY(levels.timelineTime);
        QVERIFY(std::abs(int(levels.db.size()) - 500) <= 1);
        QVERIFY(levels.db[100] < -60.0f); // 1 - 2.5 s of a.wav is silent
        QVERIFY(levels.db[20] > -20.0f); // tone
        silencecut::Params p;
        p.minSilenceSec = 0.4;
        const auto plan = silencecut::planClip(r.f.view(), inst.id, levels, p);
        QVERIFY2(plan.skipReason.isEmpty(), qPrintable(plan.skipReason));
        QCOMPARE(plan.cuts, (Cuts {{28, 60}, {90, 97}}));
        // The dialog does the same and cuts the instance and its linked video instance.
        RippleDeleteSilenceDialog dialog(&r.f.project, targets);
        dialog.show();
        dialog.waitForAnalysis();
        dialog.setParams(p);
        QCOMPARE(dialog.previewText(), QStringLiteral("2 silent parts, 1.6 s"));
        QCOMPARE(dialog.applyCuts(), 2);
        QCOMPARE(r.f.view().audioTracks[0].end(), 125 - 39);
        QCOMPARE(r.f.view().videoTracks[0].end(), 125 - 39);
    }

    void cancelLeavesTheTimeline()
    {
        Rig r;
        const int steps = r.f.project.undoStack()->count();
        RippleDeleteSilenceDialog dialog(&r.f.project, {r.audioA});
        dialog.show();
        dialog.reject();
        QCOMPARE(dialog.result(), int(QDialog::Rejected));
        QCOMPARE(r.f.project.undoStack()->count(), steps);
        QCOMPARE(r.f.view().audioTracks[0].end(), 125);
    }

private:
    QString path(const char* name) const { return m_dir.filePath(QString::fromLatin1(name)); }

    silencecut::Levels analyseFile(const char* name) const
    {
        audionorm::Source s;
        s.path = path(name);
        s.endUs = 5'000'000;
        return silencecut::analyse(s);
    }

    /// Two clips of one pair: the audio clip A (a.wav) on A1 and its linked video clip on V1.
    struct Rig
    {
        TimelineFixture f;
        quint64 audioA = 0, videoA = 0;
        Rig() { audioA = addPair(0, "a.wav", 0, &videoA); }
        /// Audio clip of @p file on audio track @p track at @p start with a linked video clip.
        quint64 addPair(int64_t start, const char* file, int track = 0, quint64* video = nullptr)
        {
            MediaItem item;
            item.path = TestSilenceCut::dirPath() + QLatin1Char('/') + QString::fromLatin1(file);
            item.name = QString::fromLatin1(file);
            item.info.valid = item.info.hasAudio = true;
            item.info.durationUs = 5'000'000;
            const QString id = f.project.mediaPool()->addItem(item);
            ClipData c;
            c.kind = ClipKind::Media;
            c.mediaId = id;
            c.name = item.name;
            c.start = start;
            c.duration = 125;
            c.sourceDurationUs = 5'000'000;
            f.project.beginEdit(QStringLiteral("setup"));
            const quint64 a = ops::overwriteClip(f.data(), {TrackType::Audio, track}, c);
            ClipData v = c;
            const quint64 vid = ops::overwriteClip(f.data(), {TrackType::Video, track}, v);
            ops::linkClips(f.data(), {a, vid});
            f.project.endEdit();
            if (video)
                *video = vid;
            return a;
        }
    };

    silencecut::Plan planFor(Rig& r, quint64 clip, const char* file, silencecut::Params p = {}) const
    {
        p.minSilenceSec = std::max(p.minSilenceSec, 0.01);
        return silencecut::planClip(r.f.view(), clip, analyseFile(file), p);
    }

    QTemporaryDir m_dir;
public:
    static QString dirPath() { return s_dir; }
    static QString s_dir;
};

QString TestSilenceCut::s_dir;

QTEST_MAIN(TestSilenceCut)
#include "test_silencecut.moc"
