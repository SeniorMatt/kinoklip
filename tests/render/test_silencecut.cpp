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
#include "render/AudioMixer.h"
#include "render/SilenceCut.h"
#include "ui/dialogs/RippleDeleteSilenceDialog.h"
#include "ui/timeline/TimelineController.h"
#include "ui/timeline/TimelineWidget.h"

#include <QCheckBox>
#include <QComboBox>
#include <QContextMenuEvent>
#include <QFileInfo>
#include <QMenu>
#include <QScrollBar>
#include <QSettings>
#include <QTimer>
#include <QWheelEvent>
#include <QElapsedTimer>
#include <QProcess>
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
            silencecut::Params basis;
            basis.useSourceSpeed = true; // the minimum length and the padding in source time
            const auto plan = planFor(r, r.audioA, "a.wav", basis);
            QVERIFY2(plan.skipReason.isEmpty(), qPrintable(plan.skipReason));
            QCOMPARE(plan.cuts, (Cuts {{14, 30}, {45, 48}}));
        }
        {
            Rig r;
            ClipData& a = r.f.data().audioTracks[0].clips[0];
            a.speed = 0.5; // 250 frames show the 5 s
            a.duration = 250;
            silencecut::Params basis;
            basis.useSourceSpeed = true;
            const auto plan = planFor(r, r.audioA, "a.wav", basis);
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
        p.useSourceSpeed = true;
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
        silencecut::Params basis;
        basis.useSourceSpeed = true;
        const auto plan = planFor(r, r.audioA, "a.wav", basis);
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

    void benchmarkCompoundAnalysis()
    {
        // Manual timing (KK_SILENCE_BENCH=1): a compound clip of several minutes against the
        // media clip it is made of.
        if (qEnvironmentVariableIsEmpty("KK_SILENCE_BENCH"))
            QSKIP("set KK_SILENCE_BENCH=1 to time the analysis");
        const int minutes = qEnvironmentVariableIntValue("KK_SILENCE_BENCH");
        const double seconds = 60.0 * minutes;
        const QString wav = path("long.wav");
        QVERIFY(writeWav(wav, int(seconds * kRate), [](int i) {
            const double t = double(i) / kRate;
            if (std::fmod(t, 7.0) > 4.5)
                return 0.0;
            return 0.4 * std::sin(2.0 * std::numbers::pi * 440.0 * i / kRate);
        }));
        // Real recordings are compressed: the benchmark uses an AAC file when ffmpeg is there.
        QString file = wav;
        if (QProcess::execute(QStringLiteral("ffmpeg"), {QStringLiteral("-y"), QStringLiteral("-loglevel"),
                QStringLiteral("error"), QStringLiteral("-i"), wav, QStringLiteral("-c:a"),
                QStringLiteral("aac"), QStringLiteral("-b:a"), QStringLiteral("128k"),
                path("long.m4a")}) == 0)
            file = path("long.m4a");
        TimelineFixture f;
        MediaItem item;
        item.path = file;
        item.name = QStringLiteral("long");
        item.info.valid = item.info.hasAudio = true;
        item.info.durationUs = int64_t(seconds * 1e6);
        const QString id = f.project.mediaPool()->addItem(item);
        const int64_t frames = int64_t(seconds * 25);
        ClipData c;
        c.kind = ClipKind::Media;
        c.mediaId = id;
        c.name = item.name;
        c.duration = frames;
        c.sourceDurationUs = item.info.durationUs;
        f.project.beginEdit(QStringLiteral("setup"));
        const quint64 a = ops::overwriteClip(f.data(), {TrackType::Audio, 0}, c);
        const quint64 v = ops::overwriteClip(f.data(), {TrackType::Video, 0}, c);
        ops::linkClips(f.data(), {a, v});
        f.project.endEdit();
        QElapsedTimer clock;
        audionorm::Source src;
        src.path = file;
        src.endUs = item.info.durationUs;
        clock.start();
        const auto media = silencecut::analyse(src);
        const qint64 mediaMs = clock.elapsed();
        QString error;
        QVERIFY(f.project.createCompoundClip({a, v}, QStringLiteral("Compound"), {}, &error) != 0);
        const ClipData& inst = f.view().audioTracks[0].clips[0];
        const auto snapshot = f.project.timeline()->snapshot();
        const auto paths = makeMediaPathMap(f.project.mediaPool()->state());
        clock.restart();
        const auto first = silencecut::analyseMix(*snapshot, inst.id, paths);
        const qint64 firstMs = clock.elapsed();
        clock.restart();
        const auto second = silencecut::analyseMix(*snapshot, inst.id, paths);
        const qint64 secondMs = clock.elapsed();
        QVERIFY(media.valid && first.valid && second.valid);
        qInfo().noquote() << QStringLiteral("BENCH %1 min: media clip %2 ms, compound first %3 ms, "
                                            "compound again %4 ms")
                                 .arg(minutes).arg(mediaMs).arg(firstMs).arg(secondMs);
    }

    void speedBasisCheckboxCountsTimelineOrSourceTime()
    {
        // Issue 50: a 1.5 s silence of the source (1.0 - 2.5 s of a.wav) lasts 0.75 s on the
        // timeline at 200 %. The thresholds count timeline time unless "Use normal clip speed as
        // basis" is on. Frame f shows the source [0.08 f, 0.08 f + 0.08] s: the silence fills
        // frames 13 to 30 (0.72 s), the short one (3.5 - 4.0 s) frames 44 to 49 (0.24 s).
        Rig r;
        ClipData& a = r.f.data().audioTracks[0].clips[0];
        a.speed = 2.0;
        a.duration = 62;
        silencecut::Params p;
        p.minSilenceSec = 0.6; // below the source silence (1.5 s), above the timeline one
        p.padBeforeSec = p.padAfterSec = 0.0;
        QCOMPARE(planFor(r, r.audioA, "a.wav", p).cuts, (Cuts {{13, 31}})); // 0.72 s >= 0.6 s
        p.minSilenceSec = 0.8; // the clip's silence is 0.72 s on the timeline: stays
        QCOMPARE(planFor(r, r.audioA, "a.wav", p).cuts, (Cuts {}));
        p.useSourceSpeed = true; // 1.5 s of the source: cut, as before
        QCOMPARE(planFor(r, r.audioA, "a.wav", p).cuts, (Cuts {{13, 31}}));
        // The padding counts in timeline time too: 0.1 s = 2.5 frames on each side.
        p.useSourceSpeed = false;
        p.minSilenceSec = 0.4;
        p.padBeforeSec = p.padAfterSec = 0.1;
        QCOMPARE(planFor(r, r.audioA, "a.wav", p).cuts, (Cuts {{16, 28}}));
        // At 50 % the silences are twice as long: the 0.5 s one passes a 0.8 s minimum.
        a.speed = 0.5;
        a.duration = 250;
        p.minSilenceSec = 0.8;
        p.padBeforeSec = p.padAfterSec = 0.0;
        QCOMPARE(planFor(r, r.audioA, "a.wav", p).cuts, (Cuts {{50, 125}, {175, 200}}));
        // Normal speed is the same either way.
        a.speed = 1.0;
        a.duration = 125;
        p.minSilenceSec = 0.4;
        const auto off = planFor(r, r.audioA, "a.wav", p).cuts;
        p.useSourceSpeed = true;
        QCOMPARE(planFor(r, r.audioA, "a.wav", p).cuts, off);
    }

    void speedBasisCheckboxInTheDialog()
    {
        Rig r;
        for (const TrackRef ref : {TrackRef {TrackType::Audio, 0}, TrackRef {TrackType::Video, 0}}) {
            ClipData& c = r.f.data().track(ref)->clips[0];
            c.speed = 2.0;
            c.duration = 62;
        }
        QSettings().clear();
        RippleDeleteSilenceDialog dialog(&r.f.project, {r.audioA});
        dialog.show();
        dialog.waitForAnalysis();
        auto* box = dialog.findChild<QCheckBox*>(QStringLiteral("SilenceSourceSpeed"));
        QVERIFY(box);
        QCOMPARE(box->text(), QStringLiteral("Use normal clip speed as basis"));
        QVERIFY(!box->isChecked()); // off by default
        silencecut::Params p;
        p.minSilenceSec = 0.8;
        p.padBeforeSec = p.padAfterSec = 0.0;
        dialog.setParams(p);
        QCOMPARE(silencecut::count(dialog.plans()), 0);
        QVERIFY(dialog.previewText().startsWith(QStringLiteral("0 silent parts")));
        box->setChecked(true); // the normal-speed basis: the 1.3 s silence is long enough
        QCOMPARE(dialog.plans()[0].cuts, (Cuts {{13, 31}}));
        QVERIFY(dialog.params().useSourceSpeed);
        QCOMPARE(dialog.applyCuts(), 1);
        QVERIFY(QSettings().value(QStringLiteral("rippleDeleteSilence/useSourceSpeed")).toBool());
        // Remembered: the next dialog starts with it on.
        TimelineFixture other;
        RippleDeleteSilenceDialog again(&other.project, {});
        QVERIFY(again.findChild<QCheckBox*>(QStringLiteral("SilenceSourceSpeed"))->isChecked());
        QSettings().clear();
    }

    void compoundCutsAreTheSameAsTheSequentialMix()
    {
        // The compound analysis mixes pieces of 30 s in parallel; the cuts, across the piece
        // borders at 30 s and 60 s too, are the ones a single sequential mix gives.
        QVERIFY(writeGappy(path("long70.wav"), 70.0, {{10.0, 11.5}, {29.5, 30.9}, {59.2, 61.0}}));
        silencecut::clearLevelCache();
        Compound c;
        makeCompound(c, path("long70.wav"), 70.0);
        const auto snapshot = c.f.project.timeline()->snapshot();
        const auto paths = makeMediaPathMap(c.f.project.mediaPool()->state());
        const silencecut::Levels fast = silencecut::analyseMix(*snapshot, c.clip, paths);
        const silencecut::Levels reference = sequentialMix(*snapshot, c.clip, paths);
        QVERIFY(fast.valid && reference.valid);
        QCOMPARE(fast.db.size(), reference.db.size());
        silencecut::Params p;
        p.minSilenceSec = 0.4;
        const auto a = silencecut::planClip(c.f.view(), c.clip, fast, p).cuts;
        const auto b = silencecut::planClip(c.f.view(), c.clip, reference, p).cuts;
        QCOMPARE(int(a.size()), 3);
        QCOMPARE(a.size(), b.size());
        for (size_t i = 0; i < a.size(); ++i) {
            QVERIFY2(std::abs(a[i].first - b[i].first) <= 1 && std::abs(a[i].second - b[i].second) <= 1,
                qPrintable(QStringLiteral("cut %1").arg(i)));
        }
        // 29.5 - 30.9 s straddles the border: 29.6 - 30.8 s with the padding.
        QVERIFY(std::abs(a[1].first - 740) <= 1 && std::abs(a[1].second - 770) <= 1);
    }

    void aSecondAnalysisOfACompoundClipComesFromTheCache()
    {
        QVERIFY(writeGappy(path("long70.wav"), 70.0, {{10.0, 11.5}, {29.5, 30.9}, {59.2, 61.0}}));
        silencecut::clearLevelCache();
        Compound c;
        makeCompound(c, path("long70.wav"), 70.0);
        const auto snapshot = c.f.project.timeline()->snapshot();
        const auto paths = makeMediaPathMap(c.f.project.mediaPool()->state());
        QVERIFY(!silencecut::mixIsCached(*snapshot, c.clip, paths));
        QElapsedTimer clock;
        clock.start();
        const auto first = silencecut::analyseMix(*snapshot, c.clip, paths);
        const qint64 firstMs = clock.elapsed();
        QVERIFY(first.valid);
        QVERIFY(silencecut::mixIsCached(*snapshot, c.clip, paths));
        clock.restart();
        const auto second = silencecut::analyseMix(*snapshot, c.clip, paths);
        const qint64 secondMs = clock.elapsed();
        QCOMPARE(second.db, first.db);
        QVERIFY2(secondMs < 50 && secondMs * 4 <= std::max<qint64>(firstMs, 20),
            qPrintable(QStringLiteral("first %1 ms, second %2 ms").arg(firstMs).arg(secondMs)));
        // The dialog opened again on the same clip is ready at once.
        clock.restart();
        RippleDeleteSilenceDialog dialog(&c.f.project, {c.clip});
        dialog.show();
        dialog.waitForAnalysis();
        QVERIFY2(clock.elapsed() < 500, qPrintable(QString::number(clock.elapsed())));
        QVERIFY(!dialog.previewText().isEmpty() && !dialog.isAnalysing());
        // Another speed needs no new mix (#50); changing what is heard does.
        c.f.project.beginEdit(QStringLiteral("speed"));
        c.f.data().audioTracks[0].clips[0].speed = 2.0;
        c.f.data().audioTracks[0].clips[0].duration = c.f.view().audioTracks[0].clips[0].duration / 2 - 2;
        c.f.project.endEdit();
        QVERIFY(silencecut::mixIsCached(*c.f.project.timeline()->snapshot(), c.clip, paths));
        c.f.project.beginEdit(QStringLiteral("edit"));
        c.f.data().audioTracks[0].clips[0].fadeInFrames = 10;
        c.f.project.endEdit();
        const auto after = c.f.project.timeline()->snapshot();
        QVERIFY(!silencecut::mixIsCached(*after, c.clip, paths));
    }

    void theCompoundClipHasTheRippleDeleteSilenceEntryInItsMenu()
    {
        for (const bool compound : {false, true}) {
            TimelineFixture f;
            TimelineController controller(f.ctx);
            TimelineWidget w(f.ctx, &controller);
            controller.connectActions();
            w.setThumbnailProvider({});
            w.setWaveformProvider({});
            w.resize(1200, 500);
            w.show();
            QVERIFY(QTest::qWaitForWindowExposed(&w));
            w.setPixelsPerFrame(10.0, 0);
            w.scrollToFrame(0);
            quint64 audio = 0;
            {
                MediaItem item;
                item.path = path("a.wav");
                item.name = QStringLiteral("a");
                item.info.valid = item.info.hasAudio = true;
                item.info.durationUs = 5'000'000;
                const QString id = f.project.mediaPool()->addItem(item);
                ClipData c;
                c.kind = ClipKind::Media;
                c.mediaId = id;
                c.name = item.name;
                c.duration = 125;
                c.sourceDurationUs = 5'000'000;
                f.project.beginEdit(QStringLiteral("setup"));
                audio = ops::overwriteClip(f.data(), {TrackType::Audio, 0}, c);
                f.project.endEdit();
            }
            if (compound) {
                QString error;
                QVERIFY(f.project.createCompoundClip({audio}, QStringLiteral("Compound"), {}, &error) != 0);
                QCOMPARE(int(f.view().audioTracks[0].clips[0].kind), int(ClipKind::Nested));
            }
            const TimelineLayout& L = w.layout();
            const QRect row = L.rowRect(L.rowOf({TrackType::Audio, 0}));
            const QPoint pos(int(L.frameToX(30)), row.center().y());
            QStringList texts;
            QTimer::singleShot(0, [&texts] {
                if (auto* menu = qobject_cast<QMenu*>(QApplication::activePopupWidget())) {
                    for (QAction* a : menu->actions())
                        texts.append(a->text().remove(QLatin1Char('&')));
                    menu->close();
                }
            });
            QContextMenuEvent event(QContextMenuEvent::Mouse, pos, w.viewport()->mapToGlobal(pos));
            QCoreApplication::sendEvent(w.viewport(), &event);
            QVERIFY2(texts.contains(QStringLiteral("Ripple Delete Silence…")),
                qPrintable(QStringLiteral("compound=%1: %2").arg(compound).arg(texts.join('|'))));
        }
    }

    void theDialogDoesNotBlockTheTimeline()
    {
        // Issue 50: the timeline stays usable (scroll, zoom) while the dialog is open.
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
        view->setPixelsPerFrame(40.0, 0); // 5000 px of clip: scrollable
        view->scrollToFrame(0);
        RippleDeleteSilenceDialog dialog(&r.f.project, {r.audioA}, &host);
        dialog.show();
        dialog.waitForAnalysis();
        QVERIFY(dialog.isVisible());
        QVERIFY(!dialog.isModal());
        QCOMPARE(int(dialog.windowModality()), int(Qt::NonModal));
        QCOMPARE(int(QApplication::activeModalWidget() == &dialog), 0);
        const int scroll0 = view->horizontalScrollBar()->value();
        const double zoom0 = view->pixelsPerFrame();
        const auto wheel = [&](Qt::KeyboardModifiers mods) {
            QWheelEvent e(QPointF(600, 100), view->viewport()->mapToGlobal(QPointF(600, 100)), {},
                QPoint(0, -120), Qt::NoButton, mods, Qt::NoScrollPhase, false);
            QApplication::sendEvent(view->viewport(), &e);
        };
        wheel(Qt::ControlModifier);
        wheel(Qt::ControlModifier);
        wheel(Qt::AltModifier);
        wheel(Qt::NoModifier);
        QVERIFY(view->horizontalScrollBar()->value() != scroll0 || view->pixelsPerFrame() != zoom0);
        // The red preview stays live while the timeline is used.
        QVERIFY(!dialog.highlight().isEmpty());
        view->horizontalScrollBar()->setValue(900);
        silencecut::Params p;
        p.minSilenceSec = 1.0;
        dialog.setParams(p);
        QCOMPARE(view->silenceHighlight().value(r.audioA), (Cuts {{28, 60}}));
    }

    void editingTheTimelineWhileTheDialogIsOpenPlansAgain()
    {
        Rig r;
        RippleDeleteSilenceDialog dialog(&r.f.project, {r.audioA});
        dialog.show();
        dialog.waitForAnalysis();
        silencecut::Params p;
        p.minSilenceSec = 0.4;
        dialog.setParams(p);
        QCOMPARE(dialog.plans()[0].cuts, (Cuts {{28, 60}, {90, 97}}));
        const int runs = dialog.analysisRuns();
        // The clip moves right: the same levels, the cuts follow (no new analysis).
        r.f.project.beginEdit(QStringLiteral("move"));
        r.f.data().audioTracks[0].clips[0].start = 10;
        r.f.project.endEdit();
        QTRY_COMPARE(dialog.plans()[0].cuts, (Cuts {{38, 70}, {100, 107}}));
        QCOMPARE(dialog.analysisRuns(), runs);
        // The clip is trimmed: it shows only audio that was analysed, so the levels are cut
        // down to it and no new analysis runs (#50).
        r.f.project.beginEdit(QStringLiteral("trim"));
        r.f.data().audioTracks[0].clips[0].duration = 60;
        r.f.project.endEdit();
        QTRY_COMPARE(dialog.plans()[0].cuts, (Cuts {{38, 70}}));
        QCOMPARE(dialog.analysisRuns(), runs);
        // An edit followed at once by the button does not use the old cuts.
        r.f.project.beginEdit(QStringLiteral("trim"));
        r.f.data().audioTracks[0].clips[0].duration = 40;
        r.f.project.endEdit();
        QCOMPARE(dialog.applyCuts(), 1);
        QCOMPARE(r.f.view().audioTracks[0].end(), 10 + 28);
    }

    // Issue 50: levels are remembered in source time, so a clip that was split, trimmed,
    // retimed or analysed before is not decoded again, split pieces included.
    void splitPiecesKeepTheirSilencesWithoutAnalysis()
    {
        silencecut::clearLevelCache();
        Rig r;
        silencecut::Params p;
        p.minSilenceSec = 0.4;
        {
            RippleDeleteSilenceDialog dialog(&r.f.project, {r.audioA});
            dialog.show();
            dialog.waitForAnalysis();
            dialog.setParams(p);
            QCOMPARE(dialog.analysisRuns(), 1);
            r.f.project.beginEdit(QStringLiteral("split"));
            ops::splitClips(r.f.data(), {r.audioA, r.videoA}, 75);
            r.f.project.endEdit();
            QTRY_COMPARE(int(dialog.plans().size()), 2);
            QCOMPARE(dialog.plans()[0].cuts, (Cuts {{28, 60}}));
            QCOMPARE(dialog.plans()[1].cuts, (Cuts {{90, 97}}));
            r.f.project.beginEdit(QStringLiteral("speed"));
            r.f.data().audioTracks[0].clips[1].speed = 2.0;
            r.f.data().audioTracks[0].clips[1].duration = 25;
            r.f.project.endEdit();
            QTest::qWait(400);
            QCOMPARE(dialog.analysisRuns(), 1);
            QVERIFY(!dialog.isAnalysing());
        }
        // Opened again on a piece: ready at once, nothing decoded.
        RippleDeleteSilenceDialog again(&r.f.project, {r.f.view().audioTracks[0].clips[1].id});
        QCOMPARE(again.analysisRuns(), 0);
        QVERIFY(!again.isAnalysing());
    }

    // Issue 50: the red marks move with the clip as soon as it moves, not after the dialog has
    // planned again.
    void redMarksFollowADraggedClip()
    {
        Rig r;
        TimelineController controller(r.f.ctx);
        TimelineWidget view(r.f.ctx, &controller);
        view.setThumbnailProvider({});
        view.setWaveformProvider({});
        view.setSilenceHighlight({{r.audioA, {{28, 60}}}});
        r.f.project.beginEdit(QStringLiteral("drag"));
        r.f.data().audioTracks[0].clips[0].start = 10;
        QCOMPARE(view.shownSilence(r.audioA), (Cuts {{38, 70}}));
        // A trimmed head leaves the marks on their sound.
        r.f.data().audioTracks[0].clips[0].sourceInUs += 400'000;
        QCOMPARE(view.shownSilence(r.audioA), (Cuts {{28, 60}}));
        r.f.project.endEdit();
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

    /// A compound clip (audio + linked video of @p file, @p seconds long) in a fresh timeline.
    struct Compound
    {
        TimelineFixture f;
        quint64 clip = 0; ///< the Nested audio clip
    };
    void makeCompound(Compound& c, const QString& file, double seconds) const
    {
        MediaItem item;
        item.path = file;
        item.name = QFileInfo(file).baseName();
        item.info.valid = item.info.hasAudio = true;
        item.info.durationUs = int64_t(seconds * 1e6);
        const QString id = c.f.project.mediaPool()->addItem(item);
        ClipData m;
        m.kind = ClipKind::Media;
        m.mediaId = id;
        m.name = item.name;
        m.duration = int64_t(seconds * 25);
        m.sourceDurationUs = item.info.durationUs;
        c.f.project.beginEdit(QStringLiteral("setup"));
        const quint64 a = ops::overwriteClip(c.f.data(), {TrackType::Audio, 0}, m);
        const quint64 v = ops::overwriteClip(c.f.data(), {TrackType::Video, 0}, m);
        ops::linkClips(c.f.data(), {a, v});
        c.f.project.endEdit();
        QString error;
        if (c.f.project.createCompoundClip({a, v}, QStringLiteral("Compound"), {}, &error) != 0)
            c.clip = c.f.view().audioTracks[0].clips[0].id;
    }

    /// The levels of compound clip @p clip played through one mixer from its first frame to its
    /// last, in one go (what analyseMix() did before it mixed in pieces).
    static silencecut::Levels sequentialMix(const TimelineData& snapshot, quint64 clip,
        const std::shared_ptr<const MediaPathMap>& paths)
    {
        silencecut::Levels out;
        out.timelineTime = true;
        const auto loc = ops::findClip(snapshot, clip);
        TimelineData only = snapshot;
        ClipData c = snapshot.track(loc->track)->clips[size_t(loc->clipIndex)];
        only.videoTracks.clear();
        only.subtitleTracks.clear();
        TrackData track = *snapshot.track(loc->track);
        track.clips = {c};
        only.audioTracks = {track};
        const int64_t first = framesToSamples48k(c.start, snapshot.fps);
        const int64_t total = framesToSamples48k(c.end(), snapshot.fps) - first;
        AudioMixer mixer;
        mixer.setMediaPaths(paths);
        std::vector<float> buf(24000 * 2);
        for (int64_t at = 0; at < total; at += 24000) {
            const int n = int(std::min<int64_t>(24000, total - at));
            mixer.mix(only, first + at, n, buf.data());
            for (int i = 0; i < n; i += 480) {
                double sum = 0.0;
                const int k = std::min(480, n - i);
                for (int s = 0; s < k * 2; ++s)
                    sum += double(buf[size_t(i) * 2 + size_t(s)]) * buf[size_t(i) * 2 + size_t(s)];
                const double ms = sum / (k * 2);
                out.db.push_back(ms > 1e-20 ? float(10.0 * std::log10(ms)) : -200.0f);
            }
        }
        out.valid = true;
        return out;
    }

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
