// SPDX-License-Identifier: GPL-3.0-or-later
// The luma (custom image) wipe (GitHub issue 44; behaviour of MLT's luma transition): the bundled
// patterns, the mix formula, a picture file as the mask, and the picture on the CPU and the GPU.
#include "RenderTestUtil.h"
#include "TransitionRig.h"
#include "core/EffectRegistry.h"
#include "core/Generators.h"
#include "core/Serialization.h"
#include "render/Compositor.h"
#include "render/LumaWipe.h"

#include <QFile>
#include <QTemporaryDir>

using namespace kk;
using namespace kk::test;
namespace luma = kk::render::luma;

namespace {

QImage solid(QColor color, QSize size = QSize(96, 54))
{
    QImage image(size, QImage::Format_ARGB32_Premultiplied);
    image.fill(color);
    return image;
}

/// Share of pixels of @p image that are close to @p color.
double share(const QImage& image, QColor color)
{
    int n = 0;
    for (int y = 0; y < image.height(); ++y)
        for (int x = 0; x < image.width(); ++x) {
            const QColor c = image.pixelColor(x, y);
            if (std::abs(c.red() - color.red()) < 40 && std::abs(c.green() - color.green()) < 40
                && std::abs(c.blue() - color.blue()) < 40)
                ++n;
        }
    return double(n) / (image.width() * image.height());
}

} // namespace

class TestLumaWipe : public QObject
{
    Q_OBJECT
    std::unique_ptr<TransitionRig> m_rig;
    bool m_rigOk = false;

    TransitionRig* rig()
    {
        if (!m_rig) {
            Compositor probe; // a TransitionRig without OpenGL cannot even be destroyed
            if (!probe.isGpu())
                return nullptr;
            m_rig = std::make_unique<TransitionRig>();
            QString why;
            m_rigOk = m_rig->initialize(&why);
        }
        return m_rigOk ? m_rig.get() : nullptr;
    }

private slots:
    void cleanupTestCase() { m_rig.reset(); }

    void registryRow()
    {
        const EffectDescriptor* d = EffectRegistry::instance().find(QStringLiteral("luma_wipe"));
        QVERIFY(d);
        QCOMPARE(d->category, EffectCategory::Transition);
        QCOMPARE(d->group, QStringLiteral("wipe"));
        QCOMPARE(d->params.size(), qsizetype(4));
        QCOMPARE(d->params[0].choices, luma::patternIds());
        QCOMPARE(d->params[1].type, ParamType::File);
        // It is saved with the project like any transition.
        TransitionData t = EffectRegistry::instance().createTransition(QStringLiteral("luma_wipe"), 25);
        t.params.setStatic(luma::kPatternKey, QStringLiteral("image"));
        t.params.setStatic(luma::kImageKey, QStringLiteral("/tmp/mask.png"));
        ClipData clip;
        clip.id = 7;
        clip.kind = ClipKind::Generator;
        clip.generator = generators::ColorBars;
        clip.transitionIn = t;
        const ClipData back = serialization::clipFromJson(serialization::clipToJson(clip));
        QCOMPARE(back, clip);
        QCOMPARE(back.transitionIn->type, QStringLiteral("luma_wipe"));
        QCOMPARE(back.transitionIn->params.staticValue(luma::kPatternKey).toString(), QStringLiteral("image"));
        QCOMPARE(back.transitionIn->params.staticValue(luma::kImageKey).toString(), QStringLiteral("/tmp/mask.png"));
    }

    void bundledPatterns()
    {
        for (const QString& id : luma::patternIds()) {
            if (id == QLatin1String(luma::kImagePattern))
                continue;
            const QImage p = luma::pattern(id);
            QVERIFY2(!p.isNull(), qPrintable(id));
            QCOMPARE(p.format(), QImage::Format_Grayscale8);
            QCOMPARE(p.size(), QSize(luma::kPatternWidth, luma::kPatternHeight));
            // Every pattern spans (nearly) the whole range, or the wipe would have gaps.
            int lo = 255, hi = 0;
            for (int y = 0; y < p.height(); ++y)
                for (int x = 0; x < p.width(); ++x) {
                    lo = std::min(lo, qGray(p.pixel(x, y)));
                    hi = std::max(hi, qGray(p.pixel(x, y)));
                }
            QVERIFY2(lo < 20 && hi > 235, qPrintable(id));
        }
        const QImage radial = luma::pattern(QStringLiteral("radial"));
        QVERIFY(qGray(radial.pixel(256, 144)) < 10);                // the centre first
        QVERIFY(qGray(radial.pixel(2, 2)) > 245);                   // the corners last
        const QImage clock = luma::pattern(QStringLiteral("clock"));
        QVERIFY(qGray(clock.pixel(260, 10)) < 20);                  // just right of straight up: early
        QVERIFY(qGray(clock.pixel(300, 144)) > 55 && qGray(clock.pixel(300, 144)) < 90); // 3 o'clock: a quarter turn
        QVERIFY(qGray(clock.pixel(250, 10)) > 235);                 // just left of up: the end
        const QImage diamond = luma::pattern(QStringLiteral("diamond"));
        QVERIFY(qGray(diamond.pixel(256, 144)) < 10);
        QVERIFY(qGray(diamond.pixel(2, 2)) > 245);
        const QImage bars = luma::pattern(QStringLiteral("bars"));
        QVERIFY(qGray(bars.pixel(1, 5)) < 20 && qGray(bars.pixel(62, 5)) > 235);
        QVERIFY(qGray(bars.pixel(66, 5)) < 20); // the next bar starts again
        QCOMPARE(luma::pattern(QStringLiteral("noise")), luma::pattern(QStringLiteral("noise"))); // the same every time
        QVERIFY(luma::pattern(QStringLiteral("nothing")).isNull());
    }

    void mixFormula()
    {
        // Ends are exact whatever the picture and the softness.
        for (const float soft : {0.f, 0.2f, 1.f})
            for (const float l : {0.f, 0.5f, 1.f}) {
                QCOMPARE(luma::mixAt(l, 0.f, soft, false), 0.f);
                QCOMPARE(luma::mixAt(l, 1.f, soft, false), 1.f);
            }
        // Hard edge: dark pixels switch first.
        QCOMPARE(luma::mixAt(0.3f, 0.5f, 0.f, false), 1.f);
        QCOMPARE(luma::mixAt(0.7f, 0.5f, 0.f, false), 0.f);
        // Softness blends over a band, smoothly and monotonically in progress.
        float last = 0.f;
        for (float p = 0.05f; p < 1.f; p += 0.05f) {
            const float m = luma::mixAt(0.5f, p, 0.4f, false);
            QVERIFY(m >= last - 1e-6f);
            last = m;
        }
        const float mid = luma::mixAt(0.5f, 0.5f, 0.4f, false);
        QVERIFY(mid > 0.05f && mid < 0.95f);
        // Invert: bright pixels switch first.
        QCOMPARE(luma::mixAt(0.7f, 0.5f, 0.f, true), 1.f);
        QCOMPARE(luma::mixAt(0.3f, 0.5f, 0.f, true), 0.f);
    }

    void aPictureFileIsTheMask()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        // Left half black, right half white: the left half of the frame switches first.
        QImage half(64, 36, QImage::Format_RGB32);
        half.fill(Qt::white);
        for (int y = 0; y < 36; ++y)
            for (int x = 0; x < 32; ++x)
                half.setPixel(x, y, qRgb(0, 0, 0));
        const QString path = dir.filePath(QStringLiteral("mask.png"));
        QVERIFY(half.save(path));
        const QImage mask = luma::maskFor(QStringLiteral("image"), path);
        QCOMPARE(mask.format(), QImage::Format_Grayscale8);
        QVERIFY(qGray(mask.pixel(5, 5)) < 10 && qGray(mask.pixel(60, 5)) > 245);
        // An unreadable file falls back to a bundled pattern instead of breaking the render.
        QCOMPARE(luma::maskFor(QStringLiteral("image"), dir.filePath(QStringLiteral("missing.png"))),
            luma::pattern(QStringLiteral("radial")));
        QCOMPARE(luma::maskFor(QStringLiteral("image"), QString()), luma::pattern(QStringLiteral("radial")));
    }

    void gpuDrawsTheWipe()
    {
        TransitionRig* r = rig();
        if (!r)
            QSKIP("no OpenGL");
        const QImage a = solid(Qt::red), b = solid(Qt::blue);
        const ParamSet params = EffectRegistry::instance().defaultParams(QStringLiteral("luma_wipe"));
        QString why;
        const QImage start = r->draw(QStringLiteral("luma_wipe"), params, 0.0, a, b, 0, &why);
        QVERIFY2(!start.isNull(), qPrintable(why));
        QVERIFY(share(start, Qt::red) > 0.98);
        QVERIFY(share(r->draw(QStringLiteral("luma_wipe"), params, 1.0, a, b), Qt::blue) > 0.98);
        // Radial with a soft edge: at 40 % the centre is already blue, the corners still red.
        const QImage mid = r->draw(QStringLiteral("luma_wipe"), params, 0.4, a, b);
        QVERIFY(mid.pixelColor(48, 27).blue() > 200);
        QVERIFY(mid.pixelColor(1, 1).red() > 200);
        // Inverted: the corners go first.
        ParamSet inverted = params;
        inverted.setStatic(QStringLiteral("invert"), true);
        const QImage inv = r->draw(QStringLiteral("luma_wipe"), inverted, 0.4, a, b);
        QVERIFY(inv.pixelColor(1, 1).blue() > 200);
        QVERIFY(inv.pixelColor(48, 27).red() > 200);
        // A picture file as the mask.
        QTemporaryDir dir;
        QImage ramp(64, 36, QImage::Format_RGB32);
        for (int y = 0; y < 36; ++y)
            for (int x = 0; x < 64; ++x)
                ramp.setPixel(x, y, qRgb(x * 4, x * 4, x * 4));
        const QString path = dir.filePath(QStringLiteral("ramp.png"));
        QVERIFY(ramp.save(path));
        ParamSet image = params;
        image.setStatic(luma::kPatternKey, QStringLiteral("image"));
        image.setStatic(luma::kImageKey, path);
        image.setBase(QStringLiteral("softness"), 0.0);
        const QImage left = r->draw(QStringLiteral("luma_wipe"), image, 0.5, a, b);
        QVERIFY(left.pixelColor(10, 27).blue() > 200);  // dark side: switched
        QVERIFY(left.pixelColor(85, 27).red() > 200);   // bright side: not yet
    }

    void cpuMatchesGpu()
    {
        TransitionRig* r = rig();
        if (!r)
            QSKIP("no OpenGL");
        // Two coloured clips and the transition between them, on both compositors.
        TimelineData tl = emptyTimeline();
        auto clip = [&](const QString& generator, int64_t start) {
            ClipData c;
            c.id = tl.allocateId();
            c.kind = ClipKind::Generator;
            c.generator = generator;
            c.title = EffectRegistry::instance().defaultParams(generator);
            c.start = start;
            c.duration = 50;
            return c;
        };
        addClip(tl, TrackType::Video, 0, clip(generators::ColorBars, 0));
        ClipData b = clip(generators::FourColorGradient, 50);
        b.transitionIn = EffectRegistry::instance().createTransition(QStringLiteral("luma_wipe"), 25);
        addClip(tl, TrackType::Video, 0, b);
        Compositor gpu;
        Compositor::Options options;
        options.forceCpu = true;
        Compositor cpu(options);
        if (!gpu.isGpu())
            QSKIP("no OpenGL compositor");
        const QImage fromGpu = gpu.renderImage(snap(tl), 50, QSize(160, 90), Quality::Full);
        const QImage fromCpu = cpu.renderImage(snap(tl), 50, QSize(160, 90), Quality::Full);
        QVERIFY(!fromGpu.isNull() && !fromCpu.isNull());
        // The middle of the wipe: not the plain outgoing picture, and both backends agree.
        const QImage before = cpu.renderImage(snap(tl), 49, QSize(160, 90), Quality::Full);
        double diffToBefore = 0, diffBackends = 0;
        for (int y = 0; y < 90; ++y)
            for (int x = 0; x < 160; ++x) {
                diffToBefore += std::abs(qRed(fromCpu.pixel(x, y)) - qRed(before.pixel(x, y)));
                diffBackends += std::abs(qRed(fromCpu.pixel(x, y)) - qRed(fromGpu.pixel(x, y)))
                    + std::abs(qGreen(fromCpu.pixel(x, y)) - qGreen(fromGpu.pixel(x, y)))
                    + std::abs(qBlue(fromCpu.pixel(x, y)) - qBlue(fromGpu.pixel(x, y)));
            }
        QVERIFY2(diffToBefore / (160 * 90) > 5, "the transition changed the picture");
        QVERIFY2(diffBackends / (160 * 90 * 3) < 12.0, qPrintable(QString::number(diffBackends / (160 * 90 * 3))));
    }
};

QTEST_MAIN(TestLumaWipe)
#include "test_lumawipe.moc"
