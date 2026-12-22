// SPDX-License-Identifier: GPL-3.0-or-later
// 5.1 surround, phase 1 (issue #100): room panner gains, stereo downmix, project save / load of
// the bus format and the track panners, and the 6-channel mix of AudioMixer::mixBus().
#include "core/MixerJson.h"
#include "core/MixerOps.h"
#include "core/Surround.h"
#include "render/AudioMixer.h"

#include <QFile>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QTest>

#include <cmath>
#include <numbers>
#include <vector>

using namespace kk;
using namespace kk::serialization;

namespace {

constexpr double kRate = 48000.0;

double peakOfChannel(const std::vector<float>& s, int channels, int ch, int fromFrame, int toFrame)
{
    double p = 0.0;
    for (int i = fromFrame; i < toFrame; ++i)
        p = std::max(p, double(std::abs(s[size_t(i) * size_t(channels) + size_t(ch)])));
    return p;
}

} // namespace

class TestSurround : public QObject
{
    Q_OBJECT

    QTemporaryDir m_dir;
    std::shared_ptr<MediaPathMap> m_paths = std::make_shared<MediaPathMap>();

    bool writeTone(const QString& name, double seconds, double hz, double amp)
    {
        const int n = int(seconds * kRate);
        std::vector<float> s(size_t(n) * 2);
        for (int i = 0; i < n; ++i)
            s[size_t(i) * 2] = s[size_t(i) * 2 + 1]
                = float(amp * std::sin(2.0 * std::numbers::pi * hz * i / kRate));
        QByteArray h;
        auto u32 = [&h](quint32 v) { h.append(reinterpret_cast<const char*>(&v), 4); };
        auto u16 = [&h](quint16 v) { h.append(reinterpret_cast<const char*>(&v), 2); };
        const quint32 bytes = quint32(s.size() * 4);
        h.append("RIFF");
        u32(36 + bytes);
        h.append("WAVEfmt ");
        u32(16);
        u16(3);
        u16(2);
        u32(48000);
        u32(48000 * 8);
        u16(8);
        u16(32);
        h.append("data");
        u32(bytes);
        QFile f(m_dir.filePath(name));
        return f.open(QIODevice::WriteOnly) && f.write(h) == h.size()
            && f.write(reinterpret_cast<const char*>(s.data()), bytes) == qint64(bytes);
    }

    TimelineData timeline(const SurroundPan& pan, bool mono)
    {
        TimelineData tl
            = makeDefaultTimeline(QStringLiteral("surround"), Rational {25, 1}, 1920, 1080, 1, 1);
        ClipData c;
        c.id = tl.allocateId();
        c.kind = ClipKind::Media;
        c.mediaId = QStringLiteral("tone");
        c.start = 0;
        c.duration = 50;
        c.sourceDurationUs = 2'000'000;
        tl.audioTracks[0].clips.push_back(c);
        tl.audioTracks[0].mix.surround = pan;
        tl.audioTracks[0].mix.mono = mono;
        tl.mixer.format = BusFormat::Surround51;
        return tl;
    }

    std::vector<float> mix6(const TimelineData& tl, int frames)
    {
        AudioMixer mixer;
        mixer.setMediaPaths(m_paths);
        std::vector<float> out(size_t(frames) * 6);
        for (int at = 0; at < frames; at += 512)
            mixer.mixBus(tl, at, std::min(512, frames - at), out.data() + size_t(at) * 6);
        return out;
    }

private slots:
    void initTestCase()
    {
        QVERIFY(m_dir.isValid());
        QVERIFY(writeTone(QStringLiteral("tone.wav"), 2.0, 1000.0, 0.25));
        (*m_paths)[QStringLiteral("tone")] = m_dir.filePath(QStringLiteral("tone.wav"));
    }

    // ---- panner gains ----
    void centreFrontIsCentreOnly()
    {
        float g[6];
        surround::gains(0.0, 1.0, g);
        QCOMPARE(g[kSurC], 1.0f);
        for (int c : {kSurL, kSurR, kSurLfe, kSurLs, kSurRs})
            QVERIFY2(std::abs(g[c]) < 1e-6f, qPrintable(QString::number(c)));
    }
    void hardLeftAndRightFront()
    {
        float g[6];
        surround::gains(-1.0, 1.0, g);
        QCOMPARE(g[kSurL], 1.0f);
        QVERIFY(std::abs(g[kSurC]) < 1e-6f && std::abs(g[kSurR]) < 1e-6f);
        surround::gains(1.0, 1.0, g);
        QVERIFY(std::abs(g[kSurR] - 1.0f) < 1e-6f);
        QVERIFY(std::abs(g[kSurL]) < 1e-6f && std::abs(g[kSurC]) < 1e-6f);
    }
    void rearGoesToSurrounds()
    {
        float g[6];
        surround::gains(0.0, -1.0, g);
        QVERIFY(std::abs(g[kSurLs] - 0.70710678f) < 1e-6f);
        QVERIFY(std::abs(g[kSurRs] - 0.70710678f) < 1e-6f);
        for (int c : {kSurL, kSurR, kSurC})
            QVERIFY(std::abs(g[c]) < 1e-6f);
        surround::gains(-1.0, -1.0, g);
        QVERIFY(std::abs(g[kSurLs] - 1.0f) < 1e-6f && std::abs(g[kSurRs]) < 1e-6f);
    }
    void equalPowerEverywhere()
    {
        for (double x = -1.0; x <= 1.0; x += 0.125) {
            for (double y = -1.0; y <= 1.0; y += 0.125) {
                float g[6];
                surround::gains(x, y, g);
                double sum = 0.0;
                for (float v : g)
                    sum += double(v) * double(v);
                QVERIFY2(std::abs(sum - 1.0) < 1e-5, qPrintable(QStringLiteral("%1 %2").arg(x).arg(y)));
            }
        }
    }
    void stereoSourceKeepsItsImageWhenCentred()
    {
        float l[6], r[6];
        surround::stereoGains(SurroundPan {}, false, l, r);
        QCOMPARE(l[kSurL], 1.0f);
        QVERIFY(std::abs(r[kSurR] - 1.0f) < 1e-6f);
        surround::stereoGains(SurroundPan {}, true, l, r); // mono: both on the centre
        // Each side is halved: the sum has the level of one stereo channel.
        QCOMPARE(l[kSurC], 0.5f);
        QCOMPARE(r[kSurC], 0.5f);
    }

    // ---- downmix ----
    void downmixFollowsItu()
    {
        const float in[6] = {0.5f, 0.25f, 0.5f, 1.0f, 0.5f, 0.25f}; // L R C LFE Ls Rs
        float out[2];
        surround::downmixToStereo(in, out, 1);
        QVERIFY(std::abs(out[0] - (0.5f + 0.70710678f * 0.5f + 0.70710678f * 0.5f)) < 1e-6f);
        QVERIFY(std::abs(out[1] - (0.25f + 0.70710678f * 0.5f + 0.70710678f * 0.25f)) < 1e-6f);
    }

    // ---- project save / load ----
    void formatAndPannersRoundTrip()
    {
        MixerData mixer;
        QVERIFY(mixer.format == BusFormat::Stereo);
        QVERIFY(!mixerToJson(mixer).contains(QStringLiteral("format"))); // old projects stay identical
        mixer.format = BusFormat::Surround51;
        QCOMPARE(mixerFromJson(mixerToJson(mixer)).format, BusFormat::Surround51);
        QCOMPARE(mixerFromJson(QJsonObject {}).format, BusFormat::Stereo);

        TrackMix mix;
        mix.surround = SurroundPan {-0.5, -0.25, 0.75};
        const TrackMix back = trackMixFromJson(trackMixToJson(mix));
        QCOMPARE(back.surround, mix.surround);
        QCOMPARE(trackMixFromJson(QJsonObject {}).surround, SurroundPan {});
        QVERIFY(!trackMixToJson(TrackMix {}).contains(QStringLiteral("surround")));
    }

    // ---- the 6-channel mix ----
    void monoCentreTrackSoundsInC()
    {
        const auto out = mix6(timeline(SurroundPan {0.0, 1.0, 0.0}, true), 48000);
        QVERIFY(peakOfChannel(out, 6, kSurC, 24000, 48000) > 0.2);
        for (int c : {kSurL, kSurR, kSurLfe, kSurLs, kSurRs})
            QVERIFY2(peakOfChannel(out, 6, c, 24000, 48000) < 1e-4, qPrintable(QString::number(c)));
    }
    void hardLeftAndRearAndStereo()
    {
        auto out = mix6(timeline(SurroundPan {-1.0, 1.0, 0.0}, true), 48000);
        QVERIFY(peakOfChannel(out, 6, kSurL, 24000, 48000) > 0.2);
        QVERIFY(peakOfChannel(out, 6, kSurR, 24000, 48000) < 1e-4);
        out = mix6(timeline(SurroundPan {0.0, -1.0, 0.0}, true), 48000);
        QVERIFY(peakOfChannel(out, 6, kSurLs, 24000, 48000) > 0.15);
        QVERIFY(peakOfChannel(out, 6, kSurRs, 24000, 48000) > 0.15);
        QVERIFY(peakOfChannel(out, 6, kSurC, 24000, 48000) < 1e-4);
        out = mix6(timeline(SurroundPan {}, false), 48000); // stereo source, centred
        QVERIFY(peakOfChannel(out, 6, kSurL, 24000, 48000) > 0.2);
        QVERIFY(peakOfChannel(out, 6, kSurR, 24000, 48000) > 0.2);
        QVERIFY(peakOfChannel(out, 6, kSurC, 24000, 48000) < 1e-4);
    }
    void monoTrackHasTheLevelOfItsStereoChannel()
    {
        // Stereo mix of a centred mono track: tone on each side. 5.1: the same level on C.
        TimelineData tl = timeline(SurroundPan {0.0, 1.0, 0.0}, true);
        const auto six = mix6(tl, 48000);
        tl.mixer.format = BusFormat::Stereo;
        AudioMixer mixer;
        mixer.setMediaPaths(m_paths);
        std::vector<float> st(48000 * 2);
        mixer.mix(tl, 0, 48000, st.data());
        const double stereo = peakOfChannel(st, 2, 0, 24000, 48000);
        const double centre = peakOfChannel(six, 6, kSurC, 24000, 48000);
        QVERIFY(stereo > 0.2);
        QVERIFY2(std::abs(centre - stereo) < 0.01, qPrintable(QString::number(centre)));
    }
    void trackOutsideTheOutputBusStaysSilentIn51()
    {
        TimelineData tl = timeline(SurroundPan {0.0, 1.0, 0.0}, true);
        const int aux = mixerops::addBus(tl, false);
        tl.audioTracks[0].mix.buses = {aux}; // not the output bus, nothing feeds it on
        const auto out = mix6(tl, 48000);
        for (int c = 0; c < 6; ++c)
            QVERIFY2(peakOfChannel(out, 6, c, 24000, 48000) < 1e-4, qPrintable(QString::number(c)));
        // Feeding the output bus by a send makes it heard again.
        SendData send;
        send.busId = kMainBusId;
        tl.mixer.buses.back().strip.sends.push_back(send);
        const auto heard = mix6(tl, 48000);
        QVERIFY(peakOfChannel(heard, 6, kSurC, 24000, 48000) > 0.2);
    }
    // The strip of a bus works on all six channels.
    void busFaderAndMuteMoveTheWholeRoom()
    {
        TimelineData tl = timeline(SurroundPan {-0.5, 0.3, 0.0}, true); // in L, C, Ls (and a little Rs)
        const auto full = mix6(tl, 48000);
        mixerops::bus(tl, kMainBusId)->strip.volumeDb = -6.0206;
        const auto half = mix6(tl, 48000);
        mixerops::bus(tl, kMainBusId)->strip.muted = true;
        const auto none = mix6(tl, 48000);
        bool sounded = false;
        for (int c = 0; c < 6; ++c) {
            const double a = peakOfChannel(full, 6, c, 24000, 48000);
            QVERIFY2(std::abs(peakOfChannel(half, 6, c, 24000, 48000) - a * 0.5) < 1e-3, qPrintable(QString::number(c)));
            QVERIFY(peakOfChannel(none, 6, c, 24000, 48000) < 1e-6);
            sounded = sounded || a > 0.1;
        }
        QVERIFY(sounded);
    }
    void busEqReachesEverySpeaker()
    {
        for (const SurroundPan pan : {SurroundPan {-1.0, 1.0, 0.0}, SurroundPan {0.0, 1.0, 0.0}, SurroundPan {1.0, -1.0, 0.0}}) {
            TimelineData tl = timeline(pan, true); // a 1 kHz tone
            const auto flat = mix6(tl, 48000);
            EqSettings& eq = mixerops::bus(tl, kMainBusId)->strip.eq;
            eq.enabled = true;
            eq.bands[3].enabled = true;
            eq.bands[3].frequencyHz = 1000.0;
            eq.bands[3].gainDb = -12.0;
            eq.bands[3].q = 1.0;
            const auto cut = mix6(tl, 48000);
            for (int c = 0; c < 6; ++c) {
                const double before = peakOfChannel(flat, 6, c, 24000, 48000);
                if (before > 0.05)
                    QVERIFY2(peakOfChannel(cut, 6, c, 24000, 48000) < before * 0.4, qPrintable(QString::number(c)));
            }
        }
    }
    // One gain for the room: a loud speaker must not pull the quiet ones out of place.
    void busLimiterKeepsTheImage()
    {
        TimelineData tl = timeline(SurroundPan {-0.5, 0.3, 0.0}, true);
        const auto before = mix6(tl, 48000);
        DynamicsSettings& d = mixerops::bus(tl, kMainBusId)->strip.dynamics;
        d.limiterEnabled = true;
        d.limiterCeilingDb = -20.0;
        const auto after = mix6(tl, 48000);
        double ratio = 0.0;
        for (int c = 0; c < 6; ++c) {
            const double a = peakOfChannel(before, 6, c, 24000, 48000), b = peakOfChannel(after, 6, c, 24000, 48000);
            QVERIFY(b <= 0.1 + 1e-3); // -20 dB
            if (a < 0.02)
                continue;
            if (ratio == 0.0)
                ratio = b / a;
            QVERIFY2(std::abs(b / a - ratio) < 0.01, qPrintable(QStringLiteral("%1: %2 and %3").arg(c).arg(b / a).arg(ratio)));
        }
        QVERIFY(ratio > 0.0 && ratio < 0.9);
    }
    void sendsKeepThePlaceInTheRoom()
    {
        TimelineData tl = timeline(SurroundPan {-1.0, -1.0, 0.0}, true); // rear left
        const int aux = mixerops::addBus(tl, false);
        for (const bool pre : {false, true}) {
            TimelineData t = tl;
            SendData send;
            send.busId = aux;
            send.preFader = pre;
            send.levelDb = -6.0206;
            t.audioTracks[0].mix.strip.sends.push_back(send);
            t.mixer.outputBus = aux; // hear only the send
            const auto out = mix6(t, 48000);
            const double rear = peakOfChannel(out, 6, kSurLs, 24000, 48000);
            const double direct = peakOfChannel(mix6(tl, 48000), 6, kSurLs, 24000, 48000);
            QVERIFY2(std::abs(rear - direct * 0.5) < 5e-3, qPrintable(QStringLiteral("%1 of %2").arg(rear).arg(direct)));
            QVERIFY(peakOfChannel(out, 6, kSurL, 24000, 48000) < 1e-3);
        }
    }
    // The same samples in any block size (playback, export and tests use different ones).
    void busStripsDoNotDependOnTheBlockSize()
    {
        TimelineData tl = timeline(SurroundPan {-0.3, 0.2, 0.3}, true);
        ChannelStrip& strip = mixerops::bus(tl, kMainBusId)->strip;
        strip.volumeDb = -3.0;
        strip.dynamics.compressorEnabled = true;
        strip.dynamics.thresholdDb = -30.0;
        const auto whole = mix6(tl, 48000);
        AudioMixer mixer;
        mixer.setMediaPaths(m_paths);
        std::vector<float> parts(48000 * 6);
        for (int at = 0; at < 48000; at += 960)
            mixer.mixBus(tl, at, 960, parts.data() + size_t(at) * 6);
        for (size_t i = 0; i < parts.size(); ++i)
            QVERIFY2(std::abs(parts[i] - whole[i]) < 2e-3, qPrintable(QString::number(i)));
    }
    void lfeSendFollowsTheSend()
    {
        // A 1 kHz tone is far above the 120 Hz LFE low-pass: only a trace gets through.
        const auto out = mix6(timeline(SurroundPan {0.0, 1.0, 1.0}, true), 48000);
        QVERIFY(peakOfChannel(out, 6, kSurLfe, 24000, 48000) < 0.02);
    }
    void stereoMixOfSurroundTimelineIsTheDownmix()
    {
        const TimelineData tl = timeline(SurroundPan {0.0, 1.0, 0.0}, true);
        AudioMixer mixer;
        mixer.setMediaPaths(m_paths);
        std::vector<float> st(48000 * 2), six(48000 * 6);
        mixer.mix(tl, 0, 48000, st.data());
        AudioMixer mixer2;
        mixer2.setMediaPaths(m_paths);
        mixer2.mixBus(tl, 0, 48000, six.data());
        // Centre at -3 dB in both sides, same peak as the downmix of the 5.1 mix.
        QVERIFY(std::abs(peakOfChannel(st, 2, 0, 24000, 48000)
                    - 0.70710678 * peakOfChannel(six, 6, kSurC, 24000, 48000))
            < 2e-3);
    }
    void stereoTimelineStaysStereo()
    {
        TimelineData tl = timeline(SurroundPan {}, true);
        tl.mixer.format = BusFormat::Stereo;
        AudioMixer mixer;
        mixer.setMediaPaths(m_paths);
        std::vector<float> st(48000 * 2);
        mixer.mix(tl, 0, 48000, st.data());
        QVERIFY(peakOfChannel(st, 2, 0, 24000, 48000) > 0.2);
        QVERIFY(peakOfChannel(st, 2, 1, 24000, 48000) > 0.2);
    }
};

QTEST_MAIN(TestSurround)
#include "test_surround.moc"
