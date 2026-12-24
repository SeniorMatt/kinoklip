// SPDX-License-Identifier: GPL-3.0-or-later
// Metronome: clicks on the beats, the first of a bar higher, silence between and while off.
#include "playback/Metronome.h"

#include <QTest>

#include <cmath>
#include <vector>

using namespace kk;

class TestMetronome : public QObject
{
    Q_OBJECT
private slots:
    void clicksOnTheBeats()
    {
        Metronome m;
        m.setBpm(120); // a beat every 24000 samples
        m.setBeatsPerBar(4);
        m.setLevel(1.0);
        const auto peak = [&m](int64_t from, int count) {
            float p = 0;
            for (int i = 0; i < count; ++i)
                p = std::max(p, std::abs(m.valueAt(from + i, 48000)));
            return p;
        };
        QVERIFY(peak(0, 100) > 0.8f);
        QVERIFY(peak(24000, 100) > 0.8f);
        QCOMPARE(peak(2000, 21000), 0.0f);
        // 1500 Hz on the bar, 1000 Hz on the other beats.
        QVERIFY(m.valueAt(8, 48000) > m.valueAt(24008, 48000));

        std::vector<float> samples(200, 0.0f);
        m.addTo(samples.data(), 100, 2, 0, 48000);
        QCOMPARE(samples[16], 0.0f); // off
        m.setOn(true);
        m.addTo(samples.data(), 100, 2, 0, 48000);
        QCOMPARE(samples[16], m.valueAt(8, 48000));
        QCOMPARE(samples[17], samples[16]);
    }

    void valuesAreClamped()
    {
        Metronome m;
        m.setBpm(5);
        m.setBeatsPerBar(99);
        m.setLevel(3);
        QCOMPARE(m.bpm(), Metronome::kMinBpm);
        QCOMPARE(m.beatsPerBar(), Metronome::kMaxBeats);
        QCOMPARE(m.level(), 1.0);
    }
};

QTEST_GUILESS_MAIN(TestMetronome)
#include "test_metronome.moc"
