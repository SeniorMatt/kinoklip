// SPDX-License-Identifier: GPL-3.0-or-later
// AudioMixer tests: sample accuracy, gain/pan maths, volume keyframes, mute/solo, speed,
// crossfades under (linked) video transitions, fades at track ends, soft clipper.
// Uses mono_ramp_48k.wav: sample n = ((n mod 4800) / 4800)·2 − 1, so every value tells its
// own source position.
#include "RenderTestUtil.h"
#include "render/AudioMixer.h"

#include <QElapsedTimer>
#include <QFile>
#include <QTemporaryDir>

#include <numbers>
#include <vector>

using namespace kk;
using namespace kk::test;

namespace {

/// Value of source sample @p n of the ramp fixture.
double ramp(int64_t n)
{
    return double(n % 4800) / 4800.0 * 2.0 - 1.0;
}

/// 16-bit PCM quantisation + float rounding.
constexpr double kTolerance = 1.0 / 16384.0;

const QString kRamp = QStringLiteral("ramp");

/// Writes a 48 kHz mono 16-bit WAV of a sine at @p hz, amplitude @p amp, @p seconds long.
bool writeTone(const QString& path, double hz, double amp, int seconds, double sweepHzPerSecond = 0.0)
{
    const quint32 frames = quint32(48000 * seconds);
    QByteArray bytes;
    auto u32 = [&](quint32 v) {
        for (int i = 0; i < 4; ++i)
            bytes.append(char((v >> (8 * i)) & 0xff));
    };
    auto u16 = [&](quint16 v) {
        bytes.append(char(v & 0xff));
        bytes.append(char(v >> 8));
    };
    bytes.append("RIFF");
    u32(36 + frames * 2);
    bytes.append("WAVEfmt ");
    u32(16);
    u16(1); // PCM
    u16(1); // mono
    u32(48000);
    u32(48000 * 2);
    u16(2);
    u16(16);
    bytes.append("data");
    u32(frames * 2);
    for (quint32 n = 0; n < frames; ++n) {
        const double t = double(n) / 48000.0;
        const double v
            = amp * std::sin(2.0 * std::numbers::pi * (hz * t + 0.5 * sweepHzPerSecond * t * t));
        u16(quint16(qint16(std::lround(v * 32767.0))));
    }
    QFile f(path);
    return f.open(QIODevice::WriteOnly) && f.write(bytes) == bytes.size();
}

} // namespace

class TestAudioMixer : public QObject
{
    Q_OBJECT

    QString m_skip;

    std::shared_ptr<MediaPathMap> paths()
    {
        auto map = std::make_shared<MediaPathMap>();
        map->insert(kRamp, fixture("mono_ramp_48k.wav"));
        return map;
    }

    /// Timeline with one ramp clip on A1 at frame @p start (25 fps), source in @p sourceInUs.
    TimelineData oneClip(int64_t start, int64_t duration, int64_t sourceInUs, double gainDb)
    {
        TimelineData tl = emptyTimeline();
        ClipData c = mediaClip(tl, kRamp, start, duration, sourceInUs, 5'000'000);
        c.audio.setBase(keys::VolumeDb, gainDb);
        addClip(tl, TrackType::Audio, 0, c);
        return tl;
    }

private slots:
    void initTestCase()
    {
        if (!ensureFixtures(&m_skip))
            qWarning("%s", qPrintable(m_skip));
    }

    void maths()
    {
        float l = 0, r = 0;
        AudioMixer::panGains(0.0, l, r);
        QVERIFY(std::abs(l - 1.0f) < 1e-6f && std::abs(r - 1.0f) < 1e-6f); // unity at centre
        AudioMixer::panGains(-1.0, l, r);
        QVERIFY(std::abs(l - float(std::numbers::sqrt2)) < 1e-6f && std::abs(r) < 1e-6f);
        for (const double pan : {-0.7, -0.2, 0.3, 0.9}) {
            AudioMixer::panGains(pan, l, r);
            QVERIFY(std::abs(l * l + r * r - 2.0f) < 1e-5f); // constant power
        }
        AudioMixer::panGains(5.0, l, r); // clamped to +1
        QVERIFY(std::abs(l) < 1e-6f);

        QCOMPARE(AudioMixer::dbToGain(0), 1.0f);
        QVERIFY(std::abs(AudioMixer::dbToGain(-6.0206) - 0.5f) < 1e-4f);
        QVERIFY(std::abs(AudioMixer::dbToGain(20) - 10.0f) < 1e-4f);
        QCOMPARE(AudioMixer::dbToGain(-96), 0.0f);
        QCOMPARE(AudioMixer::dbToGain(-200), 0.0f);

        QCOMPARE(AudioMixer::softClip(0.5f), 0.5f);
        QCOMPARE(AudioMixer::softClip(-0.8f), -0.8f);
        QVERIFY(AudioMixer::softClip(10.0f) <= 1.0f && AudioMixer::softClip(1.0f) < 1.0f);
        QVERIFY(AudioMixer::softClip(-10.0f) >= -1.0f);
        QVERIFY(AudioMixer::softClip(1.2f) > AudioMixer::softClip(1.0f)); // monotonic
        const float k = AudioMixer::kClipKnee;
        QVERIFY(std::abs(AudioMixer::softClip(k + 1e-4f) - (k + 1e-4f)) < 1e-6f); // smooth knee
    }

    void sampleAccuracy()
    {
        if (!m_skip.isEmpty())
            QSKIP(qPrintable(m_skip));
        // Clip at frame 10 (sample 19200), source in 0.5 s (24000), −6 dB (stays below the knee).
        const TimelineData tl = oneClip(10, 50, 500'000, -6.0206);
        AudioMixer mixer;
        mixer.setMediaPaths(paths());
        std::vector<float> out(2 * 2000);
        mixer.mix(tl, 19000, 2000, out.data());
        for (int i = 0; i < 2000; ++i) {
            const int64_t s = 19000 + i;
            const double expected = s < 19200 ? 0.0 : 0.5 * ramp(24000 + (s - 19200));
            QVERIFY2(std::abs(out[size_t(2 * i)] - expected) < kTolerance
                    && out[size_t(2 * i)] == out[size_t(2 * i + 1)],
                qPrintable(QStringLiteral("sample %1: %2 vs %3")
                               .arg(s)
                               .arg(out[size_t(2 * i)])
                               .arg(expected)));
        }
        // A random read elsewhere gives the same samples as contiguous playback would.
        mixer.mix(tl, 60000, 512, out.data());
        for (int i = 0; i < 512; ++i)
            QVERIFY(std::abs(out[size_t(2 * i)] - 0.5 * ramp(24000 + (60000 + i - 19200)))
                < kTolerance);
        // Past the clip end (frame 60 = sample 115200): silence.
        mixer.mix(tl, 115200, 256, out.data());
        QVERIFY(std::all_of(out.begin(), out.begin() + 512, [](float v) { return v == 0.0f; }));
        QCOMPARE(mixer.openDecoders(), 1);
    }

    void gainAndPan()
    {
        if (!m_skip.isEmpty())
            QSKIP(qPrintable(m_skip));
        TimelineData tl = oneClip(0, 50, 0, -12.0);
        tl.audioTracks[0].clips[0].audio.setBase(keys::Pan, 0.5);
        AudioMixer mixer;
        mixer.setMediaPaths(paths());
        std::vector<float> out(2 * 256);
        mixer.mix(tl, 1000, 256, out.data());
        float l = 0, r = 0;
        AudioMixer::panGains(0.5, l, r);
        const double g = std::pow(10.0, -12.0 / 20.0);
        for (int i = 0; i < 256; ++i) {
            QVERIFY(std::abs(out[size_t(2 * i)] - g * l * ramp(1000 + i)) < kTolerance);
            QVERIFY(std::abs(out[size_t(2 * i + 1)] - g * r * ramp(1000 + i)) < kTolerance);
        }
    }

    void volumeKeyframes()
    {
        if (!m_skip.isEmpty())
            QSKIP(qPrintable(m_skip));
        TimelineData tl = oneClip(0, 50, 0, 0);
        AnimatedValue& vol = tl.audioTracks[0].clips[0].audio.animated(keys::VolumeDb, 0);
        vol.setKey(0, 0);
        vol.setKey(10, -20);
        AudioMixer mixer;
        mixer.setMediaPaths(paths());
        std::vector<float> out(2 * 64);
        // Local frame 5 (sample 9600) → −10 dB.
        mixer.mix(tl, 9600, 64, out.data());
        const double g = std::pow(10.0, -10.0 / 20.0);
        QVERIFY2(std::abs(out[0] - g * ramp(9600)) < 0.002,
            qPrintable(QStringLiteral("%1 vs %2").arg(out[0]).arg(g * ramp(9600))));
        // Between frames the dB value is interpolated (no steps at frame boundaries).
        mixer.mix(tl, 9600 + 960, 64, out.data()); // local frame 5.5 → −11 dB
        QVERIFY(std::abs(out[0] - std::pow(10.0, -11.0 / 20.0) * ramp(10560)) < 0.002);
    }

    // Spec 15.11: audio follows the same curve as playback of video parameters: eased
    // segments are evaluated between frames, static (hold) keys step exactly at the next key.
    void spec15_11_volumeCurvesExact()
    {
        if (!m_skip.isEmpty())
            QSKIP(qPrintable(m_skip));
        TimelineData tl = oneClip(0, 50, 0, 0);
        AnimatedValue& vol = tl.audioTracks[0].clips[0].audio.animated(keys::VolumeDb, 0);
        vol.setKey(0, 0, Interp::EaseInOut);
        vol.setKey(10, -20, Interp::EaseInOut);
        vol.setKey(20, -6, Interp::Hold);
        vol.setKey(30, 0);
        AudioMixer mixer;
        mixer.setMediaPaths(paths());
        std::vector<float> out(2 * 64);
        // Local frame 2.5 (sample 4800): smoothstep(0.25) of -20 dB = -3.125 dB.
        mixer.mix(tl, 4800, 64, out.data());
        QVERIFY(std::abs(out[0] - std::pow(10.0, -3.125 / 20.0) * ramp(4800)) < 0.002);
        // Frame 29.5: still the held -6 dB (no ramp into the next key).
        mixer.mix(tl, 29 * 1920 + 960, 64, out.data());
        QVERIFY(std::abs(out[0] - std::pow(10.0, -6.0 / 20.0) * ramp(29 * 1920 + 960)) < 0.002);
    }

    void muteAndSolo()
    {
        if (!m_skip.isEmpty())
            QSKIP(qPrintable(m_skip));
        TimelineData tl = oneClip(0, 50, 0, -12);
        ClipData copy = tl.audioTracks[0].clips[0];
        copy.id = tl.allocateId();
        addClip(tl, TrackType::Audio, 1, copy);
        AudioMixer mixer;
        mixer.setMediaPaths(paths());
        std::vector<float> out(2 * 64);
        const double g = std::pow(10.0, -12.0 / 20.0);
        auto first = [&] {
            mixer.mix(tl, 3000, 64, out.data());
            return out[0];
        };
        QVERIFY(std::abs(first() - 2 * g * ramp(3000)) < kTolerance);
        tl.audioTracks[1].muted = true;
        QVERIFY(std::abs(first() - g * ramp(3000)) < kTolerance);
        tl.audioTracks[1].muted = false;
        tl.audioTracks[1].solo = true;
        QVERIFY(std::abs(first() - g * ramp(3000)) < kTolerance);
        tl.audioTracks[0].solo = true;
        QVERIFY(std::abs(first() - 2 * g * ramp(3000)) < kTolerance);
        tl.audioTracks[0].clips[0].enabled = false;
        QVERIFY(std::abs(first() - g * ramp(3000)) < kTolerance);
    }

    void speed()
    {
        if (!m_skip.isEmpty())
            QSKIP(qPrintable(m_skip));
        TimelineData tl = oneClip(0, 50, 0, -12);
        tl.audioTracks[0].clips[0].speed = 2.0;
        tl.audioTracks[0].clips[0].pitchCorrection = false; // resampled: pitch follows speed
        AudioMixer mixer;
        mixer.setMediaPaths(paths());
        std::vector<float> out(2 * 100);
        mixer.mix(tl, 100, 100, out.data());
        const double g = std::pow(10.0, -12.0 / 20.0);
        for (int i = 0; i < 100; ++i) // 2× speed: timeline sample s plays source sample 2s
            QVERIFY(std::abs(out[size_t(2 * i)] - g * ramp(2 * (100 + i))) < kTolerance);
    }

    void freezeIsMuted()
    {
        if (!m_skip.isEmpty())
            QSKIP(qPrintable(m_skip));
        for (const double speed : {0.0}) {
            TimelineData tl = oneClip(0, 50, 1'000'000, 0.0);
            tl.audioTracks[0].clips[0].speed = speed;
            AudioMixer mixer;
            mixer.setMediaPaths(paths());
            std::vector<float> out(2 * 2000);
            mixer.mix(tl, 1000, 2000, out.data());
            for (float v : out)
                QCOMPARE(v, 0.0f);
        }
    }

    /// The rising sweep of reversedSweep(): 200 Hz + 300 Hz/s, amplitude 0.5, 6 s.
    static double sweep(double sample)
    {
        const double t = sample / 48000.0;
        return 0.5 * std::sin(2.0 * std::numbers::pi * (200.0 * t + 0.5 * 300.0 * t * t));
    }

    /// #59 (spec 252.1): a clip at a negative speed plays the source backwards. -100 % without
    /// pitch correction is the exact time reversal; so is the pitch-corrected one (100 % speed
    /// needs no stretching); in playback sized chunks, no clicks at the chunk borders.
    void reversedAudioPlaysBackwards()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QVERIFY(writeTone(dir.filePath(QStringLiteral("s.wav")), 200.0, 0.5, 6, 300.0));
        auto map = std::make_shared<MediaPathMap>();
        map->insert(QStringLiteral("sweep"), dir.filePath(QStringLiteral("s.wav")));
        for (const bool pitch : {false, true}) {
            TimelineData tl = emptyTimeline();
            // 2 s of the file, shown backwards from 4 s.
            ClipData c = mediaClip(tl, QStringLiteral("sweep"), 5, 50, 4'000'000, 6'000'000);
            c.speed = -1.0;
            c.pitchCorrection = pitch;
            addClip(tl, TrackType::Audio, 0, c);
            AudioMixer mixer;
            mixer.setMediaPaths(map);
            const int64_t off = 5 * 1920, total = 50 * 1920;
            std::vector<float> all(size_t(off + total + 4096) * 2, 0.0f);
            for (int64_t pos = off; pos < off + total; pos += 1024)
                mixer.mix(tl, pos, int(std::min<int64_t>(1024, off + total - pos)),
                    all.data() + size_t(pos) * 2);
            double worst = 0.0, energy = 0.0;
            float step = 0.0f;
            for (int64_t i = 2048; i < total - 2048; ++i) {
                const double expect = sweep(192000.0 - double(i));
                worst = std::max(worst, std::abs(double(all[size_t(off + i) * 2]) - expect));
                energy += expect * expect;
                step = std::max(step, std::abs(all[size_t(off + i) * 2] - all[size_t(off + i - 1) * 2]));
            }
            QVERIFY2(worst < 0.01, qPrintable(QStringLiteral("pitch %1: max deviation from the reversed sweep %2").arg(pitch).arg(worst)));
            QVERIFY(energy > 1000.0); // the reference itself is not silent
            QVERIFY2(step < 0.12f, qPrintable(QStringLiteral("pitch %1: click %2").arg(pitch).arg(step)));
            // Reversed: the sweep falls. Compare the pitch of the first and last 0.25 s.
            auto hz = [&](int64_t from) {
                int crossings = 0;
                for (int64_t i = from + 1; i < from + 12000; ++i)
                    crossings += all[size_t(off + i - 1) * 2] < 0.0f && all[size_t(off + i) * 2] >= 0.0f;
                return crossings / 0.25;
            };
            QVERIFY(hz(0) > hz(total - 12100) + 100.0);
        }
    }

    /// #59 (spec 252.2): reversed at -50 % and -200 %, resampled and pitch corrected, in
    /// playback sized chunks: sound all the way, no clicks, the length is source / speed, and
    /// the resampled one is the sweep read backwards at that speed.
    void reversedAtOtherSpeeds()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QVERIFY(writeTone(dir.filePath(QStringLiteral("s.wav")), 200.0, 0.5, 6, 300.0));
        auto map = std::make_shared<MediaPathMap>();
        map->insert(QStringLiteral("sweep"), dir.filePath(QStringLiteral("s.wav")));
        for (const double speed : {-0.5, -2.0}) {
            for (const bool pitch : {false, true}) {
                const QString what = QStringLiteral("speed %1 pitch %2: ").arg(speed).arg(pitch);
                TimelineData tl = emptyTimeline();
                const int64_t frames = std::llround(75.0 / std::abs(speed)); // 3 s of source
                ClipData c = mediaClip(tl, QStringLiteral("sweep"), 5, frames, 4'500'000, 6'000'000);
                c.speed = speed;
                c.pitchCorrection = pitch;
                addClip(tl, TrackType::Audio, 0, c);
                AudioMixer mixer;
                mixer.setMediaPaths(map);
                const int64_t off = 5 * 1920, total = frames * 1920;
                std::vector<float> all(size_t(off + total + 4096) * 2, 0.0f);
                for (int64_t pos = off; pos < off + total + 2048; pos += 1024)
                    mixer.mix(tl, pos, 1024, all.data() + size_t(pos) * 2);
                const int64_t lo = 4096, hi = total - 4096;
                for (int64_t w = lo; w + 2400 <= hi; w += 2400) {
                    double e = 0.0;
                    for (int64_t i = w; i < w + 2400; ++i)
                        e += double(all[size_t(off + i) * 2]) * all[size_t(off + i) * 2];
                    QVERIFY2(std::sqrt(e / 2400.0) > 0.15, qPrintable(what + "silent gap at " + QString::number(w)));
                }
                float step = 0.0f;
                for (int64_t i = lo + 1; i < hi; ++i)
                    step = std::max(step, std::abs(all[size_t(off + i) * 2] - all[size_t(off + i - 1) * 2]));
                // Steepest step of the source itself at its top (2.4 kHz at 48 kHz): 0.16; at
                // -200 % the resampled one is twice as steep.
                QVERIFY2(step < (pitch ? 0.2f : 0.4f), qPrintable(what + "click " + QString::number(step)));
                for (int64_t i = off + total + 2048; i < off + total + 4096; ++i)
                    QCOMPARE(all[size_t(i) * 2], 0.0f);
                if (!pitch) { // the exact resampling: output i = source (4.5 s - i * |speed|)
                    double worst = 0.0;
                    for (int64_t i = lo; i < hi; ++i)
                        worst = std::max(worst, std::abs(double(all[size_t(off + i) * 2])
                                - sweep(216000.0 + double(i) * speed)));
                    QVERIFY2(worst < 0.02, qPrintable(what + "deviation " + QString::number(worst)));
                } else { // the sweep read backwards keeps its pitch: starts high, ends low
                    auto hz = [&](int64_t from) {
                        int crossings = 0;
                        for (int64_t i = from + 1; i < from + 12000; ++i)
                            crossings += all[size_t(off + i - 1) * 2] < 0.0f
                                && all[size_t(off + i) * 2] >= 0.0f;
                        return crossings / 0.25;
                    };
                    QVERIFY2(hz(lo) > hz(hi - 12100) + 100.0, qPrintable(what + "pitch does not fall"));
                }
            }
        }
    }

    /// #59: reversed audio is silent only where the speed is about zero (a freeze part of a
    /// curve); the part after a bounce plays.
    void reversedPartOfACurve()
    {
        TimelineData tl = oneClip(0, 50, 2'000'000, 0.0);
        ClipData& c = tl.audioTracks[0].clips[0];
        c.pitchCorrection = false;
        AnimatedValue& r = c.retime.animated(keys::RetimeFrame, 0.0);
        r.setKey(0, 0.0, Interp::Linear);
        r.setKey(25, 25.0, Interp::Linear); // 100 % forward, then
        r.setKey(50, 0.0, Interp::Linear); // reversed back to the start
        AudioMixer mixer;
        mixer.setMediaPaths(paths());
        std::vector<float> out(2 * 1024);
        mixer.mix(tl, 60000, 1024, out.data()); // inside the reversed half (bounce at 48000)
        double e = 0.0;
        for (int i = 0; i < 1024; ++i)
            e += double(out[size_t(2 * i)]) * out[size_t(2 * i)];
        QVERIFY(e / 1024.0 > 0.05);
        // Time reversal about the bounce at 1 s: sample 48000 + j plays what 48000 - j played (out[i] is j = 12000 + i).
        std::vector<float> fwd(2 * 1024);
        mixer.mix(tl, 36000 - 1023, 1024, fwd.data());
        for (int i = 100; i < 900; ++i)
            QVERIFY(std::abs(out[size_t(2 * i)] - fwd[size_t(2 * (1023 - i))]) < 0.01);
    }

    void pitchCorrectedClipKeepsLength()
    {
        if (!m_skip.isEmpty())
            QSKIP(qPrintable(m_skip));
        // 50 % with pitch correction: sound for the whole (doubled) clip, silence after it.
        TimelineData tl = oneClip(0, 50, 0, 0.0);
        tl.audioTracks[0].clips[0].speed = 0.5;
        AudioMixer mixer;
        mixer.setMediaPaths(paths());
        std::vector<float> out(2 * 48000);
        mixer.mix(tl, 0, 48000, out.data()); // the clip is 2 s = 96000 samples at 25 fps
        double energy = 0.0;
        for (int i = 2000; i < 48000; ++i)
            energy += double(out[size_t(2 * i)]) * out[size_t(2 * i)];
        QVERIFY(energy / 46000.0 > 0.1); // the ramp fixture's RMS is ~0.58
        mixer.mix(tl, 96000 + 2048, 1024, out.data());
        for (int i = 0; i < 2048; ++i)
            QCOMPARE(out[size_t(i)], 0.0f);
    }

    void pitchCorrectedSpeedIsClean()
    {
        // #49: a 440 Hz tone at 50 %, 150 % and 200 % with pitch correction, mixed in playback
        // sized chunks: no silent gaps, no clicks, the pitch stays and the length is source / speed.
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QVERIFY(writeTone(dir.filePath(QStringLiteral("t.wav")), 440.0, 0.5, 6));
        auto map = std::make_shared<MediaPathMap>();
        map->insert(QStringLiteral("tone"), dir.filePath(QStringLiteral("t.wav")));
        for (const double speed : {0.5, 1.5, 2.0}) {
            const QString what = QStringLiteral("speed %1: ").arg(speed);
            TimelineData tl = emptyTimeline();
            const int64_t frames = std::llround(100.0 / speed); // 4 s of source
            ClipData c = mediaClip(tl, QStringLiteral("tone"), 3, frames, 1'000'000, 6'000'000);
            c.speed = speed;
            c.pitchCorrection = true;
            addClip(tl, TrackType::Audio, 0, c);
            AudioMixer mixer;
            mixer.setMediaPaths(map);
            const int64_t total = frames * 1920;
            const int64_t off = 3 * 1920; // the clip starts off the 512-sample grain grid
            std::vector<float> all(size_t(total + off + 4096) * 2, 0.0f);
            for (int64_t pos = off; pos < off + total + 2048; pos += 1024)
                mixer.mix(tl, pos, 1024, all.data() + size_t(pos) * 2);
            const int64_t lo = off + 4096, hi = off + total - 4096;
            // Sound all the way: every 50 ms window carries the tone's level (RMS 0.35).
            for (int64_t w = lo; w + 2400 <= hi; w += 2400) {
                double e = 0.0;
                for (int64_t i = w; i < w + 2400; ++i)
                    e += double(all[size_t(i) * 2]) * all[size_t(i) * 2];
                QVERIFY2(std::sqrt(e / 2400.0) > 0.15, qPrintable(what + "silent gap at " + QString::number(w)));
            }
            // No clicks: the tone's own steepest step is 0.029.
            float worst = 0.0f;
            int64_t worstAt = 0;
            for (int64_t i = lo + 1; i < hi; ++i) {
                const float d = std::abs(all[size_t(i) * 2] - all[size_t(i - 1) * 2]);
                if (d > worst) {
                    worst = d;
                    worstAt = i;
                }
            }
            QVERIFY2(worst < 0.1f, qPrintable(what + "click " + QString::number(worst) + " at "
                + QString::number(worstAt)));
            // Pitch: rising zero crossings per second.
            int crossings = 0;
            for (int64_t i = lo + 1; i < hi; ++i)
                crossings += all[size_t(i - 1) * 2] < 0.0f && all[size_t(i) * 2] >= 0.0f;
            const double hz = crossings / (double(hi - lo) / 48000.0);
            QVERIFY2(std::abs(hz - 440.0) < 22.0, qPrintable(what + "pitch " + QString::number(hz)));
            // Length: sound until the clip's end, silence after.
            double tail = 0.0;
            for (int64_t i = off + total - 4096; i < off + total - 256; ++i)
                tail += double(all[size_t(i) * 2]) * all[size_t(i) * 2];
            QVERIFY2(std::sqrt(tail / 3840.0) > 0.2, qPrintable(what + "the clip's end is cut off"));
            for (int64_t i = off + total + 2048; i < off + total + 4096; ++i)
                QCOMPARE(all[size_t(i) * 2], 0.0f);
        }
    }

    void crossfadeUnderLinkedVideoTransition()
    {
        if (!m_skip.isEmpty())
            QSKIP(qPrintable(m_skip));
        // V1: A [0, 50) | B [50, 100) with a 10-frame dissolve on B (window [45, 55)).
        // A1: the linked audio clips, B's source starting at 2 s.
        TimelineData tl = emptyTimeline();
        ClipData va = solidClip(tl, Qt::red, 0, 50);
        ClipData vb = solidClip(tl, Qt::blue, 50, 50);
        va.linkGroup = 101;
        vb.linkGroup = 102;
        vb.transitionIn = TransitionData {QStringLiteral("cross_dissolve"), 10, {}};
        addClip(tl, TrackType::Video, 0, va);
        addClip(tl, TrackType::Video, 0, vb);
        ClipData aa = mediaClip(tl, kRamp, 0, 50, 0, 5'000'000);
        ClipData ab = mediaClip(tl, kRamp, 50, 50, 2'000'000, 5'000'000);
        aa.linkGroup = 101;
        ab.linkGroup = 102;
        aa.audio.setBase(keys::VolumeDb, -12);
        ab.audio.setBase(keys::VolumeDb, -12);
        addClip(tl, TrackType::Audio, 0, aa);
        addClip(tl, TrackType::Audio, 0, ab);

        AudioMixer mixer;
        mixer.setMediaPaths(paths());
        const double g = std::pow(10.0, -12.0 / 20.0);
        const int64_t fadeStart = 86400, fadeEnd = 105600, cut = 96000;
        std::vector<float> out(2 * 64);
        auto expected = [&](int64_t s) {
            const double t = double(s - fadeStart) / double(fadeEnd - fadeStart);
            const double gainA = s < fadeStart ? 1.0
                : s < fadeEnd                  ? std::cos(t * std::numbers::pi / 2)
                                               : 0.0;
            const double gainB = s < fadeStart ? 0.0
                : s < fadeEnd                  ? std::sin(t * std::numbers::pi / 2)
                                               : 1.0;
            // A keeps playing into its handle; B starts early (before its source in).
            return g * (gainA * ramp(s) + gainB * ramp(96000 + (s - cut)));
        };
        for (const int64_t s : {int64_t(80000), fadeStart + 100, cut - 500, cut, cut + 3000,
                 fadeEnd - 64, fadeEnd + 10}) {
            mixer.mix(tl, s, 64, out.data());
            // The gain ramps linearly inside 64-sample blocks: allow that deviation.
            QVERIFY2(std::abs(out[0] - expected(s)) < 0.003,
                qPrintable(
                    QStringLiteral("sample %1: %2 vs %3").arg(s).arg(out[0]).arg(expected(s))));
        }
        // At the cut both sides contribute equally (equal power: cos = sin = 0.707).
        mixer.mix(tl, cut, 1, out.data());
        QVERIFY(std::abs(out[0] - g * std::sqrt(0.5) * (ramp(cut) + ramp(96000))) < 0.003);
    }

    void spec13_13_crossfadeTypesBetweenTwoTones()
    {
        // A1: 440 Hz [0, 50) | 660 Hz [50, 100), a 50-frame (2 s) transition on the cut: window
        // [48000, 144000) samples. Unrelated tones add in power, so at the cut the 0 dB
        // (linear) crossfade sits 3 dB below the +3 dB (equal power) one, which keeps the
        // level of either tone alone.
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QVERIFY(writeTone(dir.filePath(QStringLiteral("a.wav")), 440.0, 0.5, 5));
        QVERIFY(writeTone(dir.filePath(QStringLiteral("b.wav")), 660.0, 0.5, 5));
        auto map = std::make_shared<MediaPathMap>();
        map->insert(QStringLiteral("toneA"), dir.filePath(QStringLiteral("a.wav")));
        map->insert(QStringLiteral("toneB"), dir.filePath(QStringLiteral("b.wav")));

        // How the cut is made: the audio clip's own transition type, or (empty) none of its
        // own but a linked video clip with a Cross Dissolve.
        auto rmsAt = [&](const QString& audioType, int64_t centre) {
            TimelineData tl = emptyTimeline();
            ClipData aa = mediaClip(tl, QStringLiteral("toneA"), 0, 50, 0, 5'000'000);
            ClipData ab = mediaClip(tl, QStringLiteral("toneB"), 50, 50, 2'000'000, 5'000'000);
            if (audioType.isEmpty()) {
                ClipData va = solidClip(tl, Qt::red, 0, 50);
                ClipData vb = solidClip(tl, Qt::blue, 50, 50);
                va.linkGroup = aa.linkGroup = 201;
                vb.linkGroup = ab.linkGroup = 202;
                vb.transitionIn = TransitionData {QStringLiteral("cross_dissolve"), 50, {}};
                addClip(tl, TrackType::Video, 0, va);
                addClip(tl, TrackType::Video, 0, vb);
            } else {
                ab.transitionIn = TransitionData {audioType, 50, {}};
            }
            addClip(tl, TrackType::Audio, 0, aa);
            addClip(tl, TrackType::Audio, 0, ab);
            AudioMixer mixer;
            mixer.setMediaPaths(map);
            constexpr int kWindow = 4800; // 0.1 s: the gains barely move inside it
            std::vector<float> out(2 * kWindow);
            mixer.mix(tl, centre - kWindow / 2, kWindow, out.data());
            double sum = 0.0;
            for (int i = 0; i < kWindow; ++i)
                sum += double(out[size_t(2 * i)]) * out[size_t(2 * i)];
            return std::sqrt(sum / kWindow);
        };
        auto db = [](double a, double b) { return 20.0 * std::log10(a / b); };
        const int64_t cut = 96000;
        const double steady = rmsAt(QStringLiteral("audio_crossfade_0db"), 24000); // A alone
        QVERIFY(std::abs(steady - 0.5 / std::sqrt(2.0)) < 0.01);
        const double linear = rmsAt(QStringLiteral("audio_crossfade_0db"), cut);
        const double power = rmsAt(QStringLiteral("audio_crossfade_3db"), cut);
        const double minus3 = rmsAt(QStringLiteral("audio_crossfade_minus3db"), cut);
        const double linked = rmsAt(QString(), cut);
        const double legacy = rmsAt(QStringLiteral("cross_dissolve"), cut);
        qInfo("at the cut: 0 dB %.4f, -3 dB %.4f, +3 dB %.4f, steady %.4f", linear, minus3, power,
            steady);
        QVERIFY2(std::abs(db(power, linear) - 3.01) < 0.2,
            qPrintable(QString::number(db(power, linear))));
        QVERIFY(std::abs(db(power, steady)) < 0.2); // equal power: no dip
        QVERIFY(minus3 > linear && minus3 < power);
        // A linked video transition, or a video id on the audio clip: +3 dB.
        QVERIFY(std::abs(db(linked, power)) < 0.05);
        QVERIFY(std::abs(db(legacy, power)) < 0.05);
    }

    void fadeFromSilenceAtTrackStart()
    {
        if (!m_skip.isEmpty())
            QSKIP(qPrintable(m_skip));
        TimelineData tl = oneClip(0, 50, 0, -12);
        tl.audioTracks[0].clips[0].transitionIn
            = TransitionData {QStringLiteral("cross_dissolve"), 10, {}};
        AudioMixer mixer;
        mixer.setMediaPaths(paths());
        std::vector<float> out(2 * 64);
        const double g = std::pow(10.0, -12.0 / 20.0);
        mixer.mix(tl, 0, 64, out.data());
        QCOMPARE(out[0], 0.0f);
        mixer.mix(tl, 9600, 1, out.data()); // halfway through [0, 19200)
        QVERIFY(std::abs(out[0] - g * std::sin(std::numbers::pi / 4) * ramp(9600)) < 0.002);
    }

    void missingMediaIsSilent()
    {
        TimelineData tl = oneClip(0, 50, 0, 0);
        tl.audioTracks[0].clips[0].mediaId = QStringLiteral("nope");
        AudioMixer mixer;
        mixer.setMediaPaths(paths());
        std::vector<float> out(2 * 64, 1.0f);
        mixer.mix(tl, 0, 64, out.data());
        QVERIFY(std::all_of(out.begin(), out.end(), [](float v) { return v == 0.0f; }));
    }

    void throughput()
    {
        if (!m_skip.isEmpty())
            QSKIP(qPrintable(m_skip));
        // 4 tracks × 1 clip each, 10 s in 1024-frame blocks (typical playback block size).
        TimelineData tl = emptyTimeline();
        tl.audioTracks.resize(4);
        for (int t = 0; t < 4; ++t) {
            tl.audioTracks[size_t(t)].id = tl.allocateId();
            ClipData c = mediaClip(tl, kRamp, 0, 125, 0, 5'000'000);
            c.audio.setBase(keys::VolumeDb, -12);
            c.audio.animated(keys::Pan, 0).setKey(0, -1);
            c.audio.animated(keys::Pan, 0).setKey(100, 1);
            addClip(tl, TrackType::Audio, t, c);
        }
        AudioMixer mixer;
        mixer.setMediaPaths(paths());
        std::vector<float> out(2 * 1024);
        QElapsedTimer timer;
        timer.start();
        int64_t pos = 0;
        while (pos < 5 * 48000) {
            mixer.mix(tl, pos, 1024, out.data());
            pos += 1024;
        }
        const double ms = timer.nsecsElapsed() / 1e6;
        qInfo("mixed 4 tracks x 5 s in %.1f ms (%.0fx real time)", ms, 5000.0 / ms);
        QVERIFY(ms < 5000);
    }
};

QTEST_GUILESS_MAIN(TestAudioMixer)
#include "test_audiomixer.moc"
