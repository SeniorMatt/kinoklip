// SPDX-License-Identifier: GPL-3.0-or-later
// The Shadertoy effect (GitHub issue 46): a shader pasted from shadertoy.com runs on the clip with
// Shadertoy's uniforms (iResolution, iTime, iMouse, iChannel0-3), its origin and its mistakes are
// harmless.
#include "RenderTestUtil.h"
#include "core/EffectRegistry.h"
#include "core/CompOps.h"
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
namespace co = kk::compops;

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
        addClip(tl, TrackType::Video, 0, solidClip(tl, Qt::black, 0, 500));
        ClipData fg = solidClip(tl, colour, 0, 500);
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
        QVERIFY(glsl.contains(QStringLiteral("void mainImage(inout vec4 f, in vec2 p){ f = vec4(0.0); }")));
        for (const char* name : {"iResolution", "iTime", "iTimeDelta", "iFrame", "iMouse", "iDate",
                 "iSampleRate", "iChannel0", "iChannel3", "iChannelResolution", "iChannelTime"})
            QVERIFY2(glsl.contains(QLatin1String(name)), name);
        QVERIFY(glsl.contains(QLatin1String("void main()")));
        QVERIFY(glsl.indexOf(QLatin1String("uniform")) < glsl.indexOf(QLatin1String("void mainImage")));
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

    void shadersThatNeverWriteTheAlphaStayOpaque()
    {
        if (!gpuReady())
            QSKIP("no OpenGL");
        // Issue 46, 1.16.7: the result started at alpha 0, so every shader that writes only the
        // colour (the usual case) vanished. Each pattern below worked in 1.16.6.
        const QStringList patterns {
            "void mainImage(out vec4 O, vec2 I){ O.rgb = vec3(0.8, 0.2, 0.1); }",
            "#define T iTime\n#define PI 3.1415926\nmat2 rot(float a){ return mat2(cos(a), -sin(a), sin(a), cos(a)); }\n"
            "void mainImage(out vec4 O, vec2 I){ vec2 uv = (I * 2.0 - iResolution.xy) / iResolution.y; O.rgb = vec3(0.8, 0.2, 0.1);"
            " O.rgb *= 0.5 + 0.5 * cos(T + uv.x + PI); O.rgb += 0.4; }",
            "void mainImage(out vec4 O, vec2 I){ O = vec4(0.0); O.rgb += vec3(0.8, 0.2, 0.1); O.a = 1.0; }",
            "float iFrameRateScale(float x){ return x; }\nvec4 iDateText(vec2 p){ return vec4(p, 0.0, 1.0); }\n"
            "void mainImage(out vec4 O, vec2 I){ O.rgb = vec3(0.8, 0.2, 0.1) * iFrameRateScale(1.0); }",
            "uniform float iFrameRate;\nuniform vec4 iDate;\nvoid mainImage(out vec4 O, vec2 I){ O.rgb = vec3(0.8, 0.2, 0.1); }",
            "void mainImage(out vec4 O, vec2 I){ O = vec4(0.8, 0.2, 0.1, 1.0); }"};
        for (const QString& code : patterns) {
            const Px p = px(run(QColor(30, 30, 30), code), 32, 18);
            QVERIFY2(p.r > 40, qPrintable(code));
        }
    }

    void theAlphaOfTheShaderIsTheAlphaOfTheResult()
    {
        if (!gpuReady())
            QSKIP("no OpenGL");
        // Alpha 0 shows the clip below (black) instead of the red; alpha 0.5 (premultiplied) half.
        const QColor below(0, 0, 0);
        const Px gone = px(run(QColor(200, 200, 200),
            QStringLiteral("void mainImage(out vec4 f, in vec2 p){ f = vec4(1.0, 0.0, 0.0, 0.0); }"), 0, {},
            {{k::ShadertoyAlpha, QStringLiteral("shader")}}), 32, 18);
        QVERIFY2(gone.r < 10 && gone.g < 10, "alpha 0 leaves nothing of the shader");
        const Px half = px(run(QColor(200, 200, 200),
            QStringLiteral("void mainImage(out vec4 f, in vec2 p){ f = vec4(0.5, 0.0, 0.0, 0.5); }"), 0, {},
            {{k::ShadertoyAlpha, QStringLiteral("shader")}}), 32, 18);
        QVERIFY2(std::abs(half.r - 127) <= 6, qPrintable(QString::number(half.r)));
        // The disintegrate shape of issue 46: `fragColor *= 0.0` on the outside.
        const Px cut = px(run(QColor(200, 200, 200), QStringLiteral(
            "void mainImage(out vec4 f, in vec2 p){ vec2 uv = p / iResolution.xy; if (uv.x > 0.5) { f *= 0.0; return; }"
            " f = texture(iChannel0, uv); }")), 60, 18);
        QVERIFY2(cut.r < 10, "the right half is transparent");
        Q_UNUSED(below);
    }

    // #46: rules of shadertoy.com, each with a value computed by hand.
    void theSiteShowsTheImageOpaque()
    {
        if (!gpuReady())
            QSKIP("no OpenGL");
        // Alpha is left-over data in most shaders there (a depth for a blur, say).
        const Px p = px(run(QColor(200, 200, 200), QStringLiteral(
            "void mainImage(out vec4 f, in vec2 p){ f = vec4(0.6, 0.4, 0.2, 0.1); }")), 32, 18);
        QVERIFY2(std::abs(p.r - 153) <= 3 && std::abs(p.g - 102) <= 3 && std::abs(p.b - 51) <= 3,
            qPrintable(QString::number(p.r)));
    }

    void variablesStartAtZeroAsInTheBrowser()
    {
        QCOMPARE(shadertoy::zeroInitialise(QStringLiteral(
                     "#define V vec3\nstruct S { float a; };\nfloat g, h = 1.;\n"
                     "float f(float x){ V v; for(float i;i<x;i++){ int n[2]; } return x; }"),
                     QStringLiteral("#define V vec3\n")),
            QStringLiteral("#define V vec3\nstruct S { float a; };\nfloat g=float(0), h = 1.;\n"
                           "float f(float x){ V v=V(0); for(float i=float(0);i<x;i++){ int n[2]; } return x; }"));
        if (!gpuReady())
            QSKIP("no OpenGL");
        const Px p = px(run(Qt::black, QStringLiteral(
            "void mainImage(out vec4 o, vec2 u){ float i, k = 0.2; for(o *= i; i < 3.; i++) o.r += k; o.a = 1.; }")), 32, 18);
        QVERIFY2(std::abs(p.r - 153) <= 3 && p.g <= 2, qPrintable(QString::number(p.r)));
    }

    void anAliasForVec4InMainImageCompiles()
    {
        if (!gpuReady())
            QSKIP("no OpenGL");
        // The reporter's log: "function `mainImage' parameter qualifiers don't match prototype".
        const QString buffer = QStringLiteral(
            "#define Q vec4\n#define F float\nvoid mainImage(out Q o, in vec2 p){ F x; o = Q(0.8, x, x, 1.0); }");
        const Px p = px(run(Qt::black,
            QStringLiteral("void mainImage(out vec4 f, in vec2 p){ f = texture(iChannel0, p / iResolution.xy); }"),
            0, {}, {{k::shadertoyBuffer(0), buffer}}), 32, 18);
        QVERIFY2(std::abs(p.r - 204) <= 3 && p.g <= 2, qPrintable(QString::number(p.r)));
    }

    void buffersHoldNegativeAndLargeValuesAndPingPong()
    {
        if (!gpuReady())
            QSKIP("no OpenGL");
        // A counts down from 0 (below zero), B = A * -100 (this frame's A), C = last frame's D,
        // D = this frame's B: at frame 2 A = -3, B = 300, C = D of frame 1 = 200, D = 300.
        const QVariantMap buffers {
            {k::shadertoyBuffer(0), "void mainImage(out vec4 o, vec2 p){ o = texelFetch(iChannel0, ivec2(p), 0) - vec4(1.0); }"},
            {k::shadertoyBuffer(1), "void mainImage(out vec4 o, vec2 p){ o = texture(iChannel0, p / iResolution.xy) * -100.0; }"},
            {k::shadertoyBuffer(2), "void mainImage(out vec4 o, vec2 p){ o = texelFetch(iChannel0, ivec2(p), 0); }"},
            {k::shadertoyBuffer(3), "void mainImage(out vec4 o, vec2 p){ o = texelFetch(iChannel0, ivec2(p), 0); }"},
            {k::shadertoyBinding(1, 0), "bufferA"}, {k::shadertoyBinding(2, 0), "bufferD"},
            {k::shadertoyBinding(3, 0), "bufferB"}, {k::shadertoyBinding(4, 0), "bufferC"},
            {k::shadertoyBinding(4, 1), "bufferD"}};
        const Px p = px(run(Qt::black, QStringLiteral(
            "void mainImage(out vec4 f, in vec2 p){ f = vec4(texelFetch(iChannel0, ivec2(p), 0).r / 400.0,"
            " texelFetch(iChannel1, ivec2(p), 0).r / 400.0, 0.0, 1.0); }"), 2, {}, buffers), 32, 18);
        QVERIFY2(std::abs(p.r - 127) <= 3 && std::abs(p.g - 191) <= 3, qPrintable(QString("%1 %2").arg(p.r).arg(p.g)));
    }

    void derivativesAndFragCoordPointUpwards()
    {
        if (!gpuReady())
            QSKIP("no OpenGL");
        const Px p = px(run(Qt::black, QStringLiteral(
            "void mainImage(out vec4 f, in vec2 p){ f = vec4(dFdy(p.y) * 0.5, gl_FragCoord.y / iResolution.y, 0.0, 1.0); }")), 32, 3);
        QVERIFY2(std::abs(p.r - 127) <= 3 && p.g > 200, qPrintable(QString("%1 %2").arg(p.r).arg(p.g)));
    }

    void anUnclickedMouseIsZero()
    {
        if (!gpuReady())
            QSKIP("no OpenGL");
        const Px p = px(run(Qt::black, QStringLiteral(
            "void mainImage(out vec4 f, in vec2 p){ f = vec4(iMouse.xy == vec2(0.0) ? 1.0 : 0.0, 0.0, 0.0, 1.0); }")), 32, 18);
        QVERIFY(p.r > 250);
    }

    void aLeftOverBufferThatIsNotReadCannotBreakTheImage()
    {
        if (!gpuReady())
            QSKIP("no OpenGL");
        const Px p = px(run(Qt::black, QStringLiteral("void mainImage(out vec4 f, in vec2 p){ f = vec4(0.8); }"), 0, {},
            {{k::shadertoyBuffer(0), "this does not compile"}}), 32, 18);
        QVERIFY2(std::abs(p.r - 204) <= 3, qPrintable(QString::number(p.r)));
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

    void theNodeHasOptionalInputsForIChannel1To3()
    {
        const NodeDescriptor* d = NodeRegistry::instance().find(NodeRegistry::effectNodeType(QLatin1String(fxid::Shadertoy)));
        QVERIFY(d);
        for (int i = 1; i <= 3; ++i) {
            const NodePort* port = d->input(nodeports::iChannel(i));
            QVERIFY2(port, "iChannel input");
            QVERIFY(!port->required);
            QCOMPARE(port->label, QStringLiteral("iChannel%1").arg(i));
        }
        QVERIFY(d->input(nodeports::Input) && d->input(nodeports::Mask));
        // Other effect nodes keep their two inputs.
        const NodeDescriptor* blur = NodeRegistry::instance().find(NodeRegistry::effectNodeType(QStringLiteral("gaussian_blur")));
        QVERIFY(blur && !blur->input(nodeports::iChannel(1)));
    }

    void aConnectedImageShowsUpInIChannel1()
    {
        if (!gpuReady())
            QSKIP("no OpenGL");
        Composition c = co::defaultComposition();
        quint64 in = 0;
        for (const CompNode& n : c.nodes)
            in = n.type == nodetypes::MediaIn ? n.id : in;
        const quint64 st = co::addNode(c, NodeRegistry::effectNodeType(QLatin1String(fxid::Shadertoy)), {});
        const quint64 bg = co::addNode(c, nodetypes::Background, {});
        QVERIFY(st && bg);
        c.node(bg)->params.setStatic(nodekeys::Color, QColor(0, 0, 255));
        c.node(st)->params.setStatic(k::ShadertoyCode, QStringLiteral(
            "void mainImage(out vec4 f, in vec2 p){ f = texture(iChannel1, p / iResolution.xy)"
            " + vec4(texture(iChannel0, p / iResolution.xy).r * 0.0); f.a = 1.0; }"));
        QCOMPARE(co::connect(c, in, 0, st, nodeports::Input), co::ConnectError::None);
        QCOMPARE(co::connect(c, bg, 0, st, nodeports::iChannel(1)), co::ConnectError::None);
        QCOMPARE(co::connect(c, st, 0, c.mediaOutId, nodeports::Input), co::ConnectError::None);
        TimelineData tl = emptyTimeline(64, 36);
        ClipData clip = solidClip(tl, QColor(255, 0, 0), 0, 30);
        clip.composition = c;
        addClip(tl, TrackType::Video, 0, clip);
        const Px p = px(m_gpu->renderImage(snap(tl), 0), 32, 18);
        QVERIFY2(p.b > 200 && p.r < 40, "the Background connected to iChannel1 is what the shader reads");
    }

    void aBufferIsDrawnBeforeTheImageAndRead()
    {
        if (!gpuReady())
            QSKIP("no OpenGL");
        const QImage img = run(QColor(200, 200, 200),
            QStringLiteral("void mainImage(out vec4 f, in vec2 p){ f = texture(iChannel0, p / iResolution.xy); }"), 0, {},
            {{k::shadertoyBuffer(0), QStringLiteral("void mainImage(out vec4 f, in vec2 p){ f = vec4(0.25, 0.5, 0.0, 1.0); }")},
                {k::shadertoyBinding(4, 0), QStringLiteral("bufferA")}});
        const Px p = px(img, 32, 18);
        QVERIFY2(std::abs(p.r - 64) <= 4 && std::abs(p.g - 128) <= 4 && p.b < 6,
            qPrintable(QStringLiteral("%1 %2 %3").arg(p.r).arg(p.g).arg(p.b)));
    }

    void aBufferThatReadsItselfSeesThePreviousFrame()
    {
        if (!gpuReady())
            QSKIP("no OpenGL");
        const QString image = QStringLiteral("void mainImage(out vec4 f, in vec2 p){ f = texture(iChannel0, p / iResolution.xy); f.a = 1.0; }");
        const QVariantMap statics {
            {k::shadertoyBuffer(0), QStringLiteral("void mainImage(out vec4 f, in vec2 p){ f = texture(iChannel0, p / iResolution.xy) + vec4(0.1, 0.0, 0.0, 1.0); }")},
            {k::shadertoyBinding(0, 0), QStringLiteral("bufferA")}, {k::shadertoyBinding(4, 0), QStringLiteral("bufferA")}};
        const Px f0 = px(run(Qt::black, image, 0, {}, statics), 32, 18);
        const Px f1 = px(run(Qt::black, image, 1, {}, statics), 32, 18);
        const Px f2 = px(run(Qt::black, image, 2, {}, statics), 32, 18);
        const Px f2again = px(run(Qt::black, image, 2, {}, statics), 32, 18);
        QVERIFY2(std::abs(f0.r - 26) <= 5, qPrintable(QString::number(f0.r)));
        QVERIFY2(std::abs(f1.r - 51) <= 6, qPrintable(QString::number(f1.r)));
        QVERIFY2(std::abs(f2.r - 77) <= 7, qPrintable(QString::number(f2.r)));
        QVERIFY2(std::abs(f2again.r - f2.r) <= 1, "drawing a frame again does not feed back again");
    }

    void aPastedExportFillsTheTabs()
    {
        const QString json = QStringLiteral(
            R"({"Shader":{"renderpass":[
              {"inputs":[],"outputs":[],"code":"float k = 1.0;","name":"Common","description":"","type":"common"},
              {"inputs":[{"id":257,"channel":0,"ctype":"buffer"}],"outputs":[{"id":257,"channel":0}],"code":"void mainImage(out vec4 f, in vec2 p){ f = vec4(k); }","name":"Buffer A","type":"buffer"},
              {"inputs":[{"id":257,"channel":1,"ctype":"buffer"},{"id":9,"channel":2,"ctype":"texture"}],"outputs":[],"code":"void mainImage(out vec4 f, in vec2 p){ f = texture(iChannel1, p); }","name":"Image","type":"image"}]}})");
        const shadertoy::Plan plan = shadertoy::makePlan(json, QString(), {}, {});
        QVERIFY(plan.error.isEmpty());
        QVERIFY(plan.common.contains(QLatin1String("float k")));
        QVERIFY(plan.used[0] && !plan.used[1] && plan.used[4]);
        QVERIFY(plan.code[4].contains(QLatin1String("iChannel1")));
        using S = shadertoy::Source;
        QCOMPARE(int(plan.source[0][0]), int(S::BufferA)); // feedback
        QCOMPARE(int(plan.source[4][1]), int(S::BufferA));
        QCOMPARE(int(plan.source[4][0]), int(S::Clip)); // not in the export: the default
        QCOMPARE(int(plan.source[4][2]), int(S::Picture2)); // a texture: the picture of that channel
        QCOMPARE(int(plan.source[0][1]), int(S::None));
        QVERIFY(!shadertoy::makePlan(QStringLiteral("{ not json"), QString(), {}, {}).error.isEmpty());
        // The Common code is in front of every pass.
        QVERIFY(shadertoy::composePass(plan.common, plan.code[0], false).contains(QLatin1String("float k = 1.0;")));
    }


    void aBufferStartsItsOwnFrameCountWhereTheBuffersStart()
    {
        if (!gpuReady())
            QSKIP("no OpenGL");
        // A feedback shader with start-up code (`iFrame == 0`), shown straight at frame 3 (a jump
        // of the playhead): the buffers are replayed from the first frame, so it is 0.2 + 3 * 0.1.
        const QString image = QStringLiteral("void mainImage(out vec4 f, in vec2 p){ f = texture(iChannel0, p / iResolution.xy); f.a = 1.0; }");
        const QVariantMap statics {
            {k::shadertoyBuffer(0), QStringLiteral(
                 "void mainImage(out vec4 f, in vec2 p){ if (iFrame == 0) { f = vec4(0.2, 0.0, 0.0, 1.0); return; }"
                 " f = texture(iChannel0, p / iResolution.xy) + vec4(0.1, 0.0, 0.0, 0.0); }")},
            {k::shadertoyBinding(0, 0), QStringLiteral("bufferA")}, {k::shadertoyBinding(4, 0), QStringLiteral("bufferA")}};
        const Px p = px(run(Qt::black, image, 3, {}, statics), 32, 18);
        QVERIFY2(std::abs(p.r - 128) <= 8, qPrintable(QString::number(p.r)));
        // Far from the start the shader starts afresh there (iFrame counts from the jump).
        const Px far = px(run(Qt::black, image, 400, {}, statics), 32, 18);
        QVERIFY2(std::abs(far.r - 51) <= 8, qPrintable(QString::number(far.r)));
    }

    void tabsWithoutBindingsReadTheBuffers()
    {
        if (!gpuReady())
            QSKIP("no OpenGL");
        // Pasted tab by tab, with no channel chosen: the Image reads Buffer A on iChannel0 and
        // Buffer A reads itself.
        const QVariantMap statics {
            {k::shadertoyBuffer(0), QStringLiteral(
                 "void mainImage(out vec4 f, in vec2 p){ f = texture(iChannel0, p / iResolution.xy) + vec4(0.0, 0.1, 0.0, 0.0); f.a = 1.0; }")}};
        const QString image = QStringLiteral("void mainImage(out vec4 f, in vec2 p){ f = texture(iChannel0, p / iResolution.xy); f.a = 1.0; }");
        const Px p = px(run(Qt::black, image, 2, {}, statics), 32, 18);
        QVERIFY2(std::abs(p.g - 77) <= 8, qPrintable(QString::number(p.g))); // 3 * 0.1
    }

    void aBufferReadsAnotherBuffer()
    {
        if (!gpuReady())
            QSKIP("no OpenGL");
        // B counts up (reads itself); A copies B (a later buffer: B of the frame before); the
        // Image shows A. At frame 2: B = 0.3, A shows B of frame 1 = 0.2.
        const QVariantMap statics {
            {k::shadertoyBuffer(0), QStringLiteral("void mainImage(out vec4 f, in vec2 p){ f = texture(iChannel0, p / iResolution.xy); f.a = 1.0; }")},
            {k::shadertoyBuffer(1), QStringLiteral("void mainImage(out vec4 f, in vec2 p){ f = texture(iChannel0, p / iResolution.xy) + vec4(0.1, 0.0, 0.0, 0.0); f.a = 1.0; }")},
            {k::shadertoyBinding(0, 0), QStringLiteral("bufferB")}, {k::shadertoyBinding(4, 0), QStringLiteral("bufferA")}};
        const QString image = QStringLiteral("void mainImage(out vec4 f, in vec2 p){ f = texture(iChannel0, p / iResolution.xy); f.a = 1.0; }");
        const Px p = px(run(Qt::black, image, 2, {}, statics), 32, 18);
        QVERIFY2(std::abs(p.r - 51) <= 8, qPrintable(QString::number(p.r)));
    }

    void anExportedShaderRunsFromTheImageTab()
    {
        if (!gpuReady())
            QSKIP("no OpenGL");
        const QString json = QStringLiteral(
            R"({"Shader":{"renderpass":[
              {"inputs":[{"id":10,"channel":0,"ctype":"buffer"}],"outputs":[{"id":10,"channel":0}],"code":"void mainImage(out vec4 f, in vec2 p){ f = texture(iChannel0, p / iResolution.xy) + vec4(0.1, 0.0, 0.0, 0.0); f.a = 1.0; }","name":"Buffer A","type":"buffer"},
              {"inputs":[{"id":10,"channel":0,"ctype":"buffer"}],"outputs":[],"code":"void mainImage(out vec4 f, in vec2 p){ f = texture(iChannel0, p / iResolution.xy); f.a = 1.0; }","name":"Image","type":"image"}]}})");
        const Px p = px(run(Qt::black, json, 1), 32, 18);
        QVERIFY2(std::abs(p.r - 51) <= 8, qPrintable(QString::number(p.r)));
        shadertoy::Tabs tabs;
        QVERIFY(shadertoy::importExport(json, &tabs));
        QVERIFY(tabs.buffers[0].contains(QLatin1String("0.1")));
        QCOMPARE(tabs.binding[4][0], QStringLiteral("bufferA"));
        QVERIFY(!shadertoy::importExport(QStringLiteral("{}"), &tabs));
    }

    void twoShadersInOneSessionDoNotAffectEachOther()
    {
        if (!gpuReady())
            QSKIP("no OpenGL");
        const QString image = QStringLiteral("void mainImage(out vec4 f, in vec2 p){ f = texture(iChannel0, p / iResolution.xy); f.a = 1.0; }");
        const auto stat = [](const QString& buffer) {
            return QVariantMap {{k::shadertoyBuffer(0), buffer},
                {k::shadertoyBinding(0, 0), QStringLiteral("bufferA")}, {k::shadertoyBinding(4, 0), QStringLiteral("bufferA")}};
        };
        const QString red = QStringLiteral("void mainImage(out vec4 f, in vec2 p){ f = texture(iChannel0, p / iResolution.xy) + vec4(0.1, 0.0, 0.0, 0.0); f.a = 1.0; }");
        const QString green = QStringLiteral("void mainImage(out vec4 f, in vec2 p){ f = texture(iChannel0, p / iResolution.xy) + vec4(0.0, 0.1, 0.0, 0.0); f.a = 1.0; }");
        // Shader one runs for three frames, then shader two takes its place: it starts clean.
        for (int f = 0; f < 4; ++f)
            run(Qt::black, image, f, {}, stat(red));
        const Px g = px(run(Qt::black, image, 4, {}, stat(green)), 32, 18);
        QVERIFY2(g.r < 6, qPrintable(QStringLiteral("the first shader's red is left: %1").arg(g.r)));
        QVERIFY2(std::abs(g.g - 128) <= 8, qPrintable(QString::number(g.g)));
        // Back to the first one: nothing of the second.
        const Px r = px(run(Qt::black, image, 5, {}, stat(red)), 32, 18);
        QVERIFY2(r.g < 6, qPrintable(QStringLiteral("the second shader's green is left: %1").arg(r.g)));
    }

    // #46: two different multi-buffer shaders one after the other in one session, with pixel
    // checks; neither shows anything of the other.
    void twoMultiBufferShadersInARow()
    {
        if (!gpuReady())
            QSKIP("no OpenGL");
        const QString read0 = QStringLiteral("void mainImage(out vec4 f, in vec2 p){ f = texture(iChannel0, p / iResolution.xy); f.a = 1.0; }");
        // Shader one: Buffer A fades towards red by half every frame (it reads itself).
        const QVariantMap one {
            {k::shadertoyBuffer(0), QStringLiteral("void mainImage(out vec4 f, in vec2 p){ f = mix(texture(iChannel0, p / iResolution.xy), vec4(1.0, 0.0, 0.0, 1.0), 0.5); }")},
            {k::shadertoyBinding(4, 0), QStringLiteral("bufferA")}};
        // Shader two: Buffer A is plain green, Buffer B fades towards A the same way, the Image
        // shows B (iChannel0 of B is itself, iChannel1 is A).
        const QVariantMap two {
            {k::shadertoyBuffer(0), QStringLiteral("void mainImage(out vec4 f, in vec2 p){ f = vec4(0.0, 1.0, 0.0, 1.0); }")},
            {k::shadertoyBuffer(1), QStringLiteral("void mainImage(out vec4 f, in vec2 p){ vec2 uv = p / iResolution.xy; f = mix(texture(iChannel0, uv), texture(iChannel1, uv), 0.5); f.a = 1.0; }")},
            {k::shadertoyBinding(1, 0), QStringLiteral("bufferB")}, {k::shadertoyBinding(1, 1), QStringLiteral("bufferA")},
            {k::shadertoyBinding(4, 0), QStringLiteral("bufferB")}};
        for (int f = 0; f < 6; ++f)
            run(Qt::black, read0, f, {}, one);
        const Px a = px(run(Qt::black, read0, 6, {}, one), 32, 18);
        QVERIFY2(a.r > 245 && a.g < 6 && a.b < 6, qPrintable(QStringLiteral("shader one: %1,%2,%3").arg(a.r).arg(a.g).arg(a.b)));
        for (int f = 0; f < 5; ++f)
            run(Qt::black, read0, f, {}, two);
        const Px b = px(run(Qt::black, read0, 5, {}, two), 32, 18);
        QVERIFY2(b.g > 245 && b.r < 6 && b.b < 6, qPrintable(QStringLiteral("shader two: %1,%2,%3").arg(b.r).arg(b.g).arg(b.b)));
        // And shader one again, from its start: no green from the other one.
        const Px c = px(run(Qt::black, read0, 1, {}, one), 32, 18);
        QVERIFY2(c.g < 6 && c.r > 150 && c.r < 220, qPrintable(QStringLiteral("shader one again: %1,%2,%3").arg(c.r).arg(c.g).arg(c.b)));
    }

    // #46: a jump a little forward carries on from the buffers' state (a shader that grows
    // from frame to frame is as far along as if it had played), instead of starting afresh.
    void aShortJumpForwardKeepsTheFeedback()
    {
        if (!gpuReady())
            QSKIP("no OpenGL");
        const QVariantMap statics {
            {k::shadertoyBuffer(0), QStringLiteral("void mainImage(out vec4 f, in vec2 p){ f = texture(iChannel0, p / iResolution.xy) + vec4(0.005, 0.0, 0.0, 0.0); f.a = 1.0; }")},
            {k::shadertoyBinding(4, 0), QStringLiteral("bufferA")}};
        const QString image = QStringLiteral("void mainImage(out vec4 f, in vec2 p){ f = texture(iChannel0, p / iResolution.xy); f.a = 1.0; }");
        run(Qt::black, image, 0, {}, statics);
        const Px p = px(run(Qt::black, image, 100, {}, statics), 32, 18);
        QVERIFY2(std::abs(p.r - 129) <= 8, qPrintable(QString::number(p.r))); // 101 steps of 0.005
    }

    // #46: a shader whose #defines use short names the host also uses still compiles.
    void definesDoNotReachTheHostCode()
    {
        if (!gpuReady())
            QSKIP("no OpenGL");
        const QString code = QStringLiteral(
            "#define alpha 0.25\n#define shaderColor O\n#define fragCoord U\n#define vUv uv\n"
            "#define R iResolution.xy\n#define clamp(a, b, c) a\n"
            "void mainImage(out vec4 O, in vec2 U){ O = vec4(0.0, 0.8, 0.0, 1.0); }");
        const Px p = px(run(Qt::black, code), 32, 18);
        QVERIFY2(p.g > 180, qPrintable(QString::number(p.g)));
    }

    void twoClipsWithTheSameShaderKeepTheirOwnBuffers()
    {
        if (!gpuReady())
            QSKIP("no OpenGL");
        // The buffer copies the clip (iChannel0 = Clip); the Image shows its half. Same text on
        // two clips: the left half is the red clip, the right half the blue one.
        const auto make = [](bool left) {
            QVariantMap m {{k::shadertoyBinding(0, 0), QStringLiteral("clip")}, {k::shadertoyBinding(4, 0), QStringLiteral("bufferA")},
                {k::ShadertoyAlpha, QStringLiteral("shader")}};
            m.insert(k::shadertoyBuffer(0), QStringLiteral("void mainImage(out vec4 f, in vec2 p){ f = texture(iChannel0, p / iResolution.xy); }"));
            m.insert(k::ShadertoyCode, QString::fromLatin1(left
                    ? "void mainImage(out vec4 f, in vec2 p){ vec2 uv = p / iResolution.xy; f = texture(iChannel0, uv); if (uv.x > 0.5) f = vec4(0.0); }"
                    : "void mainImage(out vec4 f, in vec2 p){ vec2 uv = p / iResolution.xy; f = texture(iChannel0, uv); if (uv.x < 0.5) f = vec4(0.0); }"));
            return m;
        };
        TimelineData tl = emptyTimeline(64, 36);
        addClip(tl, TrackType::Video, 0, solidClip(tl, Qt::black, 0, 30));
        const auto clipWith = [&](const QColor& colour, bool left) {
            ClipData c = solidClip(tl, colour, 0, 30);
            EffectInstance e = EffectRegistry::instance().createEffect(QLatin1String(fxid::Shadertoy), left ? 11 : 12);
            const QVariantMap m = make(left);
            for (auto it = m.cbegin(); it != m.cend(); ++it)
                e.params.setStatic(it.key(), it.value());
            c.effects.append(e);
            return c;
        };
        addClip(tl, TrackType::Video, 1, clipWith(QColor(255, 0, 0), true));
        addClip(tl, TrackType::Video, 2, clipWith(QColor(0, 0, 255), false));
        const QImage img = m_gpu->renderImage(snap(tl), 0);
        const Px l = px(img, 8, 18), r = px(img, 56, 18);
        QVERIFY2(l.r > 200 && l.b < 60, "left half: the red clip");
        QVERIFY2(r.b > 200 && r.r < 60, "right half: the blue clip");
    }

    void mouseFollowsTheSitesSigns()
    {
        ParamSet p;
        using M = std::array<float, 4>;
        QCOMPARE(shadertoy::mouseUniform(p, 0, 200, 100), (M {0, 0, 0, 0}));
        shadertoy::pointerDown(p, 5, 25, 50);
        QCOMPARE(shadertoy::mouseUniform(p, 5, 200, 100), (M {50, 50, 50, 50}));
        shadertoy::pointerMove(p, 6, 75, 80);
        // Held: xy follows, zw stays where it went down; w is positive on that frame only.
        QCOMPARE(shadertoy::mouseUniform(p, 6, 200, 100), (M {150, 80, 50, -50}));
        shadertoy::pointerUp(p);
        QCOMPARE(shadertoy::mouseUniform(p, 6, 200, 100), (M {150, 80, -50, -50}));
    }

    /// A shader that names its readers A to D after the channels, and its mainImage by a macro.
    void lettersNameTheBuffersOfEveryPass()
    {
        const QString common = QStringLiteral(
            "#define sqrt(a) clamp(sqrt(abs(a)), .1, 1e3)\n"
            "vec2 R;\n"
            "#define A(U) texture(iChannel0,(U)/R)\n"
            "#define B(U) texture(iChannel1,(U)/R)\n"
            "#define Main void mainImage(out vec4 Q, in vec2 U) { R = iResolution.xy;\n");
        const QString a = QStringLiteral("#define key(a) (texelFetch(iChannel1, ivec2(a, 0), 0).x > 0.)\n"
                                         "Main Q = vec4(0.2, 0., 0., 1.); }");
        const QString b = QStringLiteral("Main Q = vec4(0., A(U).r * 3., 0., 1.); }");
        const QString image = QStringLiteral("Main Q = B(U); }");
        const shadertoy::Plan plan = shadertoy::makePlan(image, common, {a, b}, {});
        QCOMPARE(plan.source[0][1], shadertoy::Source::None); // the keyboard of the site
        QCOMPARE(plan.source[1][0], shadertoy::Source::BufferA);
        QCOMPARE(plan.source[1][1], shadertoy::Source::BufferB);
        QCOMPARE(plan.source[4][1], shadertoy::Source::BufferB);
        if (!gpuReady())
            QSKIP("no OpenGL");
        const Px p = px(run(Qt::black, image, 0, {},
                            {{k::ShadertoyCommon, common}, {k::shadertoyBuffer(0), a},
                                {k::shadertoyBuffer(1), b}}),
            32, 18);
        QVERIFY2(p.g > 140 && p.g < 166 && p.r < 10, qPrintable(QString::number(p.g)));
    }

    void buffersSeeThePointerOnAStillFrame()
    {
        if (!gpuReady())
            QSKIP("no OpenGL");
        const QString buffer = QStringLiteral("void mainImage(out vec4 c, in vec2 p)"
                                              "{ c = vec4(iMouse.x / iResolution.x, 0., 0., 1.); }");
        const QString image = QStringLiteral("void mainImage(out vec4 c, in vec2 p)"
                                             "{ c = texture(iChannel0, p / iResolution.xy); }");
        for (const int x : {25, 75}) {
            const Px p = px(run(Qt::black, image, 3, {{k::ShadertoyMouseX, x}},
                                {{k::shadertoyBuffer(0), buffer}}),
                32, 18);
            QVERIFY2(std::abs(p.r - x * 255 / 100) < 5, qPrintable(QString::number(p.r)));
        }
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
