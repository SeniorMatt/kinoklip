// SPDX-License-Identifier: GPL-3.0-or-later
// Tests for the export time estimate (Discord request: the estimate from frames per second alone
// is far off when parts of the timeline are heavy): the estimator with synthetic costs and a
// simulated clock, the smoothing, and the frame costs of a real timeline (a keyed passage costs
// more than a plain one).
#include "core/EffectRegistry.h"
#include "core/EditOps.h"
#include "core/TimelineData.h"
#include "export/ExportEstimate.h"

#include <QTest>

#include <cmath>

using namespace kk;
using namespace kk::exportestimate;

namespace {

/// Drives an estimator through a render whose frame i takes seconds[i]; returns the true time
/// left and the estimates at the frames in @p probes.
struct Run
{
    std::vector<double> truth, shown, raw;
};

Run simulate(std::vector<double> modelCost, const std::vector<double>& seconds,
    const std::vector<int64_t>& probes)
{
    Estimator est(std::move(modelCost));
    Run run;
    double now = 0.0;
    double total = 0.0;
    for (double s : seconds)
        total += s;
    size_t probe = 0;
    for (size_t i = 0; i < seconds.size(); ++i) {
        now += seconds[i];
        est.update(int64_t(i) + 1, now);
        if (probe < probes.size() && int64_t(i) + 1 == probes[probe]) {
            run.truth.push_back(total - now);
            run.shown.push_back(est.etaSeconds());
            run.raw.push_back(est.rawEtaSeconds());
            ++probe;
        }
    }
    return run;
}

} // namespace

class TestExportEstimate : public QObject
{
    Q_OBJECT
private slots:
    // A plain first half and a heavy second half (5x the cost), and the model knows it: the
    // estimate in the plain half already counts the heavy half. Frames per second alone would
    // say 9 s, the truth is 29 s.
    void weighsTheHeavyPartAhead()
    {
        std::vector<double> cost(1000, 1.0), secs(1000, 0.01);
        for (size_t i = 500; i < 1000; ++i) {
            cost[i] = 5.0;
            secs[i] = 0.05;
        }
        const Run r = simulate(cost, secs, {100, 300, 500, 700, 900});
        for (size_t i = 0; i < r.truth.size(); ++i) {
            QVERIFY2(std::abs(r.raw[i] - r.truth[i]) <= 0.1 * r.truth[i] + 0.05,
                qPrintable(QStringLiteral("probe %1: raw %2, truth %3").arg(i).arg(r.raw[i]).arg(r.truth[i])));
        }
        QVERIFY(r.raw[0] > 25.0); // not the 9 s a frames-per-second estimate gives
    }

    // The model knows nothing (every frame 1) but the second half is 5 times slower: once the
    // render is in the slow part the moving average takes over, and a little later the estimate is
    // close.
    void followsTheRecentSpeedWhenTheModelIsWrong()
    {
        std::vector<double> cost(1000, 1.0), secs(1000, 0.01);
        for (size_t i = 500; i < 1000; ++i)
            secs[i] = 0.05;
        const Run r = simulate(cost, secs, {400, 600, 800});
        QVERIFY(r.raw[0] < 0.5 * r.truth[0]); // the surprise is not known before it happens
        QVERIFY2(std::abs(r.raw[1] - r.truth[1]) <= 0.2 * r.truth[1], qPrintable(QStringLiteral("%1 vs %2").arg(r.raw[1]).arg(r.truth[1])));
        QVERIFY(std::abs(r.raw[2] - r.truth[2]) <= 0.1 * r.truth[2] + 0.05);
    }

    // Segments of one kind that ran slower than their cost say keep being expected slower: the
    // first keyed passage teaches the rest. Costs: plain 1, keyed 3, but a keyed frame really
    // takes 8 times a plain one.
    void learnsFromFinishedSegments()
    {
        std::vector<double> cost(1200, 1.0), secs(1200, 0.01);
        // keyed passages at [200, 300) and [900, 1200)
        for (size_t i = 0; i < 1200; ++i) {
            if ((i >= 200 && i < 300) || i >= 900) {
                cost[i] = 3.0;
                secs[i] = 0.08;
            }
        }
        const Run learned = simulate(cost, secs, {500});
        // At 500 the plain frames cost 0.01 and a keyed one 0.08 although the model says 3x: the
        // class rate corrects the second keyed passage (300 frames = 24 s) instead of 9 s.
        QVERIFY2(learned.raw[0] > 0.8 * learned.truth[0],
            qPrintable(QStringLiteral("raw %1 truth %2").arg(learned.raw[0]).arg(learned.truth[0])));
        QVERIFY2(learned.raw[0] < 1.2 * learned.truth[0], qPrintable(QStringLiteral("%1 vs %2").arg(learned.raw[0]).arg(learned.truth[0])));
    }

    // Smoothing: unknown at first, no jump up or down by more than a few percent per frame while
    // the render runs at a steady speed, and exactly 0 at the end.
    void smoothsTheShownValue()
    {
        std::vector<double> cost(600, 1.0);
        Estimator est(cost);
        QCOMPARE(est.etaSeconds(), -1.0);
        double now = 0.0;
        double previous = -1.0;
        for (int i = 1; i <= 600; ++i) {
            // A noisy speed: frame times between 8 and 12 ms.
            now += 0.010 + ((i * 7) % 5 - 2) * 0.001;
            est.update(i, now);
            if (previous >= 0.0 && est.etaSeconds() >= 0.0 && i < 600) {
                QVERIFY2(std::abs(est.etaSeconds() - previous) < 0.1 * (previous + 0.1),
                    qPrintable(QStringLiteral("frame %1: %2 -> %3").arg(i).arg(previous).arg(est.etaSeconds())));
            }
            previous = est.etaSeconds();
        }
        QCOMPARE(est.etaSeconds(), 0.0);
    }

    // A spike (one frame that takes a second) moves the shown value far less than the raw one.
    void aSpikeDoesNotMakeItJump()
    {
        std::vector<double> cost(2000, 1.0);
        Estimator est(cost);
        double now = 0.0;
        for (int i = 1; i <= 500; ++i) {
            now += 0.01;
            est.update(i, now);
        }
        const double before = est.etaSeconds();
        now += 1.0;
        est.update(501, now);
        QVERIFY(est.etaSeconds() - before < 0.3 * (est.rawEtaSeconds() - before) + 0.3);
    }

    void emptyAndTinyRanges()
    {
        Estimator none({});
        none.update(0, 1.0);
        QCOMPARE(none.etaSeconds(), -1.0);
        Estimator one({1.0});
        one.update(1, 0.5);
        QCOMPARE(one.etaSeconds(), 0.0);
    }

    // The costs of a real timeline: a keyed, effect-heavy clip costs more than a plain one, a
    // transition adds its second clip, a disabled clip costs nothing, an empty frame the minimum.
    void frameCostsFollowTheTimeline()
    {
        TimelineData tl = makeDefaultTimeline(QStringLiteral("t"), Rational {25, 1}, 320, 180, 2, 1);
        auto media = [&](int64_t start, int64_t len) {
            ClipData c;
            c.id = tl.allocateId();
            c.kind = ClipKind::Media;
            c.mediaId = QStringLiteral("m");
            c.start = start;
            c.duration = len;
            return c;
        };
        ClipData plain = media(0, 50);
        ClipData keyed = media(50, 50);
        EffectInstance key;
        key.id = tl.allocateId();
        key.type = QStringLiteral("chroma_key");
        keyed.effects.append(key);
        EffectInstance blur = key;
        blur.id = tl.allocateId();
        blur.type = QStringLiteral("gaussian_blur");
        keyed.effects.append(blur);
        ClipData over = media(75, 50);
        tl.videoTracks[0].clips = {plain, keyed};
        tl.videoTracks[1].clips = {over}; // a second layer at [75, 125)
        const std::vector<double> c = frameCosts(tl, 0, 160);
        QCOMPARE(int(c.size()), 160);
        QVERIFY(c[10] > 1.0 && c[10] < 2.0); // one plain layer
        QVERIFY(c[60] > c[10] + 2.5); // a key and a blur on top
        QVERIFY(c[80] > c[60] + 0.5); // two layers
        QVERIFY(std::abs(c[110] - c[10]) < 0.01); // the second layer alone, like the first
        QCOMPARE(c[155], Weights().frame); // nothing: the frame cost only
        tl.videoTracks[0].clips[1].enabled = false;
        QVERIFY(frameCosts(tl, 0, 160)[60] < c[10] + 0.5);
    }
};

QTEST_GUILESS_MAIN(TestExportEstimate)
#include "test_exportestimate.moc"
