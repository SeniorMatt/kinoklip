// SPDX-License-Identifier: GPL-3.0-or-later
// Temporal Noise Reduction and the Faster / Better mode of Spatial Noise Reduction (spec 228) on
// synthetic noisy footage made with ffmpeg at the start (flat grey with fresh noise every frame,
// and the same with a square that moves 8 px per frame; lossless). GPU cases skip without OpenGL.
#include "RenderTestUtil.h"
#include "core/EffectRegistry.h"
#include "core/Project.h"
#include "core/Timeline.h"
#include "core/VideoEffectKeys.h"
#include "render/Compositor.h"
#include "render/TimeEffects.h"
#include "render/TimelineEval.h"

#include <QProcess>
#include <QTemporaryDir>

#include <cmath>

using namespace kk;
using namespace kk::test;
using namespace kk::render;

namespace {

namespace k = fxkeys;
constexpr int kW = 320, kH = 180;

double stddevOf(const QImage& img, QRect r)
{
    double sum = 0, sq = 0;
    int n = 0;
    for (int y = r.top(); y <= r.bottom(); ++y)
        for (int x = r.left(); x <= r.right(); ++x) {
            const double g = qGray(img.pixel(x, y));
            sum += g;
            sq += g * g;
            ++n;
        }
    const double mean = sum / n;
    return std::sqrt(std::max(0.0, sq / n - mean * mean));
}

double meanOf(const QImage& img, QRect r)
{
    double sum = 0;
    int n = 0;
    for (int y = r.top(); y <= r.bottom(); ++y)
        for (int x = r.left(); x <= r.right(); ++x, ++n)
            sum += qGray(img.pixel(x, y));
    return sum / n;
}

} // namespace

class TestVideoNoise : public QObject
{
    Q_OBJECT
    std::unique_ptr<Compositor> m_gpu;
    QTemporaryDir m_dir;
    QString m_error;

    bool gpuReady() const { return m_gpu && m_gpu->isGpu(); }

    bool makeFootage(const QString& name, const QStringList& inputs, const QString& graph)
    {
        QStringList args {QStringLiteral("-y"), QStringLiteral("-v"), QStringLiteral("error")};
        for (const QString& in : inputs)
            args << QStringLiteral("-f") << QStringLiteral("lavfi") << QStringLiteral("-i") << in;
        args << QStringLiteral("-filter_complex") << graph << QStringLiteral("-map")
             << QStringLiteral("[out]") << QStringLiteral("-frames:v") << QStringLiteral("20")
             << QStringLiteral("-c:v") << QStringLiteral("ffv1") << QStringLiteral("-pix_fmt")
             << QStringLiteral("yuv420p") << m_dir.filePath(name + QStringLiteral(".mkv"));
        QProcess ffmpeg;
        ffmpeg.setProcessChannelMode(QProcess::MergedChannels);
        ffmpeg.start(QStringLiteral("ffmpeg"), args);
        if (!ffmpeg.waitForFinished(120000) || ffmpeg.exitCode() != 0) {
            m_error = name + QStringLiteral(": ") + QString::fromLocal8Bit(ffmpeg.readAll());
            return false;
        }
        return true;
    }

    EffectInstance effect(TimelineData& tl, const char* type,
        std::initializer_list<std::pair<const QString, double>> values = {},
        std::initializer_list<std::pair<const QString, QVariant>> statics = {})
    {
        EffectInstance e
            = EffectRegistry::instance().createEffect(QLatin1String(type), tl.allocateId());
        for (const auto& [key, v] : values)
            e.params.setBase(key, v);
        for (const auto& [key, v] : statics)
            e.params.setStatic(key, v);
        return e;
    }

    QImage frame(const QString& media, const QVector<EffectInstance>& effects, int64_t f)
    {
        TimelineData tl = emptyTimeline(kW, kH);
        ClipData clip = mediaClip(tl, media, 0, 20, 0, 0);
        clip.effects = effects;
        addClip(tl, TrackType::Video, 0, std::move(clip));
        return m_gpu->renderImage(snap(tl), f);
    }

private slots:
    void initTestCase()
    {
        QVERIFY(m_dir.isValid());
        m_gpu = std::make_unique<Compositor>();
        const QString bg = QStringLiteral("color=c=0x808080:s=320x180:r=25");
        const QString square = QStringLiteral("color=c=white:s=40x40:r=25");
        bool ok = makeFootage(
            QStringLiteral("noisy"), {bg}, QStringLiteral("[0]noise=alls=40:allf=t[out]"));
        ok = ok
            && makeFootage(QStringLiteral("noisymotion"), {bg, square},
                QStringLiteral("[0][1]overlay=x='n*8':y=70,noise=alls=40:allf=t[out]"));
        auto map = std::make_shared<MediaPathMap>();
        for (const char* name : {"noisy", "noisymotion"})
            map->insert(
                QLatin1String(name), m_dir.filePath(QLatin1String(name) + QStringLiteral(".mkv")));
        m_gpu->setMediaPaths(map);
        if (!ok)
            qWarning("footage: %s", qPrintable(m_error));
    }
    void cleanupTestCase() { m_gpu.reset(); }

    void footageWasMade() { QVERIFY2(m_error.isEmpty(), qPrintable(m_error)); }

    void temporalEffectIsRegisteredAndReadsTheRightFrames()
    {
        const EffectDescriptor* d
            = EffectRegistry::instance().find(QLatin1String(fxid::TemporalNoiseReduction));
        QVERIFY(d);
        QCOMPARE(d->name, QStringLiteral("Temporal Noise Reduction"));
        QVERIFY(timefx::isTimeEffect(QLatin1String(fxid::TemporalNoiseReduction)));
        TimelineData tl = emptyTimeline(kW, kH);
        EffectInstance e = effect(tl, fxid::TemporalNoiseReduction, {{k::FrameWindow, 1}});
        std::vector<int64_t> frames;
        timefx::framesRead(e.type, e.params, 10, &frames);
        QCOMPARE(frames, (std::vector<int64_t> {9, 11}));
        e.params.setBase(k::FrameWindow, 2);
        frames.clear();
        timefx::framesRead(e.type, e.params, 10, &frames);
        QCOMPARE(frames, (std::vector<int64_t> {9, 11, 8, 12}));
        e.params.setBase(k::Amount, 0);
        frames.clear();
        timefx::framesRead(e.type, e.params, 10, &frames);
        QVERIFY(frames.empty());
        // The spatial effect has the new Mode choice.
        const EffectDescriptor* s
            = EffectRegistry::instance().find(QLatin1String(fxid::NoiseReduction));
        QVERIFY(s);
        bool hasMode = false;
        for (const auto& p : s->params)
            hasMode |= p.key == k::Mode;
        QVERIFY(hasMode);
    }

    void noiseOnAStillPictureIsAveragedOut()
    {
        if (!gpuReady())
            QSKIP("no OpenGL");
        TimelineData tl = emptyTimeline(kW, kH);
        const QRect flat(20, 20, 200, 120);
        const QImage plain = frame(QStringLiteral("noisy"), {}, 8);
        const double before = stddevOf(plain, flat);
        QVERIFY2(before > 8.0, qPrintable(QString::number(before))); // the footage is noisy
        const QImage one = frame(QStringLiteral("noisy"),
            {effect(tl, fxid::TemporalNoiseReduction, {{k::FrameWindow, 1}, {k::Threshold, 60}})},
            8);
        const QImage two = frame(QStringLiteral("noisy"),
            {effect(tl, fxid::TemporalNoiseReduction, {{k::FrameWindow, 2}, {k::Threshold, 60}})},
            8);
        const double s1 = stddevOf(one, flat), s2 = stddevOf(two, flat);
        qInfo("noise std: footage %.1f, 1 frame %.1f, 2 frames %.1f", before, s1, s2);
        QVERIFY2(s1 < before * 0.8, "one frame each side takes noise out");
        QVERIFY2(s2 < s1, "two frames each side take more out");
        QVERIFY(std::abs(meanOf(two, flat) - meanOf(plain, flat)) < 3.0); // the level is kept
    }

    void movingEdgesAreNotSmeared()
    {
        if (!gpuReady())
            QSKIP("no OpenGL");
        TimelineData tl = emptyTimeline(kW, kH);
        // Frame 10: the square is at x = 80..119; frame 9 had it at 72..111, frame 11 at 88..127.
        // The strip x 120..127 is square in frame 11 but background in frame 10; the strip
        // x 72..79 is square in frame 9 but background in frame 10. They must stay background.
        const QImage out = frame(QStringLiteral("noisymotion"),
            {effect(tl, fxid::TemporalNoiseReduction, {{k::FrameWindow, 2}, {k::Threshold, 20}})},
            10);
        const double ahead = meanOf(out, QRect(121, 80, 6, 20));
        const double behind = meanOf(out, QRect(73, 80, 6, 20));
        QVERIFY2(ahead < 160.0, qPrintable(QString::number(ahead)));
        QVERIFY2(behind < 160.0, qPrintable(QString::number(behind)));
        // The square's own inside stays bright.
        QVERIFY(meanOf(out, QRect(90, 80, 20, 20)) > 220.0);
        // And a flat part away from the square is still cleaned.
        const QImage plain = frame(QStringLiteral("noisymotion"), {}, 10);
        QVERIFY(stddevOf(out, QRect(200, 20, 100, 100))
            < stddevOf(plain, QRect(200, 20, 100, 100)) * 0.85);
    }

    void blendZeroLeavesThePictureAlone()
    {
        if (!gpuReady())
            QSKIP("no OpenGL");
        TimelineData tl = emptyTimeline(kW, kH);
        const QImage plain = frame(QStringLiteral("noisy"), {}, 8);
        const QImage out = frame(QStringLiteral("noisy"),
            {effect(tl, fxid::TemporalNoiseReduction, {{k::Amount, 0}})}, 8);
        QCOMPARE(out, plain);
    }

    void betterModeCleansMoreThanFaster()
    {
        if (!gpuReady())
            QSKIP("no OpenGL");
        TimelineData tl = emptyTimeline(kW, kH);
        const QRect flat(20, 20, 200, 120);
        const QImage faster = frame(QStringLiteral("noisy"),
            {effect(tl, fxid::NoiseReduction, {{k::Strength, 80}, {k::Radius, 2}},
                {{k::Mode, fxchoice::NrFaster}})},
            8);
        const QImage better = frame(QStringLiteral("noisy"),
            {effect(tl, fxid::NoiseReduction, {{k::Strength, 80}, {k::Radius, 2}},
                {{k::Mode, fxchoice::NrBetter}})},
            8);
        const double sf = stddevOf(faster, flat), sb = stddevOf(better, flat);
        qInfo("spatial noise std: faster %.1f, better %.1f", sf, sb);
        QVERIFY2(sb < sf, "Better filters twice");
    }
};

QTEST_MAIN(TestVideoNoise)
#include "test_videonoise.moc"
