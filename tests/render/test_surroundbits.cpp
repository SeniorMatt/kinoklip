// SPDX-License-Identifier: GPL-3.0-or-later
// The stereo and 5.1 mixes must not change when other bus formats are added (issue #100): a busy
// mix (two tracks, EQ, dynamics, pan, sends, a second bus, LFE) is compared with the sums
// recorded before mono and 7.1 existed.
#include "core/MixerOps.h"
#include "render/AudioMixer.h"
#include "render/TruePeakLimiter.h"

#include <QFile>
#include <QTemporaryDir>
#include <QTest>

#include <cmath>
#include <numbers>
#include <vector>

using namespace kk;

class TestSurroundBits : public QObject
{
    Q_OBJECT

    QTemporaryDir m_dir;
    std::shared_ptr<MediaPathMap> m_paths = std::make_shared<MediaPathMap>();

    bool writeTone(const QString& name, double leftHz, double rightHz, double amp)
    {
        const int n = 48000 * 2;
        std::vector<float> s(size_t(n) * 2);
        for (int i = 0; i < n; ++i) {
            s[size_t(i) * 2] = float(amp * std::sin(2.0 * std::numbers::pi * leftHz * i / 48000.0));
            s[size_t(i) * 2 + 1] = float(amp * std::sin(2.0 * std::numbers::pi * rightHz * i / 48000.0));
        }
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
        QFile f(m_dir.filePath(name + QStringLiteral(".wav")));
        (*m_paths)[name] = f.fileName();
        return f.open(QIODevice::WriteOnly) && f.write(h) == h.size()
            && f.write(reinterpret_cast<const char*>(s.data()), bytes) == qint64(bytes);
    }

    TimelineData busy()
    {
        TimelineData tl
            = makeDefaultTimeline(QStringLiteral("bits"), Rational {25, 1}, 1920, 1080, 1, 2);
        for (int t = 0; t < 2; ++t) {
            ClipData c;
            c.id = tl.allocateId();
            c.kind = ClipKind::Media;
            c.mediaId = t == 0 ? QStringLiteral("a") : QStringLiteral("b");
            c.start = 0;
            c.duration = 50;
            c.sourceDurationUs = 2'000'000;
            tl.audioTracks[size_t(t)].clips.push_back(c);
        }
        TrackMix& a = tl.audioTracks[0].mix;
        a.strip.pan = 0.3;
        a.strip.volumeDb = -2.5;
        a.strip.eq.enabled = true;
        a.strip.eq.bands[2].frequencyHz = 800.0;
        a.strip.eq.bands[2].gainDb = 7.0;
        a.strip.dynamics.compressorEnabled = true;
        a.strip.dynamics.thresholdDb = -24.0;
        a.surround = SurroundPan {-0.4, 0.2, 0.6};
        TrackMix& b = tl.audioTracks[1].mix;
        b.mono = true;
        b.surround = SurroundPan {0.7, -0.6, 0.0};
        const int aux = mixerops::addBus(tl, false);
        for (int t = 0; t < 2; ++t) {
            SendData send;
            send.busId = aux;
            send.preFader = t == 1;
            send.levelDb = -7.0;
            send.pan = -0.2;
            tl.audioTracks[size_t(t)].mix.strip.sends.push_back(send);
        }
        ChannelStrip& other = mixerops::bus(tl, aux)->strip;
        other.invertRight = true;
        SendData back;
        back.busId = kMainBusId;
        back.levelDb = -3.0;
        other.sends.push_back(back);
        ChannelStrip& main = mixerops::bus(tl, kMainBusId)->strip;
        main.volumeDb = -1.5;
        main.pan = -0.1;
        main.eq.enabled = true;
        main.eq.bands[4].frequencyHz = 3000.0;
        main.eq.bands[4].gainDb = -5.0;
        main.dynamics.limiterEnabled = true;
        main.dynamics.limiterCeilingDb = -9.0;
        return tl;
    }

    /// The mix in blocks, then through the true-peak limiter; sum of squares per channel and of
    /// the neighbouring products (order and phase).
    template<typename Mix>
    std::vector<double> sums(int channels, Mix&& mix)
    {
        std::vector<float> out(size_t(48000) * size_t(channels));
        for (int at = 0; at < 48000; at += 1000)
            mix(at, 1000, out.data() + size_t(at) * size_t(channels));
        dsp::TruePeakLimiter limiter(-12.0, 2.0, 120.0, 48000.0, channels);
        limiter.process(out.data(), out.data(), 48000);
        std::vector<double> s(size_t(channels) * 2, 0.0);
        for (size_t i = 0; i < out.size(); ++i) {
            s[i % size_t(channels)] += double(out[i]) * out[i];
            if (i >= 7)
                s[size_t(channels) + i % size_t(channels)] += double(out[i]) * out[i - 7];
        }
        return s;
    }

    static void compare(const std::vector<double>& got, const std::vector<double>& recorded)
    {
        QCOMPARE(got.size(), recorded.size());
        for (size_t i = 0; i < got.size(); ++i) {
            QVERIFY2(std::abs(got[i] - recorded[i]) <= 1e-5 * std::max(1.0, std::abs(recorded[i])),
                qPrintable(QStringLiteral("%1: %2, was %3")
                               .arg(i).arg(got[i], 0, 'g', 12).arg(recorded[i], 0, 'g', 12)));
        }
    }

private slots:
    void initTestCase()
    {
        QVERIFY(writeTone(QStringLiteral("a"), 1000.0, 440.0, 0.5));
        QVERIFY(writeTone(QStringLiteral("b"), 3000.0, 3000.0, 0.4));
    }

    void stereoAndFivePointOneAreUnchanged()
    {
        TimelineData tl = busy();
        AudioMixer stereo, six, down;
        stereo.setMediaPaths(m_paths);
        six.setMediaPaths(m_paths);
        down.setMediaPaths(m_paths);
        compare(sums(2, [&](int at, int n, float* out) { stereo.mix(tl, at, n, out); }),
            {1131.04567112, 246.725385419, -0.124438853269, 188.510035391});
        tl.mixer.format = BusFormat::Surround51;
        compare(sums(6, [&](int at, int n, float* out) { six.mixBus(tl, at, n, out); }),
            {180.04020987, 52.555601595, 130.708137476, 0.0753308526611, 232.602146442, 574.892065624, 0.0526759198436, -0.00648240995891, 59.3844625782, -1.73659756879, -1.50521539052, 253.6677945});
        compare(sums(2, [&](int at, int n, float* out) { down.mix(tl, at, n, out); }),
            {578.741823724, 828.977800589, 78.9192834636, 204.719777094});
    }
};

QTEST_MAIN(TestSurroundBits)
#include "test_surroundbits.moc"
