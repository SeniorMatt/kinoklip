// SPDX-License-Identifier: GPL-3.0-or-later
// 7.1 and mono main buses (issue #100): panner power, the eight channels of the mix, downmix,
// meters, bus strips, mono level, loudness weights and project save / load.
#include "core/MixerJson.h"
#include "core/MixerOps.h"
#include "core/Surround.h"
#include "render/AudioMixer.h"
#include "render/LoudnessMeter.h"
#include "render/MixLevels.h"

#include <QFile>
#include <QTemporaryDir>
#include <QTest>

#include <cmath>
#include <numbers>
#include <vector>

using namespace kk;
using namespace kk::serialization;

namespace {

double peakOf(const std::vector<float>& s, int channels, int ch)
{
    double p = 0.0;
    for (size_t i = 24000; i < 48000; ++i)
        p = std::max(p, double(std::abs(s[i * size_t(channels) + size_t(ch)])));
    return p;
}

} // namespace

class TestSurround71 : public QObject
{
    Q_OBJECT

    QTemporaryDir m_dir;
    std::shared_ptr<MediaPathMap> m_paths = std::make_shared<MediaPathMap>();

    TimelineData timeline(const SurroundPan& pan, bool mono, BusFormat format)
    {
        TimelineData tl
            = makeDefaultTimeline(QStringLiteral("seven"), Rational {25, 1}, 1920, 1080, 1, 1);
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
        tl.mixer.format = format;
        return tl;
    }

    std::vector<float> bus(const TimelineData& tl, MixLevels* levels = nullptr)
    {
        AudioMixer mixer;
        mixer.setMediaPaths(m_paths);
        mixer.setLevels(levels);
        std::vector<float> out(size_t(48000) * size_t(busChannels(tl.mixer.format)));
        mixer.mixBus(tl, 0, 48000, out.data());
        return out;
    }

    std::vector<float> stereo(const TimelineData& tl)
    {
        AudioMixer mixer;
        mixer.setMediaPaths(m_paths);
        std::vector<float> out(48000 * 2);
        mixer.mix(tl, 0, 48000, out.data());
        return out;
    }

private slots:
    void initTestCase()
    {
        // Left side 1 kHz at 0.25, right side silent.
        std::vector<float> s(48000 * 4, 0.0f);
        for (int i = 0; i < 48000 * 2; ++i)
            s[size_t(i) * 2] = float(0.25 * std::sin(2.0 * std::numbers::pi * 1000.0 * i / 48000.0));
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
        QFile f(m_dir.filePath(QStringLiteral("tone.wav")));
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write(h);
        f.write(reinterpret_cast<const char*>(s.data()), bytes);
        (*m_paths)[QStringLiteral("tone")] = f.fileName();
    }

    void pannerKeepsItsPower()
    {
        float g[k71Channels];
        for (double x = -1.0; x <= 1.0; x += 0.25) {
            for (double y = -1.0; y <= 1.0; y += 0.25) {
                surround::gains71(x, y, g);
                double power = 0.0;
                for (float v : g) {
                    QVERIFY(v >= -1e-6f);
                    power += double(v) * v;
                }
                QVERIFY2(std::abs(power - 1.0) < 1e-5, qPrintable(QStringLiteral("%1 %2").arg(x).arg(y)));
                QCOMPARE(g[kSurLfe], 0.0f);
            }
        }
        // Each speaker's own spot reaches that speaker alone.
        const struct
        {
            double x, y;
            int channel;
        } spots[] = {{-1, 1, kSurL}, {1, 1, kSurR}, {0, 1, kSurC}, {-1, -1, k71Lb}, {1, -1, k71Rb},
            {-1, 0, k71Ls}, {1, 0, k71Rs}};
        for (const auto& spot : spots) {
            surround::gains71(spot.x, spot.y, g);
            for (int c = 0; c < k71Channels; ++c)
                QVERIFY2(std::abs(g[c] - (c == spot.channel ? 1.0f : 0.0f)) < 1e-6f,
                    qPrintable(QStringLiteral("%1 in %2").arg(spot.channel).arg(c)));
        }
    }

    void oneSpeakerPerSpotInTheMix()
    {
        const std::pair<SurroundPan, int> spots[] = {{{-1.0, 0.0, 0.0}, k71Ls},
            {{1.0, -1.0, 0.0}, k71Rb}, {{-1.0, -1.0, 0.0}, k71Lb}, {{0.0, 1.0, 0.0}, kSurC}};
        for (const auto& [pan, speaker] : spots) {
            MixLevels levels;
            const auto out = bus(timeline(pan, true, BusFormat::Surround71), &levels);
            QCOMPARE(levels.surroundChannels, 8);
            for (int c = 0; c < 8; ++c) {
                if (c == speaker) {
                    QVERIFY(peakOf(out, 8, c) > 0.05);
                    QVERIFY(levels.outputSurround[c] > 0.05f);
                } else {
                    QVERIFY2(peakOf(out, 8, c) < 1e-4, qPrintable(QString::number(c)));
                    QVERIFY(levels.outputSurround[c] < 1e-4f);
                }
            }
        }
    }

    void downmixHearsEverySpeaker()
    {
        constexpr float k = 0.70710678f;
        for (int speaker = 0; speaker < 8; ++speaker) {
            float in[8] = {}, out[2] = {};
            in[speaker] = 1.0f;
            surround::downmixToStereo(in, out, 1, 8);
            const bool left = speaker == kSurL || speaker == kSurC || speaker == k71Lb || speaker == k71Ls;
            const bool right = speaker == kSurR || speaker == kSurC || speaker == k71Rb || speaker == k71Rs;
            const float level = speaker == kSurL || speaker == kSurR ? 1.0f : k;
            QCOMPARE(out[0], left ? level : 0.0f);
            QCOMPARE(out[1], right ? level : 0.0f);
        }
        // Playback of a 7.1 timeline is that downmix.
        const TimelineData tl = timeline({-1.0, -1.0, 0.0}, true, BusFormat::Surround71);
        const auto st = stereo(tl);
        QVERIFY(std::abs(peakOf(st, 2, 0) - k * peakOf(bus(tl), 8, k71Lb)) < 1e-3);
        QVERIFY(peakOf(st, 2, 1) < 1e-4);
    }

    void busStripWorksOnAllEight()
    {
        for (const SurroundPan pan : {SurroundPan {-1.0, 0.0, 0.0}, SurroundPan {1.0, -1.0, 0.0}}) {
            TimelineData tl = timeline(pan, true, BusFormat::Surround71);
            const auto flat = bus(tl);
            ChannelStrip& strip = mixerops::bus(tl, kMainBusId)->strip;
            strip.volumeDb = -6.0206;
            strip.eq.enabled = true;
            strip.eq.bands[3].enabled = true;
            strip.eq.bands[3].frequencyHz = 1000.0;
            strip.eq.bands[3].gainDb = -12.0;
            const auto cut = bus(tl);
            for (int c = 0; c < 8; ++c) {
                const double before = peakOf(flat, 8, c);
                if (before > 0.05)
                    QVERIFY2(peakOf(cut, 8, c) < before * 0.2, qPrintable(QString::number(c)));
            }
            DynamicsSettings& d = strip.dynamics;
            d.limiterEnabled = true;
            d.limiterCeilingDb = -30.0;
            strip.eq.enabled = false;
            strip.volumeDb = 0.0;
            const auto limited = bus(tl);
            for (int c = 0; c < 8; ++c)
                QVERIFY(peakOf(limited, 8, c) <= std::pow(10.0, -30.0 / 20.0) + 1e-3);
        }
    }

    void monoKeepsTheLevel()
    {
        // The left side of the file alone, at 0.25: half of it on the one channel of a mono bus.
        TimelineData tl = timeline({}, false, BusFormat::Mono);
        tl.audioTracks[0].mix.strip.pan = -1.0; // ignored in mono
        MixLevels levels;
        const auto one = bus(tl, &levels);
        QVERIFY(std::abs(peakOf(one, 1, 0) - 0.125) < 1e-3);
        QVERIFY(levels.monoOutput);
        const auto st = stereo(tl);
        QVERIFY(std::abs(peakOf(st, 2, 0) - 0.125) < 1e-3);
        QVERIFY(std::abs(peakOf(st, 2, 1) - 0.125) < 1e-3);
        // A mono track (both sides summed to the file's mix) keeps its level in the mono bus.
        TimelineData monoTrack = timeline({}, true, BusFormat::Mono);
        TimelineData wide = timeline({}, true, BusFormat::Stereo);
        QVERIFY(std::abs(peakOf(bus(monoTrack), 1, 0) - peakOf(stereo(wide), 2, 0)) < 1e-4);
    }

    void loudnessWeights()
    {
        std::vector<float> one(48000 * 2);
        for (size_t i = 0; i < one.size(); ++i)
            one[i] = float(0.25 * std::sin(2.0 * std::numbers::pi * 1000.0 * double(i) / 48000.0));
        auto loudness = [&](int channels, int speaker) {
            std::vector<float> s(one.size() * size_t(channels), 0.0f);
            for (size_t i = 0; i < one.size(); ++i)
                s[i * size_t(channels) + size_t(speaker)] = one[i];
            dsp::LoudnessMeter meter;
            meter.process(s.data(), int(one.size()), channels);
            return meter.integrated();
        };
        const double front = loudness(1, 0);
        const double side = 10.0 * std::log10(1.41);
        QVERIFY(std::abs(loudness(2, 1) - front) < 0.01);
        for (int c : {int(kSurL), int(kSurR), int(kSurC), int(k71Lb), int(k71Rb)})
            QVERIFY2(std::abs(loudness(8, c) - front) < 0.01, qPrintable(QString::number(c)));
        for (int c : {int(k71Ls), int(k71Rs)})
            QVERIFY2(std::abs(loudness(8, c) - front - side) < 0.01, qPrintable(QString::number(c)));
        QCOMPARE(loudness(8, kSurLfe), dsp::LoudnessMeter::kSilence);
        QVERIFY(std::abs(loudness(6, kSurLs) - front - side) < 0.01);
    }

    // EBU Tech 3341 case 6: a 1 kHz tone at -28 dBFS front left / right, -24 centre and -30
    // in both surrounds reads -23.0 LUFS (+-0.1) on the five channels of BS.1770.
    void ebuSurroundReference()
    {
        constexpr int kFrames = 48000 * 20;
        const double levels[6] = {-28.0, -28.0, -24.0, -200.0, -30.0, -30.0};
        std::vector<float> x(size_t(kFrames) * 6);
        for (int i = 0; i < kFrames; ++i) {
            const double s = std::sin(2.0 * 3.14159265358979323846 * 1000.0 * i / 48000.0);
            for (int c = 0; c < 6; ++c)
                x[size_t(i) * 6 + size_t(c)] = float(s * std::pow(10.0, levels[c] / 20.0));
        }
        dsp::LoudnessMeter meter;
        meter.process(x.data(), kFrames, 6);
        QVERIFY2(std::abs(meter.integrated() - (-23.0)) < 0.1,
            qPrintable(QString::number(meter.integrated())));
    }

    void formatsAreSaved()
    {
        for (const BusFormat f : {BusFormat::Stereo, BusFormat::Mono, BusFormat::Surround51,
                 BusFormat::Surround71}) {
            MixerData mixer;
            mixer.format = f;
            QCOMPARE(mixerFromJson(mixerToJson(mixer)).format, f);
        }
    }
};

QTEST_MAIN(TestSurround71)
#include "test_surround71.moc"
