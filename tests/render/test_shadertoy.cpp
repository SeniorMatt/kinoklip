// SPDX-License-Identifier: GPL-3.0-or-later
// The Shadertoy effect (GitHub issue 46): a shader pasted from shadertoy.com runs on the clip with
// Shadertoy's uniforms (iResolution, iTime, iMouse, iChannel0-3), its origin and its mistakes are
// harmless.
#include "RenderTestUtil.h"
#include "core/EffectRegistry.h"
#include "core/Generators.h"
#include "core/NodeRegistry.h"
#include "core/Serialization.h"
#include "core/ShadertoyShader.h"
#include "core/VideoEffectKeys.h"
#include "render/Compositor.h"

#include <QTemporaryDir>

using namespace kk;
using namespace kk::test;
using namespace kk::render;
namespace k = fxkeys;

class TestShadertoy : public QObject
{
    Q_OBJECT

    std::unique_ptr<Compositor> m_gpu;

    bool gpuReady() const { return m_gpu && m_gpu->isGpu(); }

    /// The picture (64 x 36) of a clip of @p colour with the shader @p code (and statics) on it.
    QImage run(const QColor& colour, const QString& code, int64_t frame = 0,
        const QVariantMap& values = {}, const QVariantMap& statics = {})
    {
        TimelineData tl = emptyTimeline(64, 36);
        addClip(tl, TrackType::Video, 0, solidClip(tl, Qt::black, 0, 30));
        ClipData fg = solidClip(tl, colour, 0, 30);
        EffectInstance e = EffectRegistry::instance().createEffect(QLatin1String(fxid::Shadertoy), 77);
        e.params.setStatic(k::ShadertoyCode, code);
        for (auto it = values.cbegin(); it != values.cend(); ++it)
            e.params.setBase(it.key(), it.value().toDouble());
        for (auto it = statics.cbegin(); it != statics.cend(); ++it)
            e.params.setStatic(it.key(), it.value());
        fg.effects.append(e);
        addClip(tl, TrackType::Video, 1, std::move(fg));
        return m_gpu->renderImage(snap(tl), frame);
    }

private slots:
    void initTestCase() { m_gpu = std::make_unique<Compositor>(); }
    void cleanupTestCase() { m_gpu.reset(); }

    void registryRowAndSavedWithTheProject()
    {
        const EffectDescriptor* d = EffectRegistry::instance().find(QLatin1String(fxid::Shadertoy));
        QVERIFY(d);
        QCOMPARE(d->name, QStringLiteral("Shadertoy"));
        QVERIFY(d->params.first().multiline);
        QCOMPARE(d->params.first().key, k::ShadertoyCode);
        QVERIFY(d->params.first().defStatic.toString().contains(QLatin1String("mainImage")));
        // The Compositing page lists every effect as a node.
        QVERIFY(NodeRegistry::instance().find(NodeRegistry::effectNodeType(QLatin1String(fxid::Shadertoy))));
        // The pasted text survives a save and a load.
        ClipData clip;
        clip.id = 5;
        clip.kind = ClipKind::Generator;
        clip.generator = generators::ColorBars;
        EffectInstance e = EffectRegistry::instance().createEffect(QLatin1String(fxid::Shadertoy), 9);
        const QString code = QStringLiteral("void mainImage(out vec4 c, in vec2 p){ c = vec4(1.0); }\n// \"quoted\" \xc3\xa9");
        e.params.setStatic(k::ShadertoyCode, code);
        clip.effects.append(e);
        const ClipData back = serialization::clipFromJson(serialization::clipToJson(clip));
        QCOMPARE(back.effects.size(), qsizetype(1));
        QCOMPARE(back.effects.first().params.staticValue(k::ShadertoyCode).toString(), code);
    }

    void composeKeepsTheTextAndAddsTheUniforms()
    {
        const QString code = QStringLiteral("void mainImage(out vec4 f, in vec2 p){ f = vec4(0.0); }");
        const QString glsl = shadertoy::compose(code);
        QVERIFY(glsl.contains(code));
        for (const char* name : {"iResolution", "iTime", "iTimeDelta", "iFrame", "iMouse", "iDate",
                 "iSampleRate", "iChannel0", "iChannel3", "iChannelResolution", "iChannelTime"})
            QVERIFY2(glsl.contains(QLatin1String(name)), name);
        QVERIFY(glsl.contains(QLatin1String("void main()")));
        QVERIFY(glsl.indexOf(QLatin1String("uniform")) < glsl.indexOf(code));
    }

    void iResolutionAndFragCoord()
    {
        if (!gpuReady())
            QSKIP("no OpenGL");
        // Red grows to the right with x / width; green with y / height from the bottom (origin
        // bottom-left like Shadertoy).
        const QImage img = run(Qt::black, QStringLiteral(
            "void mainImage(out vec4 f, in vec2 p){ vec2 uv = p / iResolution.xy; f = vec4(uv, 0.0, 1.0); }"));
        QVERIFY(!img.isNull());
        const Px left = px(img, 4, 18), right = px(img, 60, 18);
        const Px top = px(img, 32, 3), bottom = px(img, 32, 32);
        QVERIFY2(right.r > left.r + 150, "red must grow to the right");
        QVERIFY2(top.g > bottom.g + 100, "green grows upwards");
    }

    void iTimeFollowsTheClipAndTheSpeed()
    {
        if (!gpuReady())
            QSKIP("no OpenGL");
        const QString code = QStringLiteral(
            "void mainImage(out vec4 f, in vec2 p){ f = vec4(fract(iTime * 0.1), 0.0, 0.0, 1.0); }");
        const Px a = px(run(Qt::black, code, 0), 32, 18);
        const Px b = px(run(Qt::black, code, 25), 32, 18); // one second later at 25 fps: +0.1
        QVERIFY2(std::abs(a.r) <= 3, qPrintable(QString::number(a.r)));
        QVERIFY2(std::abs(b.r - 26) <= 4, qPrintable(QString::number(b.r)));
        const Px fast = px(run(Qt::black, code, 25, {{k::ShadertoySpeed, 2.0}}), 32, 18);
        QVERIFY2(std::abs(fast.r - 51) <= 5, qPrintable(QString::number(fast.r)));
    }

    void iMouseAndTheClipAsIChannel0()
    {
        if (!gpuReady())
            QSKIP("no OpenGL");
        const QString code = QStringLiteral(
            "void mainImage(out vec4 f, in vec2 p){ vec3 c = texture(iChannel0, p / iResolution.xy).rgb;"
            " f = vec4(c * 0.5 + vec3(iMouse.x / iResolution.x * 0.5, 0.0, 0.0), 1.0); }");
        const Px p = px(run(QColor(100, 100, 100), code, 0, {{k::ShadertoyMouseX, 100.0}}), 32, 18);
        QVERIFY2(std::abs(p.r - (50 + 127)) <= 4, qPrintable(QString::number(p.r)));
        QVERIFY2(std::abs(p.g - 50) <= 4, qPrintable(QString::number(p.g)));
    }

    void aPictureInIChannel1KeepsItsOrientation()
    {
        if (!gpuReady())
            QSKIP("no OpenGL");
        QTemporaryDir dir;
        QImage picture(16, 16, QImage::Format_RGB32); // top half red, bottom half blue
        for (int y = 0; y < 16; ++y)
            for (int x = 0; x < 16; ++x)
                picture.setPixel(x, y, y < 8 ? qRgb(255, 0, 0) : qRgb(0, 0, 255));
        const QString path = dir.filePath(QStringLiteral("two.png"));
        QVERIFY(picture.save(path));
        const QImage img = run(Qt::black,
            QStringLiteral("void mainImage(out vec4 f, in vec2 p){ f = texture(iChannel1, p / iResolution.xy); }"),
            0, {}, {{k::shadertoyChannel(1), path}});
        QVERIFY2(px(img, 32, 4).r > 200 && px(img, 32, 4).b < 60, "the picture's top is the top");
        QVERIFY2(px(img, 32, 31).b > 200 && px(img, 32, 31).r < 60, "the picture's bottom is the bottom");
    }

    void aShaderThatDoesNotCompileLeavesThePicture()
    {
        if (!gpuReady())
            QSKIP("no OpenGL");
        const Px p = px(run(QColor(90, 160, 220), QStringLiteral("void mainImage(out vec4 f, in vec2 p){ f = nonsense; }")), 32, 18);
        QVERIFY(std::abs(p.r - 90) <= 2 && std::abs(p.g - 160) <= 2 && std::abs(p.b - 220) <= 2);
        // An empty text as well.
        const Px q = px(run(QColor(90, 160, 220), QString()), 32, 18);
        QVERIFY(std::abs(q.r - 90) <= 2);
    }

    void theAlphaOfTheShaderIsTheAlphaOfTheResult()
    {
        if (!gpuReady())
            QSKIP("no OpenGL");
        // Alpha 0 shows the clip below (black) instead of the red; alpha 0.5 (premultiplied) half.
        const QColor below(0, 0, 0);
        const Px gone = px(run(QColor(200, 200, 200),
            QStringLiteral("void mainImage(out vec4 f, in vec2 p){ f = vec4(1.0, 0.0, 0.0, 0.0); }")), 32, 18);
        QVERIFY2(gone.r < 10 && gone.g < 10, "alpha 0 leaves nothing of the shader");
        const Px half = px(run(QColor(200, 200, 200),
            QStringLiteral("void mainImage(out vec4 f, in vec2 p){ f = vec4(0.5, 0.0, 0.0, 0.5); }")), 32, 18);
        QVERIFY2(std::abs(half.r - 127) <= 6, qPrintable(QString::number(half.r)));
        // The disintegrate shape of issue 46: `fragColor *= 0.0` on the outside.
        const Px cut = px(run(QColor(200, 200, 200), QStringLiteral(
            "void mainImage(out vec4 f, in vec2 p){ vec2 uv = p / iResolution.xy; if (uv.x > 0.5) { f *= 0.0; return; }"
            " f = texture(iChannel0, uv); }")), 60, 18);
        QVERIFY2(cut.r < 10, "the right half is transparent");
        Q_UNUSED(below);
    }

    void commonShadertoyCodeCompiles()
    {
        if (!gpuReady())
            QSKIP("no OpenGL");
        const QString code = QStringLiteral(
            "#version 300 es\n#extension GL_OES_standard_derivatives : enable\nprecision highp float;\n"
            "uniform vec3 iResolution;\nuniform float iTime;\nconst vec2 iChannelOffset[4] = vec2[4](vec2(0.),vec2(0.),vec2(0.),vec2(0.));\n"
            "#define K 0.5\n"
            "void mainImage(out vec4 f, in vec2 p){ float t = iGlobalTime / 3; if (t < 0 || t > 1) t = 0;"
            " vec2 uv = p / iChannelResolution[0].xy; f = vec4(texture2D(iChannel0, uv).rgb * 0.0 + vec3(K, iFrameRate / 100.0, float(iFrame)), 1.0); }");
        const Px p = px(run(QColor(100, 100, 100), code), 32, 18);
        QVERIFY2(std::abs(p.r - 127) <= 4, qPrintable(QString::number(p.r)));
        QVERIFY2(p.g > 40, "iFrameRate is set (25 / 100)");
    }

    void composeDropsWhatTheHostSupplies()
    {
        const QString glsl = shadertoy::compose(QStringLiteral("#version 300 es\nuniform float iTime;\nvoid mainImage(out vec4 f, in vec2 p){ f = vec4(0.0); }"));
        QVERIFY(!glsl.contains(QLatin1String("#version")));
        QCOMPARE(glsl.count(QLatin1String("uniform float iTime;")), 1);
        QVERIFY(glsl.contains(QLatin1String("iFrameRate")));
        QVERIFY(glsl.contains(QLatin1String("texture2D")));
    }

    void theDefaultShaderRuns()
    {
        if (!gpuReady())
            QSKIP("no OpenGL");
        const QImage img = run(QColor(200, 200, 200), shadertoy::defaultSource());
        QVERIFY(!img.isNull());
        const Px p = px(img, 32, 18);
        QVERIFY2(p.r != 200 || p.g != 200 || p.b != 200, "the default shader changes the picture");
    }
};

int main(int argc, char** argv)
{
    return kk::test::glTestMain<TestShadertoy>(argc, argv);
}

#include "test_shadertoy.moc"
