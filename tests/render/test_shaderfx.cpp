// SPDX-License-Identifier: GPL-3.0-or-later
// The Shader FX set of GitHub issue 51 (docs/behavior-spec.md section 271): Anamorphic Flare,
// Lens Water Drops, the chromatic aberration of Lens Reflections and the Noise Texture
// generator (CPU raster against the GPU shader, every type and output). The effects have no CPU
// twin (like Bloom or Halation the software fallback ignores them), so they are checked on the
// GPU for sane pictures, for what the parameters do, and for steady defaults. GPU cases skip
// without OpenGL. Set KK_SHADERFX_STILLS to a folder to get before / after PNGs of every effect.
#include "RenderTestUtil.h"
#include "core/EffectRegistry.h"
#include "core/Generators.h"
#include "core/ParamKeys.h"
#include "core/VideoEffectKeys.h"
#include "render/Compositor.h"
#include "render/GlEffects.h"
#include "render/NoiseTexture.h"

#include <QDir>
#include <QElapsedTimer>
#include <QPainter>
#include <QRadialGradient>
#include <QTemporaryDir>

#include <set>

using namespace kk;
using namespace kk::test;
namespace k = kk::fxkeys;
namespace g = kk::generators;

namespace {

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

/// A dusk street: gradient sky, a skyline with lit windows, street lamps and head lights that
/// are far brighter than the rest, a dark road. The kind of picture the effects are made for.
QImage duskScene(int w, int h)
{
    QImage img(w, h, QImage::Format_RGB32);
    QPainter p(&img);
    p.setRenderHint(QPainter::Antialiasing);
    QLinearGradient sky(0, 0, 0, h * 0.62);
    sky.setColorAt(0, QColor(18, 24, 58));
    sky.setColorAt(0.6, QColor(92, 70, 110));
    sky.setColorAt(1, QColor(236, 140, 96));
    p.fillRect(QRect(0, 0, w, h), sky);
    quint32 s = 12345;
    auto rnd = [&s] {
        s = s * 1664525u + 1013904223u;
        return double(s >> 8) / double(1 << 24);
    };
    for (int layer = 0; layer < 2; ++layer) {
        p.setBrush(layer == 0 ? QColor(48, 40, 66) : QColor(20, 18, 30));
        p.setPen(Qt::NoPen);
        int x = -10;
        while (x < w) {
            const int bw = int(w * (0.04 + 0.05 * rnd()));
            const int bh = int(h * (layer == 0 ? 0.20 + 0.22 * rnd() : 0.12 + 0.22 * rnd()));
            const int top = int(h * 0.64) - bh;
            p.drawRect(x, top, bw, h);
            if (layer == 1) {
                for (int wy = top + 6; wy < h * 0.62; wy += 11)
                    for (int wx = x + 4; wx < x + bw - 5; wx += 9)
                        if (rnd() < 0.35) {
                            p.setBrush(QColor(255, 214, 140));
                            p.drawRect(wx, wy, 4, 5);
                            p.setBrush(QColor(20, 18, 30));
                        }
            }
            x += bw + int(w * 0.004);
        }
    }
    p.fillRect(QRect(0, int(h * 0.64), w, h), QColor(24, 22, 30));
    QLinearGradient wet(0, h * 0.64, 0, h);
    wet.setColorAt(0, QColor(120, 80, 70, 120));
    wet.setColorAt(1, QColor(10, 10, 16, 0));
    p.fillRect(QRect(0, int(h * 0.64), w, h), wet);
    auto lamp = [&](double fx, double fy, double r, QColor c) {
        QRadialGradient halo(fx * w, fy * h, r * 3);
        halo.setColorAt(0, QColor(c.red(), c.green(), c.blue(), 150));
        halo.setColorAt(1, QColor(c.red(), c.green(), c.blue(), 0));
        p.setPen(Qt::NoPen);
        p.setBrush(halo);
        p.drawEllipse(QPointF(fx * w, fy * h), r * 3, r * 3);
        p.setBrush(QColor(255, 255, 250));
        p.drawEllipse(QPointF(fx * w, fy * h), r, r);
    };
    lamp(0.18, 0.50, h * 0.012, QColor(255, 200, 120));
    lamp(0.43, 0.54, h * 0.010, QColor(255, 200, 120));
    lamp(0.70, 0.47, h * 0.014, QColor(255, 210, 140));
    lamp(0.86, 0.60, h * 0.012, QColor(190, 220, 255));
    lamp(0.31, 0.72, h * 0.016, QColor(255, 255, 255));
    lamp(0.37, 0.73, h * 0.016, QColor(255, 255, 255));
    p.end();
    return img;
}

/// A bright day by the sea: blue sky, sun, mountains, water: the "next shot" of the transitions.
QImage daylightScene(int w, int h)
{
    QImage img(w, h, QImage::Format_RGB32);
    QPainter p(&img);
    p.setRenderHint(QPainter::Antialiasing);
    QLinearGradient sky(0, 0, 0, h * 0.55);
    sky.setColorAt(0, QColor(60, 130, 215));
    sky.setColorAt(1, QColor(190, 225, 245));
    p.fillRect(QRect(0, 0, w, h), sky);
    QRadialGradient sun(w * 0.75, h * 0.2, h * 0.2);
    sun.setColorAt(0, QColor(255, 255, 235, 255));
    sun.setColorAt(1, QColor(255, 255, 235, 0));
    p.setPen(Qt::NoPen);
    p.setBrush(sun);
    p.drawEllipse(QPointF(w * 0.75, h * 0.2), h * 0.2, h * 0.2);
    QPolygonF far;
    far << QPointF(0, h * 0.55) << QPointF(w * 0.2, h * 0.34) << QPointF(w * 0.38, h * 0.5)
        << QPointF(w * 0.58, h * 0.3) << QPointF(w * 0.85, h * 0.52) << QPointF(w, h * 0.45)
        << QPointF(w, h * 0.58) << QPointF(0, h * 0.58);
    p.setBrush(QColor(70, 100, 130));
    p.drawPolygon(far);
    QLinearGradient sea(0, h * 0.56, 0, h);
    sea.setColorAt(0, QColor(40, 150, 190));
    sea.setColorAt(1, QColor(10, 70, 110));
    p.fillRect(QRect(0, int(h * 0.56), w, h), sea);
    p.setPen(QPen(QColor(255, 255, 255, 110), 2));
    for (int i = 0; i < 40; ++i) {
        const double y = h * (0.6 + 0.38 * i / 40.0);
        const double x = (i * 97 % 100) / 100.0 * w;
        p.drawLine(QPointF(x, y), QPointF(x + w * 0.08, y));
    }
    p.end();
    return img;
}

/// Black frame with one white disc (a light source) of radius @p r at (@p cx, @p cy).
QImage lightImage(int w, int h, double cx, double cy, double r)
{
    QImage img(w, h, QImage::Format_RGB32);
    img.fill(Qt::black);
    QPainter p(&img);
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(Qt::NoPen);
    p.setBrush(Qt::white);
    p.drawEllipse(QPointF(cx, cy), r, r);
    return img;
}

double meanGrey(const QImage& img)
{
    double s = 0;
    for (int y = 0; y < img.height(); ++y)
        for (int x = 0; x < img.width(); ++x)
            s += qGray(img.pixel(x, y));
    return s / (img.width() * img.height());
}

/// Mean absolute difference over the colour channels, 0..255.
double meanDiff(const QImage& a, const QImage& b)
{
    double s = 0;
    for (int y = 0; y < a.height(); ++y) {
        for (int x = 0; x < a.width(); ++x) {
            const QRgb p = a.pixel(x, y), q = b.pixel(x, y);
            s += std::abs(qRed(p) - qRed(q)) + std::abs(qGreen(p) - qGreen(q))
                + std::abs(qBlue(p) - qBlue(q));
        }
    }
    return s / (3.0 * a.width() * a.height());
}

int maxDiff(const QImage& a, const QImage& b)
{
    int worst = 0;
    for (int y = 0; y < a.height(); ++y) {
        for (int x = 0; x < a.width(); ++x) {
            const QRgb p = a.pixel(x, y), q = b.pixel(x, y);
            worst = std::max({worst, std::abs(qRed(p) - qRed(q)), std::abs(qGreen(p) - qGreen(q)),
                std::abs(qBlue(p) - qBlue(q))});
        }
    }
    return worst;
}

int countDifferent(const QImage& a, const QImage& b, int tolerance)
{
    int n = 0;
    for (int y = 0; y < a.height(); ++y) {
        for (int x = 0; x < a.width(); ++x) {
            const QRgb p = a.pixel(x, y), q = b.pixel(x, y);
            if (std::max({std::abs(qRed(p) - qRed(q)), std::abs(qGreen(p) - qGreen(q)),
                    std::abs(qBlue(p) - qBlue(q)), std::abs(qAlpha(p) - qAlpha(q))})
                > tolerance)
                ++n;
        }
    }
    return n;
}

} // namespace

class TestShaderFx : public QObject
{
    Q_OBJECT

    std::unique_ptr<Compositor> m_gpu;
    std::unique_ptr<Compositor> m_cpu;
    QTemporaryDir m_dir;
    std::shared_ptr<MediaPathMap> m_baseMap;
    static constexpr int kW = 640, kH = 360;

    bool gpuReady() const { return m_gpu && m_gpu->isGpu(); }

    QImage render(Compositor& c, const TimelineData& tl, int64_t frame = 0)
    {
        return c.renderImage(snap(tl), frame);
    }

    /// The dusk scene (a still picture as media "scene") with @p effects on frame @p frame.
    QImage sceneWith(
        const QVector<EffectInstance>& effects, int64_t frame = 0, int w = kW, int h = kH)
    {
        TimelineData tl = emptyTimeline(w, h);
        ClipData clip = mediaClip(tl, QStringLiteral("scene"), 0, 100, 0, 4'000'000);
        clip.effects = effects;
        addClip(tl, TrackType::Video, 0, std::move(clip));
        return render(*m_gpu, tl, frame);
    }

    EffectInstance fxOf(const char* type,
        std::initializer_list<std::pair<const QString, double>> values = {},
        std::initializer_list<std::pair<const QString, QVariant>> statics = {})
    {
        TimelineData tl = emptyTimeline(kW, kH);
        return effect(tl, type, values, statics);
    }

    /// Black frame with a white disc in the middle (media "light") and @p e on it.
    QImage lightWith(const EffectInstance* e, const QString& media = QStringLiteral("light"))
    {
        TimelineData tl = emptyTimeline(kW, kH);
        ClipData clip = mediaClip(tl, media, 0, 10, 0, 4'000'000);
        if (e)
            clip.effects.append(*e);
        addClip(tl, TrackType::Video, 0, std::move(clip));
        return render(*m_gpu, tl);
    }

    void still(const QString& name, const QImage& img)
    {
        const QByteArray dir = qgetenv("KK_SHADERFX_STILLS");
        if (!dir.isEmpty())
            img.save(QDir(QString::fromLocal8Bit(dir)).filePath(name + QStringLiteral(".png")));
    }

    TimelineData noiseTimeline(const QStringList& statics = {}, int w = 320, int h = 180)
    {
        TimelineData tl = emptyTimeline(w, h);
        ClipData c;
        c.id = tl.allocateId();
        c.kind = ClipKind::Generator;
        c.generator = g::NoiseTexture;
        c.title = EffectRegistry::instance().defaultParams(g::NoiseTexture);
        c.start = 0;
        c.duration = 100;
        for (const QString& pair : statics) {
            const QStringList kv = pair.split(QLatin1Char('='));
            c.title.setStatic(kv[0], kv[1]);
        }
        addClip(tl, TrackType::Video, 0, std::move(c));
        return tl;
    }

private slots:
    void initTestCase()
    {
        QVERIFY(m_dir.isValid());
        m_gpu = std::make_unique<Compositor>();
        Compositor::Options cpu;
        cpu.forceCpu = true;
        m_cpu = std::make_unique<Compositor>(cpu);
        qInfo("GPU compositor: %s", qPrintable(m_gpu->backendDescription()));
        const QString path = m_dir.filePath(QStringLiteral("scene.png"));
        QVERIFY(duskScene(kW, kH).save(path));
        auto map = std::make_shared<MediaPathMap>();
        map->insert(QStringLiteral("scene"), path);
        const QString light = m_dir.filePath(QStringLiteral("light.png"));
        QVERIFY(lightImage(kW, kH, kW / 2, kH / 2, 9).save(light));
        map->insert(QStringLiteral("light"), light);
        const QString light2 = m_dir.filePath(QStringLiteral("light2.png"));
        QVERIFY(lightImage(kW, kH, 120, 100, 12).save(light2)); // reflected to about (520, 260)
        map->insert(QStringLiteral("light2"), light2);
        m_gpu->setMediaPaths(map);
        m_baseMap = map;
    }
    void cleanupTestCase()
    {
        m_gpu.reset();
        m_cpu.reset();
    }

    // ---- Descriptors ----

    void descriptorsAndDefaults()
    {
        const EffectRegistry& registry = EffectRegistry::instance();
        std::set<QString> gpuIds;
        for (const render::GlEffectFactory& f : render::builtinGlEffects())
            gpuIds.insert(QLatin1String(f.id));
        const std::pair<const char*, const char*> effects[] = {
            {fxid::AnamorphicFlare, effectgroups::Light},
            {fxid::LensWaterDrops, effectgroups::Distort},
            {fxid::LensReflections, effectgroups::Light},
        };
        for (const auto& [id, group] : effects) {
            const EffectDescriptor* d = registry.find(QLatin1String(id));
            QVERIFY2(d, id);
            QCOMPARE(d->category, EffectCategory::VideoEffect);
            QCOMPARE(d->group, QLatin1String(group));
            QVERIFY(!d->name.isEmpty() && !d->description.isEmpty());
            QVERIFY2(gpuIds.count(d->id), id);
            const ParamSet defaults = registry.defaultParams(d->id);
            for (const ParamDescriptor& p : d->params) {
                if (p.isScalar() && p.animatable) { // every number is keyframeable
                    QVERIFY2(p.def >= p.min && p.def <= p.max, qPrintable(d->id + p.key));
                    QCOMPARE(defaults.value(p.key, 0, -12345.0), p.def);
                }
            }
        }
        // The Anamorphic Flare is blue by default.
        const QColor tint = registry.defaultParams(QLatin1String(fxid::AnamorphicFlare))
                                .statics.value(k::Color)
                                .value<QColor>();
        QVERIFY(tint.blue() > tint.red() + 80);
        // The generator and the four transitions.
        const EffectDescriptor* noise = registry.find(g::NoiseTexture);
        QVERIFY(noise);
        QCOMPARE(noise->category, EffectCategory::Generator);
        QStringList types = noise->params.first().choices;
        QCOMPARE(types.size(), 4);
        for (const char* id : {"lens_flare_wipe", "ripple_dissolve", "light_leak", "data_glitch"}) {
            const EffectDescriptor* d = registry.find(QLatin1String(id));
            QVERIFY2(d, id);
            QCOMPARE(d->category, EffectCategory::Transition);
            QVERIFY2(!d->params.isEmpty() && !d->description.isEmpty(), id);
        }
    }

    // ---- Anamorphic Flare ----

    // Ghosts: copies of a bright point mirrored through the middle of the picture (#46 / #51).
    void anamorphicGhostsMirrorTheLights()
    {
        if (!gpuReady())
            QSKIP("no OpenGL");
        const EffectInstance off = fxOf(fxid::AnamorphicFlare, {{k::Threshold, 60.0}, {k::Ghosts, 0.0}});
        const EffectInstance on = fxOf(fxid::AnamorphicFlare, {{k::Threshold, 60.0}, {k::Ghosts, 100.0}});
        const QImage a = lightWith(&off, QStringLiteral("light2"));
        const QImage b = lightWith(&on, QStringLiteral("light2"));
        // The light is at (120, 100); mirrored through the middle (320, 180) it shows at
        // about (520, 260), far from its own streak (y = 100).
        const Px without = px(a, 520, 260), with = px(b, 520, 260);
        qInfo("ghost at (520,260): off %s, on %s", describe(without).constData(), describe(with).constData());
        QVERIFY2(with.b > without.b + 15, describe(with));
        QVERIFY(without.b < 10);
        // Registered with a default that shows them, a code default of none (older projects).
        const EffectDescriptor* d = EffectRegistry::instance().find(QLatin1String(fxid::AnamorphicFlare));
        QVERIFY(d && d->param(k::Ghosts) && d->param(k::Ghosts)->def > 0);
    }

    void anamorphicStreaksRunSideways()
    {
        if (!gpuReady())
            QSKIP("no OpenGL");
        const QImage plain = lightWith(nullptr);
        const EffectInstance flare = fxOf(fxid::AnamorphicFlare, {{k::Threshold, 60.0}});
        const QImage img = lightWith(&flare);
        const int cx = kW / 2, cy = kH / 2;
        const Px along = px(img, cx + 80, cy), above = px(img, cx, cy - 80);
        qInfo("anamorphic: 80 px right %s, 80 px above %s", describe(along).constData(),
            describe(above).constData());
        QVERIFY(plain.pixel(cx + 80, cy) == qRgb(0, 0, 0));
        QVERIFY2(along.b > 30, describe(along));
        QVERIFY2(along.b > above.b * 4 + 10, describe(above));
        QVERIFY2(along.b > along.r + 15, describe(along)); // the default tint is blue
        QVERIFY(px(img, cx, cy).r > 200); // the light itself stays
        // The streak fades with distance and is symmetric.
        QVERIFY(px(img, cx + 40, cy).b > px(img, cx + 200, cy).b);
        QVERIFY(std::abs(px(img, cx + 80, cy).b - px(img, cx - 80, cy).b) <= 6);
    }

    void anamorphicParametersChangeThePicture()
    {
        if (!gpuReady())
            QSKIP("no OpenGL");
        const EffectInstance base = fxOf(fxid::AnamorphicFlare, {{k::Threshold, 60.0}});
        const QImage a = lightWith(&base);
        QCOMPARE(maxDiff(a, lightWith(&base)), 0); // stable
        auto streakAt = [&](const QImage& img, int dx) { return px(img, kW / 2 + dx, kH / 2).b; };
        const EffectInstance longer
            = fxOf(fxid::AnamorphicFlare, {{k::Threshold, 60.0}, {k::Length, 1500.0}});
        QVERIFY(streakAt(lightWith(&longer), 260) > streakAt(a, 260) + 10);
        const EffectInstance shorter
            = fxOf(fxid::AnamorphicFlare, {{k::Threshold, 60.0}, {k::Length, 60.0}});
        QVERIFY(streakAt(lightWith(&shorter), 160) < streakAt(a, 160));
        const EffectInstance strong
            = fxOf(fxid::AnamorphicFlare, {{k::Threshold, 60.0}, {k::Intensity, 250.0}});
        QVERIFY(streakAt(lightWith(&strong), 260) > streakAt(a, 260));
        const EffectInstance off = fxOf(fxid::AnamorphicFlare, {{k::Intensity, 0.0}});
        QCOMPARE(maxDiff(lightWith(&off), lightWith(nullptr)), 0);
        const EffectInstance thick
            = fxOf(fxid::AnamorphicFlare, {{k::Threshold, 60.0}, {k::Thickness, 40.0}});
        const QImage t = lightWith(&thick);
        QVERIFY(px(t, kW / 2 + 80, kH / 2 - 14).b > px(a, kW / 2 + 80, kH / 2 - 14).b);
        // A threshold at the very top (only pure white passes, and only half of it) streaks less.
        const EffectInstance high = fxOf(fxid::AnamorphicFlare, {{k::Threshold, 100.0}});
        QVERIFY(px(lightWith(&high), kW / 2 + 80, kH / 2).b < px(a, kW / 2 + 80, kH / 2).b);
        // The tint colour decides the colour.
        const EffectInstance red = fxOf(
            fxid::AnamorphicFlare, {{k::Threshold, 60.0}}, {{k::Color, QColor(255, 40, 20)}});
        const Px r = px(lightWith(&red), kW / 2 + 80, kH / 2);
        QVERIFY2(r.r > r.b + 20, describe(r));
        // Keyframes: Intensity animates.
        TimelineData tl = emptyTimeline(kW, kH);
        ClipData box = mediaClip(tl, QStringLiteral("light"), 0, 20, 0, 4'000'000);
        EffectInstance e = effect(tl, fxid::AnamorphicFlare, {{k::Threshold, 60.0}});
        AnimatedValue& v = e.params.animated(k::Intensity, 100.0);
        v.setKey(0, 0.0);
        v.setKey(10, 200.0);
        box.effects.append(e);
        addClip(tl, TrackType::Video, 0, std::move(box));
        QVERIFY(px(render(*m_gpu, tl, 10), kW / 2 + 80, kH / 2).b
            > px(render(*m_gpu, tl, 0), kW / 2 + 80, kH / 2).b + 20);
    }

    void anamorphicOnTheScene()
    {
        if (!gpuReady())
            QSKIP("no OpenGL");
        const QImage before = sceneWith({});
        QVERIFY(before.pixel(10, 10) != 0);
        const QImage after = sceneWith({fxOf(fxid::AnamorphicFlare)});
        still(QStringLiteral("anamorphic_flare_before"), before);
        still(QStringLiteral("anamorphic_flare_after"), after);
        const double d = meanDiff(before, after);
        qInfo("anamorphic flare on the scene: mean change %.2f", d);
        QVERIFY2(d > 0.8 && d < 40, qPrintable(QString::number(d)));
        QVERIFY(meanGrey(after) > meanGrey(before));
        QCOMPARE(after.pixelColor(5, 5).alpha(), 255);
        QCOMPARE(
            maxDiff(after, sceneWith({fxOf(fxid::AnamorphicFlare)})), 0); // defaults are stable
        QVERIFY(meanGrey(after) < 200); // no blown-out frame
    }

    // ---- Lens Reflections ----

    void lensReflectionsAberration()
    {
        if (!gpuReady())
            QSKIP("no OpenGL");
        TimelineData tl = emptyTimeline(kW, kH);
        auto lamps
            = [&](const EffectInstance& e) { return lightWith(&e, QStringLiteral("light2")); };
        const EffectInstance none = effect(tl, fxid::LensReflections,
            {{k::Aberration, 0.0}, {k::Threshold, 60.0}, {k::Intensity, 300.0},
                {k::Softness, 4.0}});
        const EffectInstance fringed = effect(tl, fxid::LensReflections,
            {{k::Aberration, 100.0}, {k::Threshold, 60.0}, {k::Intensity, 300.0},
                {k::Softness, 4.0}});
        const QImage a = lamps(none), b = lamps(fringed);
        // Without aberration every reflection is as grey as the light; with it the copies
        // split into colours.
        auto colourfulness = [](const QImage& img) {
            double s = 0;
            for (int y = 0; y < img.height(); ++y)
                for (int x = 0; x < img.width(); ++x) {
                    const QRgb p = img.pixel(x, y);
                    s += std::max({qRed(p), qGreen(p), qBlue(p)})
                        - std::min({qRed(p), qGreen(p), qBlue(p)});
                }
            return s / (img.width() * img.height());
        };
        qInfo("lens reflections colourfulness: none %.3f, fringed %.3f", colourfulness(a),
            colourfulness(b));
        QVERIFY(meanDiff(a, b) > 0.02);
        QVERIFY(colourfulness(b) > colourfulness(a));
        const EffectInstance def = effect(tl, fxid::LensReflections, {});
        QCOMPARE(maxDiff(lamps(def), lamps(def)), 0);
        const QImage before = sceneWith({});
        const QImage after = sceneWith({fxOf(fxid::LensReflections)});
        still(QStringLiteral("lens_reflections_before"), before);
        still(QStringLiteral("lens_reflections_after"), after);
        QVERIFY(meanDiff(before, after) > 0.1);
    }

    // ---- Lens Water Drops ----

    void waterDropsOnTheScene()
    {
        if (!gpuReady())
            QSKIP("no OpenGL");
        const QImage before = sceneWith({});
        const QImage after = sceneWith({fxOf(fxid::LensWaterDrops)});
        still(QStringLiteral("lens_water_drops_before"), before);
        still(QStringLiteral("lens_water_drops_after"), after);
        const double d = meanDiff(before, after);
        qInfo("water drops on the scene: mean change %.2f", d);
        QVERIFY2(d > 3 && d < 80, qPrintable(QString::number(d)));
        QCOMPARE(after.pixelColor(5, 5).alpha(), 255);
        QVERIFY(meanGrey(after) > 20 && meanGrey(after) < 235);
        QCOMPARE(maxDiff(after, sceneWith({fxOf(fxid::LensWaterDrops)})), 0); // stable defaults
        // Some of the picture stays untouched between the drops.
        const int same = kW * kH - countDifferent(before, after, 2);
        QVERIFY2(same > kW * kH / 5, qPrintable(QString::number(same)));
    }

    void waterDropsParameters()
    {
        if (!gpuReady())
            QSKIP("no OpenGL");
        const QImage before = sceneWith({});
        const EffectInstance off = fxOf(fxid::LensWaterDrops, {{k::Amount, 0.0}});
        QCOMPARE(maxDiff(sceneWith({off}), before), 0);
        auto changed
            = [&](const EffectInstance& e) { return countDifferent(before, sceneWith({e}), 2); };
        const int few = changed(fxOf(fxid::LensWaterDrops, {{k::Amount, 15.0}}));
        const int many = changed(fxOf(fxid::LensWaterDrops, {{k::Amount, 100.0}}));
        qInfo("water drops: pixels changed at amount 15: %d, 100: %d", few, many);
        QVERIFY(few > 0 && many > few);
        // Seed, size, refraction and blur each give another picture.
        const QImage base = sceneWith({fxOf(fxid::LensWaterDrops)});
        QVERIFY(meanDiff(base, sceneWith({fxOf(fxid::LensWaterDrops, {{k::Seed, 7.0}})})) > 1);
        QVERIFY(meanDiff(base, sceneWith({fxOf(fxid::LensWaterDrops, {{k::Size, 130.0}})})) > 1);
        QVERIFY(
            meanDiff(base, sceneWith({fxOf(fxid::LensWaterDrops, {{k::Refraction, 40.0}})})) > 0.5);
        const EffectInstance sharp = fxOf(fxid::LensWaterDrops, {{k::Blur, 0.0}});
        const EffectInstance soft = fxOf(fxid::LensWaterDrops, {{k::Blur, 40.0}});
        const QImage s = sceneWith({sharp}), b = sceneWith({soft});
        QVERIFY(meanDiff(s, b) > 0.3);
        // More blur behind the drops: less detail in the picture.
        double hfS = 0, hfB = 0;
        for (int y = 0; y + 1 < kH; ++y)
            for (int x = 0; x + 1 < kW; ++x) {
                hfS += std::abs(qGray(s.pixel(x, y)) - qGray(s.pixel(x + 1, y)));
                hfB += std::abs(qGray(b.pixel(x, y)) - qGray(b.pixel(x + 1, y)));
            }
        QVERIFY2(hfB < hfS, qPrintable(QString("%1 vs %2").arg(hfB).arg(hfS)));
    }

    void waterDropsSlide()
    {
        if (!gpuReady())
            QSKIP("no OpenGL");
        const EffectInstance sliding = fxOf(fxid::LensWaterDrops, {}, {{k::Slide, true}});
        const EffectInstance still_ = fxOf(fxid::LensWaterDrops, {}, {{k::Slide, false}});
        // Sliding: the picture moves with time. Not sliding: the same at every frame.
        QVERIFY(meanDiff(sceneWith({sliding}, 0), sceneWith({sliding}, 40)) > 0.3);
        QCOMPARE(maxDiff(sceneWith({still_}, 0), sceneWith({still_}, 40)), 0);
        // A frame renders the same wherever it is reached from.
        QCOMPARE(maxDiff(sceneWith({sliding}, 25), sceneWith({sliding}, 25)), 0);
        // Speed 0 holds the drops where they are.
        const EffectInstance held = fxOf(fxid::LensWaterDrops, {{k::Speed, 0.0}});
        QCOMPARE(maxDiff(sceneWith({held}, 0), sceneWith({held}, 40)), 0);
    }

    // ---- Noise Texture ----

    void noiseTextureCpuMatchesGpu_data()
    {
        QTest::addColumn<QString>("type");
        QTest::addColumn<QString>("output");
        QTest::addColumn<int>("tolerance");
        for (const char* t : {"perlin", "simplex", "worley", "value"}) {
            QTest::newRow(qPrintable(QString("%1 ramp").arg(t)))
                << QString::fromLatin1(t) << QStringLiteral("ramp") << 4;
            QTest::newRow(qPrintable(QString("%1 gray").arg(t)))
                << QString::fromLatin1(t) << QStringLiteral("gray") << 4;
        }
        QTest::newRow("perlin color") << "perlin" << "color" << 4;
        QTest::newRow("simplex alpha") << "simplex" << "alpha" << 4;
    }
    void noiseTextureCpuMatchesGpu()
    {
        QFETCH(QString, type);
        QFETCH(QString, output);
        QFETCH(int, tolerance);
        const TimelineData tl = noiseTimeline({"noiseType=" + type, "output=" + output});
        const QImage cpu = render(*m_cpu, tl, 7);
        QCOMPARE(maxDiff(cpu, render(*m_cpu, tl, 7)), 0); // deterministic
        QVERIFY(meanGrey(cpu) > 5 && meanGrey(cpu) < 250);
        if (!gpuReady())
            QSKIP("no OpenGL");
        const QImage gpu = render(*m_gpu, tl, 7);
        QCOMPARE(maxDiff(gpu, render(*m_gpu, tl, 7)), 0);
        const int off = countDifferent(gpu, cpu, tolerance);
        QVERIFY2(
            off < 320 * 180 / 100, qPrintable(type + " " + output + ": " + QString::number(off)));
        if (qEnvironmentVariableIsSet("KK_SHADERFX_STILLS"))
            still(QStringLiteral("noise_%1_%2").arg(type, output),
                render(
                    *m_gpu, noiseTimeline({"noiseType=" + type, "output=" + output}, 640, 360), 7));
    }

    void noiseTextureLooksLikeNoise()
    {
        for (const char* type : {"perlin", "simplex", "worley", "value"}) {
            const TimelineData tl = noiseTimeline({QString("noiseType=") + type, "output=gray"});
            const QImage img = render(*m_cpu, tl);
            int lo = 255, hi = 0;
            long steep = 0, n = 0;
            for (int y = 0; y < img.height(); ++y)
                for (int x = 0; x + 1 < img.width(); ++x) {
                    const int v = qGray(img.pixel(x, y));
                    lo = std::min(lo, v);
                    hi = std::max(hi, v);
                    steep += std::abs(v - qGray(img.pixel(x + 1, y)));
                    ++n;
                }
            qInfo("noise %s: range %d..%d, mean step %.2f", type, lo, hi, double(steep) / n);
            QVERIFY2(hi - lo > 100, type); // contrast: it uses most of the range
            QVERIFY2(double(steep) / n < 12.0, type); // smooth, not white noise
            QVERIFY2(double(steep) / n > 0.15, type); // not flat
        }
    }

    void noiseTextureParameters()
    {
        const TimelineData tl = noiseTimeline({"output=gray"});
        const QImage a = render(*m_cpu, tl);
        auto with = [&](const QString& key, double v) {
            TimelineData t = tl;
            t.videoTracks[0].clips[0].title.setBase(key, v);
            return render(*m_cpu, t);
        };
        QVERIFY(meanDiff(a, with(g::Seed, 9)) > 5);
        QVERIFY(meanDiff(a, with(g::Evolution, 3.0)) > 5);
        QVERIFY(meanDiff(a, with(g::Scale, 60)) > 5);
        QVERIFY(meanDiff(a, with(g::Roughness, 100)) > 2);
        QVERIFY(meanGrey(with(g::Brightness, 40)) > meanGrey(a) + 10);
        QVERIFY(meanGrey(with(g::Brightness, -40)) < meanGrey(a) - 10);
        // Contrast 0 is flat grey.
        const QImage flat = with(g::Contrast, 0);
        QCOMPARE(qGray(flat.pixel(10, 10)), qGray(flat.pixel(200, 120)));
        // Invert is the negative.
        TimelineData inv = tl;
        inv.videoTracks[0].clips[0].title.setStatic(g::Invert, true);
        const QImage n = render(*m_cpu, inv);
        QVERIFY(std::abs(qGray(a.pixel(50, 50)) + qGray(n.pixel(50, 50)) - 255) <= 2);
        // It drifts by itself: another frame, another picture; Evolve Speed 0 holds it still.
        QVERIFY(meanDiff(render(*m_cpu, tl, 0), render(*m_cpu, tl, 50)) > 2);
        TimelineData held = tl;
        held.videoTracks[0].clips[0].title.setBase(g::EvolveSpeed, 0.0);
        QCOMPARE(maxDiff(render(*m_cpu, held, 0), render(*m_cpu, held, 50)), 0);
        // Evolution keyframes.
        TimelineData anim = held;
        AnimatedValue& evo = anim.videoTracks[0].clips[0].title.animated(g::Evolution, 0);
        evo.setKey(0, 0.0);
        evo.setKey(20, 4.0);
        QVERIFY(meanDiff(render(*m_cpu, anim, 0), render(*m_cpu, anim, 20)) > 5);
    }

    void noiseTextureOutputs()
    {
        // Alpha output: see-through where the noise is low (a matte over other clips).
        const TimelineData alpha = noiseTimeline({"output=alpha"});
        const QImage a = render(*m_cpu, alpha);
        int lo = 255, hi = 0;
        for (int y = 0; y < a.height(); ++y)
            for (int x = 0; x < a.width(); ++x) {
                lo = std::min(lo, qAlpha(a.pixel(x, y)));
                hi = std::max(hi, qAlpha(a.pixel(x, y)));
            }
        QVERIFY2(hi - lo > 80, qPrintable(QString("%1..%2").arg(lo).arg(hi)));
        // Grey output is opaque grey.
        const QImage gray = render(*m_cpu, noiseTimeline({"output=gray"}));
        const QRgb p = gray.pixel(100, 60);
        QCOMPARE(qRed(p), qGreen(p));
        QCOMPARE(qRed(p), qBlue(p));
        QCOMPARE(qAlpha(p), 255);
        // The ramp goes through its middle colour: a picture of three hues.
        const QImage ramp = render(*m_cpu, noiseTimeline({"output=ramp"}));
        still(QStringLiteral("noise_texture_default"), ramp);
        QVERIFY(meanGrey(ramp) > 20);
    }

    // ---- Transitions between two real-looking shots ----

    void shaderTransitions_data()
    {
        QTest::addColumn<QString>("id");
        for (const char* id : {"lens_flare_wipe", "ripple_dissolve", "light_leak", "data_glitch"})
            QTest::newRow(id) << QString::fromLatin1(id);
    }
    void shaderTransitions()
    {
        if (!gpuReady())
            QSKIP("no OpenGL");
        QFETCH(QString, id);
        const QString pathB = m_dir.filePath(QStringLiteral("day.png"));
        QVERIFY(daylightScene(kW, kH).save(pathB));
        auto map = std::make_shared<MediaPathMap>(*m_baseMap);
        map->insert(QStringLiteral("day"), pathB);
        m_gpu->setMediaPaths(map);
        TimelineData tl = emptyTimeline(kW, kH);
        addClip(
            tl, TrackType::Video, 0, mediaClip(tl, QStringLiteral("scene"), 0, 50, 0, 4'000'000));
        ClipData b = mediaClip(tl, QStringLiteral("day"), 50, 50, 0, 4'000'000);
        b.transitionIn = EffectRegistry::instance().createTransition(id, 25);
        addClip(tl, TrackType::Video, 0, std::move(b));
        const QImage refA = render(*m_gpu, tl, 20), refB = render(*m_gpu, tl, 80);
        const QImage start = render(*m_gpu, tl, 38), mid = render(*m_gpu, tl, 50),
                     end = render(*m_gpu, tl, 62);
        QVERIFY(meanDiff(start, refA) < meanDiff(start, refB) * 0.5);
        QVERIFY(meanDiff(end, refB) < meanDiff(end, refA) * 0.5);
        QVERIFY(meanDiff(mid, refA) > 3 && meanDiff(mid, refB) > 3);
        QCOMPARE(maxDiff(mid, render(*m_gpu, tl, 50)), 0); // the same picture every time
        QVERIFY(meanGrey(mid) < 250);
        for (int f : {38, 44, 50, 56, 62})
            still(QStringLiteral("transition_%1_%2").arg(id).arg(f), render(*m_gpu, tl, f));
        still(QStringLiteral("transition_shot_a"), refA);
        still(QStringLiteral("transition_shot_b"), refB);
        m_gpu->setMediaPaths(m_baseMap);
    }

    // ---- Speed ----

    void timings1080p()
    {
        if (!gpuReady())
            QSKIP("no OpenGL");
        const QImage scene = duskScene(1920, 1080);
        const QString path = m_dir.filePath(QStringLiteral("scene1080.png"));
        QVERIFY(scene.save(path));
        auto map = std::make_shared<MediaPathMap>(*m_baseMap);
        map->insert(QStringLiteral("scene"), path);
        m_gpu->setMediaPaths(map);
        auto timeOf = [&](const QVector<EffectInstance>& fx) {
            sceneWith(fx, 0, 1920, 1080); // warm up (shader compile, upload)
            QElapsedTimer t;
            t.start();
            for (int i = 0; i < 5; ++i)
                sceneWith(fx, i, 1920, 1080);
            return t.elapsed() / 5.0;
        };
        const double plain = timeOf({});
        QString report
            = QStringLiteral("1080p frame incl. readback: plain %1 ms").arg(plain, 0, 'f', 0);
        for (const char* id :
            {fxid::AnamorphicFlare, fxid::LensWaterDrops, fxid::LensReflections}) {
            const double ms = timeOf({fxOf(id)});
            report += QStringLiteral(", %1 %2 ms").arg(QLatin1String(id)).arg(ms, 0, 'f', 0);
            // Software GL (xvfb) is slow: this only catches an effect that is wildly off.
            QVERIFY2(ms < plain + 4000, qPrintable(report));
        }
        qInfo("%s", qPrintable(report));
        m_gpu->setMediaPaths(m_baseMap);
    }
};

int main(int argc, char** argv)
{
    return glTestMain<TestShaderFx>(argc, argv);
}

#include "test_shaderfx.moc"
