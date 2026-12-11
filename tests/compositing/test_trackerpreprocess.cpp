// SPDX-License-Identifier: GPL-3.0-or-later
// Tests of the tracker pre-processing (spec 269): src/compositing/tracking/Preprocess. A synthetic
// texture moves by known amounts under a lighting ramp and noise; tracking on the pre-processed
// picture must be closer to the truth than tracking on the plain one, the defaults must not change
// a single value, and every channel choice must follow its own channel.
#include "compositing/tracking/PlanarTracker.h"
#include "compositing/tracking/PointTracker.h"
#include "compositing/tracking/Preprocess.h"
#include "core/Animation.h"
#include "core/NodeRegistry.h"

#include <QTest>

#include <cmath>
#include <random>

using namespace kk::tracking;

namespace {

constexpr int kW = 240;
constexpr int kH = 180;
constexpr int kFrames = 12;

struct Wave
{
    double kx, ky, phase, amplitude;
};

/// A smooth fixed texture, exact at any real position (seeds make independent textures).
double texture(int seed, double x, double y)
{
    static std::vector<std::vector<Wave>> sets;
    while (int(sets.size()) <= seed) {
        std::mt19937 rng(unsigned(500 + 31 * sets.size()));
        std::uniform_real_distribution<double> wl(5.0, 24.0), dir(0.0, 2 * M_PI), ph(0.0, 2 * M_PI);
        std::vector<Wave> w;
        for (int i = 0; i < 22; ++i) {
            const double k = 2 * M_PI / wl(rng), a = dir(rng);
            w.push_back({k * std::cos(a), k * std::sin(a), ph(rng), 0.075});
        }
        sets.push_back(w);
    }
    double v = 0.5;
    for (const Wave& w : sets[size_t(seed)])
        v += w.amplitude * std::sin(w.kx * x + w.ky * y + w.phase);
    return v;
}

/// Where the target is at frame @p t (the pattern's centre).
Vec2 truth(int t)
{
    return {120.0 + 1.3 * t, 90.0 - 0.7 * t};
}

/// The scene at frame @p t: the texture shifted by the motion, a lighting ramp (a brightness
/// gradient whose slope and direction change with t, plus a gain change) and noise.
GrayImage frame(int t, double ramp, double noise, int seed = 0)
{
    GrayImage img;
    img.width = kW;
    img.height = kH;
    img.data.resize(size_t(kW) * kH);
    const Vec2 shift {1.3 * t, -0.7 * t};
    std::mt19937 rng(unsigned(9000 + t));
    std::normal_distribution<double> n(0.0, noise > 0 ? noise : 1.0);
    const double angle = 0.35 * t;
    const double gx = std::cos(angle) * ramp, gy = std::sin(angle) * ramp;
    for (int y = 0; y < kH; ++y) {
        for (int x = 0; x < kW; ++x) {
            double v = texture(seed, x - shift.x, y - shift.y);
            v = 0.5 + (v - 0.5) * (1.0 - 0.04 * t); // contrast fades
            v += gx * (x - 120.0) / 30.0 + gy * (y - 90.0) / 30.0; // brightness ramp
            if (noise > 0)
                v += n(rng);
            img.data[size_t(y) * kW + x] = float(std::clamp(v, 0.0, 1.0));
        }
    }
    return img;
}

/// Mean error (px) of tracking the pattern at truth(0) through kFrames, frames pre-processed by
/// @p pre; a lost track counts as the error of staying at the last position.
double trackError(const Preprocess& pre, double ramp, double noise, int* lost = nullptr)
{
    TrackerSettings s;
    s.patternSize = 25;
    s.searchSize = 31;
    s.minCorrelation = 0.2; // keep going; the error is what is measured
    PointTracker tracker(s);
    if (!tracker.reset(preprocessGray(frame(0, ramp, noise), pre), truth(0)))
        return 1e9;
    double sum = 0;
    int bad = 0;
    for (int t = 1; t < kFrames; ++t) {
        const TrackResult r = tracker.track(preprocessGray(frame(t, ramp, noise), pre));
        if (!r.ok)
            ++bad;
        const Vec2 want = truth(t);
        sum += std::hypot(tracker.position().x - want.x, tracker.position().y - want.y);
    }
    if (lost)
        *lost = bad;
    return sum / (kFrames - 1);
}

/// RGB picture whose three channels hold three independent textures moving at three speeds.
QImage colourFrame(int t)
{
    QImage img(kW, kH, QImage::Format_ARGB32_Premultiplied);
    const Vec2 speed[3] = {{1.5, 0.0}, {0.0, 1.2}, {-1.0, -0.8}};
    for (int y = 0; y < kH; ++y) {
        auto* line = reinterpret_cast<QRgb*>(img.scanLine(y));
        for (int x = 0; x < kW; ++x) {
            int c[3];
            for (int k = 0; k < 3; ++k) {
                const double v = texture(1 + k, x - speed[k].x * t, y - speed[k].y * t);
                c[k] = std::clamp(int(std::lround(v * 255.0)), 0, 255);
            }
            line[x] = qRgb(c[0], c[1], c[2]);
        }
    }
    return img;
}

} // namespace

class TestTrackerPreprocess : public QObject
{
    Q_OBJECT
private slots:
    void defaultsLeaveThePictureAlone()
    {
        const Preprocess pre;
        QVERIFY(pre.isDefault());
        const QImage img = colourFrame(3);
        const GrayImage plain = grayFromImage(img);
        const GrayImage same = preprocessedImage(img, pre);
        QCOMPARE(same.width, plain.width);
        QCOMPARE(same.data, plain.data); // identical values, not just close
    }

    void defaultsGiveTheOldTrack()
    {
        // The same job through the old path (the grey picture used directly) and through the
        // pre-processing with the defaults: every position is identical.
        TrackerSettings s;
        s.patternSize = 25;
        s.searchSize = 31;
        PointTracker a(s), b(s);
        QVERIFY(a.reset(frame(0, 0.1, 0.01), truth(0)));
        QVERIFY(b.reset(preprocessGray(frame(0, 0.1, 0.01), Preprocess {}), truth(0)));
        for (int t = 1; t < kFrames; ++t) {
            const GrayImage f = frame(t, 0.1, 0.01);
            const TrackResult ra = a.track(f);
            const TrackResult rb = b.track(preprocessGray(f, Preprocess {}));
            QCOMPARE(ra.ok, rb.ok);
            QCOMPARE(ra.position.x, rb.position.x);
            QCOMPARE(ra.position.y, rb.position.y);
            QCOMPARE(ra.correlation, rb.correlation);
        }
    }

    void defaultsGiveTheOldPlanarTrack()
    {
        const Quad quad {{{80, 50}, {170, 52}, {168, 120}, {82, 118}}};
        PlanarTracker a, b;
        QVERIFY(a.reset(frame(0, 0.1, 0.01), quad));
        QVERIFY(b.reset(preprocessGray(frame(0, 0.1, 0.01), Preprocess {}), quad));
        for (int t = 1; t < 5; ++t) {
            const GrayImage f = frame(t, 0.1, 0.01);
            const PlanarResult ra = a.track(f);
            const PlanarResult rb = b.track(preprocessGray(f, Preprocess {}));
            QCOMPARE(ra.ok, rb.ok);
            for (size_t i = 0; i < 4; ++i) {
                QCOMPARE(ra.corners[i].x, rb.corners[i].x);
                QCOMPARE(ra.corners[i].y, rb.corners[i].y);
            }
        }
    }

    void normalizeBeatsPlainUnderALightingRamp()
    {
        Preprocess norm;
        norm.normalize = true;
        const double plain = trackError({}, 0.9, 0.02);
        const double with = trackError(norm, 0.9, 0.02);
        qInfo("lighting ramp + noise: plain %.3f px, Normalize %.3f px", plain, with);
        QVERIFY2(with < plain, "Normalize must track closer than plain under a lighting ramp");
        QVERIFY(with < 0.5);
    }

    void thresholdBeatsPlainUnderALightingRamp()
    {
        Preprocess bw;
        bw.normalize = true;
        bw.threshold = true;
        bw.thresholdLevel = 0.5;
        bw.blur = 1.0;
        const double plain = trackError({}, 0.9, 0.02);
        const double with = trackError(bw, 0.9, 0.02);
        qInfo("lighting ramp + noise: plain %.3f px, black and white %.3f px", plain, with);
        QVERIFY2(with < plain, "black and white must track closer than plain");
    }

    void blurHelpsAgainstNoise()
    {
        Preprocess blur;
        blur.blur = 1.5;
        const double plain = trackError({}, 0.0, 0.12);
        const double with = trackError(blur, 0.0, 0.12);
        qInfo("noise only: plain %.3f px, Blur %.3f px", plain, with);
        QVERIFY2(with < plain, "blur must track closer than plain in heavy noise");
    }

    void planarNormalizeBeatsPlainUnderARamp()
    {
        const Quad quad {{{80, 50}, {170, 52}, {168, 120}, {82, 118}}};
        auto run = [&](const Preprocess& pre, double ramp = 0.4) {
            PlanarTracker tracker;
            if (!tracker.reset(preprocessGray(frame(0, ramp, 0.02), pre), quad))
                return 1e9;
            double sum = 0;
            for (int t = 1; t < kFrames; ++t) {
                const PlanarResult r = tracker.track(preprocessGray(frame(t, ramp, 0.02), pre));
                const Vec2 d {1.3 * t, -0.7 * t};
                double worst = 0;
                for (size_t i = 0; i < 4; ++i)
                    worst = std::max(worst, std::hypot(r.corners[i].x - (quad[i].x + d.x),
                                                r.corners[i].y - (quad[i].y + d.y)));
                sum += worst;
            }
            return sum / (kFrames - 1);
        };
        Preprocess norm;
        norm.normalize = true;
        const double plain = run({}), with = run(norm);
        qInfo("planar, lighting ramp + noise: plain %.3f px, Normalize %.3f px", plain, with);
        qInfo("planar, without a ramp: %.3f px", run({}, 0.0));
        QVERIFY2(with < plain, "Normalize must track the plane closer under a lighting ramp");
        QVERIFY(with < 0.6);
    }

    void everyChannelFollowsItsOwnMotion()
    {
        const Vec2 speed[3] = {{1.5, 0.0}, {0.0, 1.2}, {-1.0, -0.8}};
        const TrackChannel channels[3] = {TrackChannel::Red, TrackChannel::Green, TrackChannel::Blue};
        for (int k = 0; k < 3; ++k) {
            Preprocess pre;
            pre.channel = channels[k];
            TrackerSettings s;
            s.patternSize = 25;
            s.searchSize = 41;
            PointTracker tracker(s);
            const Vec2 start {120, 90};
            QVERIFY(tracker.reset(preprocessedImage(colourFrame(0), pre), start));
            for (int t = 1; t <= 8; ++t) {
                const TrackResult r = tracker.track(preprocessedImage(colourFrame(t), pre));
                QVERIFY2(r.ok, qPrintable(QStringLiteral("channel %1 lost at %2").arg(k).arg(t)));
                const double err = std::hypot(
                    r.position.x - (start.x + speed[k].x * t), r.position.y - (start.y + speed[k].y * t));
                QVERIFY2(err < 0.3,
                    qPrintable(QStringLiteral("channel %1 frame %2 error %3").arg(k).arg(t).arg(err)));
            }
        }
        // Luma mixes the three textures: following red's motion exactly is not expected.
        Preprocess luma;
        const GrayImage g = preprocessedImage(colourFrame(0), luma);
        const GrayImage r = preprocessedImage(colourFrame(0), Preprocess {TrackChannel::Red});
        QVERIFY(g.data != r.data);
    }

    void levelsThresholdInvertBlurDoWhatTheyName()
    {
        GrayImage g;
        g.width = 4;
        g.height = 1;
        g.data = {0.0f, 0.25f, 0.5f, 1.0f};
        Preprocess inv;
        inv.invert = true;
        const GrayImage i = preprocessGray(g, inv);
        QCOMPARE(i.data, (std::vector<float> {1.0f, 0.75f, 0.5f, 0.0f}));
        Preprocess bw;
        bw.threshold = true;
        bw.thresholdLevel = 0.5;
        QCOMPARE(preprocessGray(g, bw).data, (std::vector<float> {0.0f, 0.0f, 1.0f, 1.0f}));
        Preprocess lv;
        lv.blackPoint = 0.25;
        lv.whitePoint = 0.75;
        const GrayImage l = preprocessGray(g, lv);
        QCOMPARE(l.data, (std::vector<float> {0.0f, 0.0f, 0.5f, 1.0f}));
        Preprocess gm;
        gm.gamma = 2.0; // brightens the mid tones
        QVERIFY(preprocessGray(g, gm).data[2] > 0.5f);
        GrayImage spike;
        spike.width = 9;
        spike.height = 1;
        spike.data = {0, 0, 0, 0, 1, 0, 0, 0, 0};
        Preprocess bl;
        bl.blur = 1.0;
        const GrayImage b = preprocessGray(spike, bl);
        QVERIFY(b.data[4] < 1.0f && b.data[4] > 0.2f && b.data[3] > 0.0f);
    }

    void theNodesHaveThePreprocessSectionWithNeutralDefaults()
    {
        using namespace kk;
        for (const QString& type : {nodetypes::Tracker, nodetypes::PlanarTracker}) {
            const NodeDescriptor* d = NodeRegistry::instance().find(type);
            QVERIFY(d);
            ParamSet params; // a node made from the descriptor's defaults
            int found = 0;
            for (const ParamDescriptor& p : d->params) {
                if (!p.key.startsWith(QLatin1String("pp")))
                    continue;
                ++found;
                QCOMPARE(p.section, QObject::tr("Pre-process"));
                QVERIFY(!p.animatable);
                if (p.type == ParamType::Bool || p.type == ParamType::Choice)
                    params.setStatic(p.key, p.defStatic);
                else
                    params.setBase(p.key, p.def);
            }
            QCOMPARE(found, 10);
            QVERIFY(preprocessFromParams(params).isDefault());
            QVERIFY(preprocessFromParams(ParamSet {}).isDefault()); // an old project: no keys
            params.setStatic(nodekeys::PpChannel, QStringLiteral("blue"));
            params.setStatic(nodekeys::PpNormalize, true);
            params.setBase(nodekeys::PpBlur, 2.0);
            const Preprocess pre = preprocessFromParams(params);
            QCOMPARE(pre.channel, TrackChannel::Blue);
            QVERIFY(pre.normalize);
            QCOMPARE(pre.blur, 2.0);
        }
    }

    void theViewerPictureKeepsAlphaAndSize()
    {
        QImage img(8, 6, QImage::Format_ARGB32_Premultiplied);
        img.fill(qRgba(100, 50, 20, 128));
        Preprocess pre;
        pre.invert = true;
        const QImage out = showPreprocessed(img, pre);
        QCOMPARE(out.size(), img.size());
        QCOMPARE(qAlpha(out.pixel(1, 1)), 128);
        QCOMPARE(showPreprocessed(img, Preprocess {}), img); // default: the picture itself
    }
};

QTEST_GUILESS_MAIN(TestTrackerPreprocess)
#include "test_trackerpreprocess.moc"
