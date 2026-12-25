// SPDX-License-Identifier: GPL-3.0-or-later
// Music Remixer (spec 386): beats and bars of a made-up song, the arrangement, the clips.
#include "core/EditOps.h"
#include "core/RemixOps.h"
#include "core/Serialization.h"

#include <QTest>

#include <cmath>
#include <numbers>
#include <vector>

using namespace kk;

namespace {

constexpr double kRate = 48000.0;
constexpr int64_t kBar = 96000; ///< 120 BPM, four beats

/// Sixteen bars in the form A B A B: A plays C F G C, B plays Am Dm E Am; a kick on every
/// beat, louder on the first of the bar.
std::vector<float> song(int beats = 4)
{
    const double chords[2][4][3] = {
        {{261.63, 329.63, 392.0}, {349.23, 440.0, 523.25}, {392.0, 493.88, 587.33},
            {261.63, 329.63, 392.0}},
        {{220.0, 261.63, 329.63}, {293.66, 349.23, 440.0}, {329.63, 415.3, 493.88},
            {220.0, 261.63, 329.63}}};
    const int64_t length = beats * 24000;
    std::vector<float> out(size_t(16 * length) * 2);
    for (int64_t i = 0; i < 16 * length; ++i) {
        const int bar = int(i / length);
        const int beat = int(i % length / 24000);
        const double t = double(i % 24000) / kRate;
        double v = (beat == 0 ? 0.6 : 0.3) * std::exp(-t * 30)
            * std::sin(2 * std::numbers::pi * 60 * t);
        for (double hz : chords[(bar / 4) % 2][bar % 4])
            v += 0.08 * std::exp(-t * 4) * std::sin(2 * std::numbers::pi * hz * double(i) / kRate);
        out[size_t(i) * 2] = out[size_t(i) * 2 + 1] = float(v);
    }
    return out;
}

const remix::Analysis& analysis()
{
    static const remix::Analysis a = [] {
        const std::vector<float> s = song();
        return remix::analyze(s.data(), 16 * kBar);
    }();
    return a;
}

/// A 25 fps timeline with the song on its audio track.
TimelineData timelineWithSong(quint64* clipId)
{
    TimelineData d = makeDefaultTimeline(QStringLiteral("remix"), Rational {25, 1}, 1920, 1080, 1, 1);
    ClipData c;
    c.id = d.allocateId();
    c.kind = ClipKind::Media;
    c.mediaId = QStringLiteral("song");
    c.duration = 800;
    c.sourceDurationUs = 32'000'000;
    d.audioTracks.front().clips.push_back(c);
    *clipId = c.id;
    return d;
}

} // namespace

class TestRemix : public QObject
{
    Q_OBJECT

private slots:
    void findsTempoAndBars()
    {
        const remix::Analysis& a = analysis();
        QVERIFY(a.valid());
        QVERIFY2(std::abs(a.bpm - 120.0) < 0.5, qPrintable(QString::number(a.bpm)));
        QVERIFY(a.bars() >= 15);
        for (int i = 0; i < a.bars(); ++i) { // bar lines on the downbeats, within 25 ms
            const int64_t off = a.barStarts[i] - i * kBar;
            QVERIFY2(std::abs(off) < 1200, qPrintable(QString::number(off)));
        }
        QCOMPARE(a.features.size(), qsizetype(a.bars()) * remix::kFeatures);
        QCOMPARE(a.beatsPerBar, 4);
        QVERIFY2(!a.unsure(), qPrintable(QString::number(a.confidence)));
        QVERIFY(remix::barDistance(a.features, 1, 9) < remix::barDistance(a.features, 1, 5));
        const std::vector<float> silence(size_t(10 * kRate) * 2, 0.0f);
        QVERIFY(!remix::analyze(silence.data(), int64_t(10 * kRate)).valid());
    }

    void findsWaltzTime()
    {
        const std::vector<float> s = song(3);
        const remix::Analysis a = remix::analyze(s.data(), int64_t(s.size() / 2));
        QVERIFY(a.valid());
        QCOMPARE(a.beatsPerBar, 3);
        QVERIFY2(std::abs(a.bpm - 120.0) < 0.5, qPrintable(QString::number(a.bpm)));
        QVERIFY(std::abs(a.barStarts[4] - 4 * 72000) < 1200);
    }

    /// Clicks whose tempo wanders: the bars cannot be trusted and the analysis says so.
    void saysWhenItIsUnsure()
    {
        std::vector<float> s(size_t(48000 * 40) * 2, 0.0f);
        double at = 0.0;
        unsigned seed = 7;
        while (at < 48000 * 40 - 4800) {
            for (int i = 0; i < 4800; ++i) {
                const float v = float(0.5 * std::exp(-i / 800.0) * std::sin(i * 0.06));
                s[(size_t(at) + size_t(i)) * 2] = s[(size_t(at) + size_t(i)) * 2 + 1] = v;
            }
            seed = seed * 1664525u + 1013904223u; // no two gaps alike
            at += 12000.0 + double(seed >> 8) / 16777216.0 * 28000.0;
        }
        const remix::Analysis a = remix::analyze(s.data(), int64_t(s.size() / 2));
        QVERIFY2(!a.valid() || a.unsure(), qPrintable(QString::number(a.confidence)));
    }

    void arrangesBarsThatFit()
    {
        const remix::Analysis& a = analysis();
        const int bars = a.bars();
        const std::vector<int> same = remix::arrange(a.features, bars, bars, 0);
        for (int i = 0; i < bars; ++i)
            QCOMPARE(same[size_t(i)], i);
        for (int count : {8, 24}) {
            const std::vector<int> order = remix::arrange(a.features, bars, count, 0);
            QCOMPARE(int(order.size()), count);
            QCOMPARE(order.front(), 0);
            QCOMPARE(order.back(), bars - 1);
            QCOMPARE(remix::arrange(a.features, bars, count, 0), order);
            for (int i = 1; i < count; ++i) { // a jump goes to a bar that sounds as expected
                const int expected = order[size_t(i - 1)] + 1, got = order[size_t(i)];
                if (got != expected && expected < bars)
                    QVERIFY(remix::barDistance(a.features, expected, got) < 0.3);
            }
        }
    }

    void clipsOfARemix()
    {
        quint64 id = 0;
        TimelineData d = timelineWithSong(&id);
        const TimelineData plain = d;
        QVERIFY(remix::startRemix(d, id, analysis()));
        QCOMPARE(d.audioTracks.front().clips.size(), size_t(1));
        // Longer: whole bars (two seconds = 50 frames) more, several pieces, no holes.
        QVERIFY(remix::arrangeRemix(d, id, 1200, 0));
        const std::vector<ClipData>& clips = d.audioTracks.front().clips;
        QVERIFY(clips.size() > 1);
        int64_t at = 0;
        for (size_t i = 0; i < clips.size(); ++i) {
            QCOMPARE(clips[i].start, at);
            at += clips[i].duration;
            QCOMPARE(clips[i].transitionIn.has_value(), i > 0);
            QVERIFY(clips[i].remix);
        }
        QVERIFY(std::abs(at - 1200) <= 50);
        QCOMPARE(remix::remixClips(d, clips.back().id).size(), qsizetype(clips.size()));
        // Saved and read back.
        for (const ClipData& c : clips)
            QCOMPARE(serialization::clipFromJson(serialization::clipToJson(c)).remix->barsUs,
                c.remix->barsUs);
        const RemixPart read
            = *serialization::clipFromJson(serialization::clipToJson(clips.front())).remix;
        QCOMPARE(remix::arrange(read.features, analysis().bars(), 24, 0),
            remix::arrange(analysis().features, analysis().bars(), 24, 0));
        // The same length gives the same clips; another version may differ but lasts as long.
        const std::vector<ClipData> first = clips;
        QVERIFY(!remix::arrangeRemix(d, id, 1200, 0));
        if (remix::nextVersion(d, id)) {
            const ClipData& last = d.audioTracks.front().clips.back();
            QCOMPARE(last.start + last.duration, at);
        }
        // Not into the next clip.
        ClipData other = plain.audioTracks.front().clips.front();
        other.id = d.allocateId();
        other.start = 1500;
        d.audioTracks.front().clips.push_back(other);
        (void)remix::arrangeRemix(d, id, 5000, 0);
        const ClipData& beforeOther
            = d.audioTracks.front().clips[d.audioTracks.front().clips.size() - 2];
        QVERIFY(beforeOther.start + beforeOther.duration <= 1500);
        QVERIFY(remix::restoreRemix(d, id));
        QCOMPARE(d.audioTracks.front().clips.size(), size_t(2));
        QCOMPARE(d.audioTracks.front().clips.front(), plain.audioTracks.front().clips.front());
    }
};

QTEST_GUILESS_MAIN(TestRemix)
#include "test_remix.moc"
