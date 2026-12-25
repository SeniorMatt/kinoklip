// SPDX-License-Identifier: GPL-3.0-or-later
// Recording through the real audio path (spec 377.16): the timeline plays on the system's output,
// the real QAudioSource records from a loopback of it, and the recorded clip's clicks must sit
// where the timeline's clicks are. Needs the sound server linux-build.yml starts (KK_AUDIO_E2E=1,
// sinks "kkout" and "kkroom", sources "kkloop" and "kkmic"); skipped everywhere else.
#include "core/EditOps.h"
#include "core/MediaPool.h"
#include "core/Preferences.h"
#include "core/Project.h"
#include "core/SelectionModel.h"
#include "core/Timeline.h"
#include "media/WavWriter.h"
#include "playback/PlaybackEngine.h"
#include "ui/audio/VoiceOverController.h"
#include "ui/common/ActionRegistry.h"
#include "ui/common/AppContext.h"
#include "ui/common/StandardActions.h"

#include <QElapsedTimer>
#include <QFile>
#include <QProcess>
#include <QSignalSpy>
#include <QSettings>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>

#include <algorithm>
#include <cmath>
#include <memory>

using namespace kk;

namespace {

constexpr int kRate = 48000;
const double kClicks[] = {2.0, 3.0, 4.0, 5.0};

struct Wav
{
    int rate = 0;
    int channels = 0;
    std::vector<float> ch0;
};

/// The 24-bit files the recorder writes.
Wav readWav(const QString& path)
{
    Wav w;
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        return w;
    const QByteArray b = f.readAll();
    if (b.size() < 44)
        return w;
    auto byte = [&](qsizetype o) { return quint32(quint8(b[o])); };
    w.channels = int(byte(22) | byte(23) << 8);
    w.rate = int(byte(24) | byte(25) << 8 | byte(26) << 16);
    for (qsizetype o = 44; o + 3 * w.channels <= b.size(); o += 3 * w.channels) {
        const qint32 v = qint32((byte(o) | byte(o + 1) << 8 | byte(o + 2) << 16) << 8) >> 8;
        w.ch0.push_back(float(v) / 8388608.0f);
    }
    return w;
}

/// Seconds into the file of each loud onset (at most one per 0.5 s).
std::vector<double> onsets(const Wav& w, float threshold)
{
    std::vector<double> at;
    for (size_t i = 0; i < w.ch0.size(); ++i) {
        if (std::fabs(w.ch0[i]) > threshold) {
            at.push_back(double(i) / w.rate);
            i += size_t(w.rate / 2);
        }
    }
    return at;
}

struct Rig
{
    QTemporaryDir dir;
    Project project;
    SelectionModel selection;
    ActionRegistry actions;
    AppContext ctx;
    std::unique_ptr<PlaybackEngine> engine;
    std::unique_ptr<VoiceOverController> vo;

    Rig()
    {
        actions.loadDefaultKeymap();
        registerStandardActions(actions);
        engine = std::make_unique<PlaybackEngine>();
        engine->setMediaPool(project.mediaPool());
        engine->setTimeline(project.timeline());
        ctx.project = &project;
        ctx.selection = &selection;
        ctx.actions = &actions;
        ctx.playback = engine.get();
        vo = std::make_unique<VoiceOverController>(ctx);
        project.beginEdit(QStringLiteral("Tracks"));
        while (project.timeline()->data().audioTracks.size() < 3)
            editops::addTrack(project.timeline()->mutableData(), TrackType::Audio);
        project.endEdit();
        // A1: ten seconds of silence with a 2 ms click at 2, 3, 4 and 5 s.
        const QString path = dir.filePath(QStringLiteral("clicks.wav"));
        media::WavWriter w;
        w.open(path, kRate, 1, 24);
        std::vector<float> sound(size_t(10 * kRate), 0.0f);
        for (const double click : kClicks) {
            for (int i = 0; i < 96; ++i)
                sound[size_t(click * kRate) + size_t(i)] = (i / 12) % 2 ? -0.95f : 0.95f;
        }
        w.write(sound.data(), int64_t(sound.size()));
        w.close();
        const QString id = project.importMedia({path}).importedIds.value(0);
        const MediaItem* item = project.mediaPool()->item(id);
        ClipData clip;
        clip.kind = ClipKind::Media;
        clip.mediaId = id;
        clip.start = 0;
        clip.duration = usToFrames(item->info.durationUs, data().fps);
        clip.sourceDurationUs = item->info.durationUs;
        project.beginEdit(QStringLiteral("Clicks"));
        editops::overwriteClip(
            project.timeline()->mutableData(), TrackRef {TrackType::Audio, 0}, clip);
        project.endEdit();
        project.save(dir.filePath(QStringLiteral("e2e.kkproj")));
    }

    const TimelineData& data() const { return project.timeline()->data(); }
    quint64 track(int i) const { return data().audioTracks[size_t(i)].id; }
    int64_t frameOf(double seconds) const
    {
        return usToFrames(int64_t(seconds * 1e6), data().fps);
    }

    /// Timeline seconds of each click heard inside the clip of @p take; prints the errors.
    std::vector<double> errorsMs(const VoiceOverController::Take& take, const char* what)
    {
        const Wav w = readWav(take.path);
        const double start = framesToUs(take.clipStart, data().fps) / 1e6;
        const double skip = take.sourceInUs / 1e6;
        const double length = framesToUs(take.clipDuration, data().fps) / 1e6;
        std::vector<double> errors;
        for (const double at : onsets(w, 0.5f)) {
            if (at < skip || at > skip + length)
                continue;
            const double onTimeline = start + at - skip;
            const double nearest = std::round(onTimeline);
            errors.push_back((onTimeline - nearest) * 1000.0);
            qInfo("%s: click of %.0f s recorded at %.4f s (error %+.2f ms)", what, nearest,
                onTimeline, errors.back());
        }
        return errors;
    }

    void report() const
    {
        auto estimates = vo->syncEstimates();
        if (estimates.empty()) {
            qInfo("no sync estimates");
            return;
        }
        std::sort(estimates.begin(), estimates.end());
        const auto at = [&](int percent) { return estimates[(estimates.size() - 1) * percent / 100]; };
        qInfo("sync estimates: %zu, 0%% %.4f 25%% %.4f 50%% %.4f 75%% %.4f 90%% %.4f 100%% %.4f s",
            estimates.size(), at(0), at(25), at(50), at(75), at(90), at(100));
    }
};

double worst(const std::vector<double>& errors)
{
    double w = 0;
    for (const double e : errors)
        w = std::max(w, std::fabs(e));
    return w;
}

/// Peak of what the default output plays during @p ms.
float peakOfOutput(int ms)
{
    QProcess capture;
    capture.start(QStringLiteral("parec"),
        {QStringLiteral("--raw"), QStringLiteral("--format=s16le"), QStringLiteral("--rate=48000"),
            QStringLiteral("--channels=1"), QStringLiteral("--latency-msec=20"),
            QStringLiteral("-d"), QStringLiteral("kkout.monitor")});
    if (!capture.waitForStarted())
        return -1;
    QTest::qWait(ms);
    capture.terminate();
    capture.waitForFinished();
    const QByteArray bytes = capture.readAllStandardOutput();
    int peak = 0; // an idle sink's monitor may deliver nothing at all: silence
    for (qsizetype i = 0; i + 1 < bytes.size(); i += 2) {
        const auto v = qint16(quint8(bytes[i]) | quint8(bytes[i + 1]) << 8);
        peak = std::max(peak, std::abs(int(v)));
    }
    return float(peak) / 32768.0f;
}

} // namespace

class TestAudioE2e : public QObject
{
    Q_OBJECT
private slots:
    void initTestCase()
    {
        if (qEnvironmentVariableIntValue("KK_AUDIO_E2E") != 1)
            QSKIP("No test sound server: set KK_AUDIO_E2E=1 with the sinks and sources of "
                  "linux-build.yml to record through the real audio path.");
        qunsetenv("KK_NO_AUDIO");
        QStandardPaths::setTestModeEnabled(true);
        QCoreApplication::setOrganizationName(QStringLiteral("kinoklip-tests"));
        QCoreApplication::setApplicationName(QStringLiteral("audioe2e"));
        const QList<AudioInputDevice> inputs = systemAudioInputs();
        QStringList names;
        for (const AudioInputDevice& d : inputs)
            names << QString::fromUtf8(d.id);
        qInfo() << "inputs:" << names;
        QVERIFY(names.contains(QStringLiteral("kkloop")));
        QVERIFY(names.contains(QStringLiteral("kkmic")));
    }
    void init()
    {
        QSettings s;
        s.clear();
        s.setValue(QLatin1String(prefs::kVoiceOverCountIn), 0);
    }

    void recordedClicksSitOnTheTimelineClicks()
    {
        for (int run = 0; run < 3; ++run) {
            Rig r;
            r.vo->setInputFor(r.track(1), "kkloop");
            QVERIFY(r.vo->arm(r.track(1)));
            QVERIFY(r.vo->startRecording());
            QTest::qWait(8000);
            r.vo->stopRecording();
            r.report();
            const auto errors = r.errorsMs(r.vo->lastTake(), "one track");
            QCOMPARE(errors.size(), size_t(4));
            QVERIFY2(worst(errors) < 10.0, qPrintable(QString::number(worst(errors))));
        }
    }

    void twoArmedTracksAreBothInSync()
    {
        Rig r;
        r.vo->setInputFor(r.track(1), "kkloop");
        r.vo->setInputFor(r.track(2), "kkloop");
        QVERIFY(r.vo->arm(r.track(1)));
        QVERIFY(r.vo->armAlso(r.track(2)));
        QVERIFY(r.vo->startRecording());
        QTest::qWait(8000);
        r.vo->stopRecording();
        r.report();
        QCOMPARE(r.vo->lastTakes().size(), size_t(2));
        for (const auto& take : r.vo->lastTakes()) {
            const auto errors = r.errorsMs(take, "two tracks");
            QCOMPARE(errors.size(), size_t(4));
            QVERIFY2(worst(errors) < 10.0, qPrintable(QString::number(worst(errors))));
        }
    }

    void adrBeepsAreHeardButNotInTheTake()
    {
        QSettings().setValue(QStringLiteral("adr/preRollSeconds"), 3);
        Rig r;
        AdrCue cue;
        cue.in = r.frameOf(3.5);
        cue.out = r.frameOf(5.5);
        r.project.beginEdit(QStringLiteral("Cue"));
        cue.id = r.project.timeline()->mutableData().allocateId();
        r.project.timeline()->mutableData().adrCues.push_back(cue);
        r.project.endEdit();
        r.vo->setInputFor(r.track(1), "kkloop");
        QVERIFY(r.vo->arm(r.track(1)));
        QVERIFY(r.vo->recordCue(cue.id));
        QTRY_VERIFY_WITH_TIMEOUT(!r.vo->isRecording(), 12000); // stops by itself
        QCOMPARE(r.vo->beeps(), 3);
        const auto take = r.vo->lastTake();
        r.report();
        const auto errors = r.errorsMs(take, "ADR");
        QCOMPARE(errors.size(), size_t(2));
        QVERIFY2(worst(errors) < 10.0, qPrintable(QString::number(worst(errors))));
        const Wav w = readWav(take.path);
        const size_t from = size_t(take.sourceInUs * w.rate / 1000000);
        // Before the cue the loopback heard the beeps (quieter than the clicks) ...
        int beepSamples = 0;
        for (size_t i = 0; i < from && i < w.ch0.size(); ++i)
            beepSamples += std::fabs(w.ch0[i]) > 0.1f && std::fabs(w.ch0[i]) < 0.5f;
        qInfo("beep samples in the pre-roll: %d", beepSamples);
        QVERIFY2(beepSamples > w.rate / 10, qPrintable(QString::number(beepSamples)));
        // ... and the clip holds nothing but the timeline: silence and two short clicks.
        const size_t to = std::min(
            w.ch0.size(), from + size_t(framesToUs(take.clipDuration, r.data().fps) * w.rate / 1000000));
        int loud = 0;
        for (size_t i = from; i < to; ++i)
            loud += std::fabs(w.ch0[i]) > 0.1f;
        QVERIFY2(loud < w.rate / 50, qPrintable(QString::number(loud)));
    }

    void monitoringPlaysTheMicrophoneOnlyWhenOn()
    {
        Rig r;
        QProcess room;
        room.start(QStringLiteral("pacat"),
            {QStringLiteral("--raw"), QStringLiteral("--format=s16le"),
                QStringLiteral("--rate=48000"), QStringLiteral("--channels=1"),
                QStringLiteral("--latency-msec=50"), QStringLiteral("-d"),
                QStringLiteral("kkroom")});
        QVERIFY(room.waitForStarted());
        QByteArray tone(20 * kRate * 2, '\0');
        for (int i = 0; i < 20 * kRate; ++i) {
            const auto v = qint16(8000 * std::sin(2.0 * M_PI * 440.0 * i / kRate));
            tone[2 * i] = char(v & 0xff);
            tone[2 * i + 1] = char(v >> 8);
        }
        room.write(tone);
        r.vo->setInputFor(r.track(1), "kkmic");
        QVERIFY(r.vo->arm(r.track(1)));
        QTest::qWait(3000);
        qInfo("microphone peak %.3f, pacat running %d, %s", double(r.vo->peak()),
            int(room.state() == QProcess::Running), room.readAllStandardError().constData());
        QTRY_VERIFY_WITH_TIMEOUT(r.vo->peak() > 0.1f, 5000); // the microphone hears the room
        const float off = peakOfOutput(1000);
        QVERIFY2(off >= 0 && off < 0.01f, qPrintable(QString::number(off)));
        r.vo->setMonitoring(true);
        QTest::qWait(300);
        const float on = peakOfOutput(1000);
        QVERIFY2(on > 0.1f, qPrintable(QString::number(on)));
        r.vo->setMonitoring(false);
        room.kill();
        room.waitForFinished();
    }

    void unpluggingWhileRecordingKeepsTheTake()
    {
        // The workflow loads "kkusb" as a second microphone; it is taken away mid-take.
        QProcess pactl;
        pactl.start(QStringLiteral("pactl"),
            {QStringLiteral("list"), QStringLiteral("short"), QStringLiteral("modules")});
        QVERIFY(pactl.waitForFinished());
        QString module;
        const QStringList lines = QString::fromUtf8(pactl.readAllStandardOutput()).split('\n');
        for (const QString& line : lines) {
            if (line.contains(QLatin1String("source_name=kkusb")))
                module = line.section('\t', 0, 0);
        }
        QVERIFY(!module.isEmpty());
        Rig r;
        r.vo->setInputFor(r.track(1), "kkusb");
        QVERIFY(r.vo->arm(r.track(1)));
        QVERIFY(r.vo->startRecording());
        QTest::qWait(2000);
        QSignalSpy messages(r.vo.get(), &VoiceOverController::message);
        const int unloaded = QProcess::execute(
            QStringLiteral("pactl"), {QStringLiteral("unload-module"), module});
        QProcess sources;
        sources.start(QStringLiteral("pactl"),
            {QStringLiteral("list"), QStringLiteral("short"), QStringLiteral("sources")});
        QVERIFY(sources.waitForFinished());
        qInfo("unload-module %s: %d, sources now: %s", qPrintable(module), unloaded,
            sources.readAllStandardOutput().simplified().constData());
        QElapsedTimer gone;
        gone.start();
        QTRY_VERIFY_WITH_TIMEOUT(!r.vo->isRecording(), 20000);
        QStringList inputs;
        for (const AudioInputDevice& d : r.vo->inputs())
            inputs << QString::fromUtf8(d.id);
        qInfo("unplugged: stopped after %lld ms, message \"%s\", inputs left: %s", gone.elapsed(),
            qPrintable(messages.isEmpty() ? QString() : messages.first().first().toString()),
            qPrintable(inputs.join(QLatin1Char(' '))));
        QVERIFY(gone.elapsed() < 6000);
        QVERIFY(!messages.isEmpty());
        QVERIFY(!r.vo->lastMessage().isEmpty() || !r.vo->lastTake().path.isEmpty());
        QVERIFY(r.vo->lastTake().clipId);
        QVERIFY(r.vo->lastTake().sampleFrames > kRate);
    }
};

QTEST_MAIN(TestAudioE2e)
#include "test_audioe2e.moc"
