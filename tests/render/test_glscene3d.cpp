// SPDX-License-Identifier: GPL-3.0-or-later
// Spec 371: the 3D scenes drawn by the graphics card against the software rasterizer, which is the
// reference. CI has software OpenGL only (llvmpipe), so the drawing is forced with KK_GPU3D=1.
//
// Tolerance: where the reference is flat (its 3x3 neighbourhood varies by at most 6 levels) at most
// 0.1 % of the pixels may differ by more than 4 levels (a sample on a crease between two shades
// may fall on the other side); over the whole picture (edges, shadow
// borders) at most 2 % may differ by more than 16 levels.
#include "RenderTestUtil.h"
#include "core/CompOps.h"
#include "core/NodeRegistry.h"
#include "render/CompScene3D.h"
#include "render/Compositor.h"
#include "render/GlApi.h"
#include "render/GlKit.h"
#include "render/GlScene3D.h"
#include "render/TimelineEval.h"

#include <QElapsedTimer>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QOffscreenSurface>
#include <QOpenGLContext>
#include <QTemporaryDir>
#include <QTest>

#include <cmath>
#include <memory>

using namespace kk;
using namespace kk::test;
namespace co = kk::compops;
namespace s3 = kk::render::scene3d;
namespace k = kk::nodekeys;

namespace {

const QSize kSize(320, 180);

struct Difference
{
    double flat = 0, all = 0; ///< shares of pixels over the tolerance
    int worstFlat = 0;
};

int channelDifference(QRgb a, QRgb b)
{
    return std::max({std::abs(qRed(a) - qRed(b)), std::abs(qGreen(a) - qGreen(b)),
        std::abs(qBlue(a) - qBlue(b)), std::abs(qAlpha(a) - qAlpha(b))});
}

Difference compare(const QImage& reference, const QImage& drawn)
{
    Difference d;
    int flat = 0, flatBad = 0, bad = 0;
    for (int y = 0; y < reference.height(); ++y) {
        for (int x = 0; x < reference.width(); ++x) {
            const QRgb a = reinterpret_cast<const QRgb*>(reference.constScanLine(y))[x];
            const QRgb b = reinterpret_cast<const QRgb*>(drawn.constScanLine(y))[x];
            const int diff = channelDifference(a, b);
            bad += diff > 16;
            bool isFlat = x > 0 && y > 0 && x + 1 < reference.width() && y + 1 < reference.height();
            for (int j = -1; j <= 1 && isFlat; ++j)
                for (int i = -1; i <= 1 && isFlat; ++i)
                    isFlat = channelDifference(a,
                                 reinterpret_cast<const QRgb*>(reference.constScanLine(y + j))[x + i])
                        <= 6;
            if (isFlat) {
                ++flat;
                flatBad += diff > 4;
                if (diff > 4 && flatBad % 8 == 1) // for the log of a failure
                    qInfo("flat %d,%d: %08x, card %08x", x, y, a, b);
                d.worstFlat = std::max(d.worstFlat, diff);
            }
        }
    }
    d.flat = double(flatBad) / std::max(1, flat);
    d.all = double(bad) / (double(reference.width()) * reference.height());
    return d;
}

bool visible(const QImage& image)
{
    for (int y = 0; y < image.height(); ++y)
        for (int x = 0; x < image.width(); ++x)
            if (qAlpha(image.pixel(x, y)))
                return true;
    return false;
}

QImage picture(QRgb c)
{
    QImage i(4, 4, QImage::Format_ARGB32_Premultiplied);
    i.fill(c);
    return i;
}

/// Coloured squares, a half see-through quarter and a hole.
QImage checker()
{
    QImage i(64, 64, QImage::Format_ARGB32);
    for (int y = 0; y < 64; ++y)
        for (int x = 0; x < 64; ++x)
            i.setPixel(x, y, (x / 8 + y / 8) % 2 ? qRgb(220, 60, 40) : qRgb(40, 90, 200));
    for (int y = 0; y < 32; ++y)
        for (int x = 0; x < 32; ++x)
            i.setPixel(x, y, qRgba(60, 200, 90, 128));
    for (int y = 40; y < 56; ++y)
        for (int x = 24; x < 40; ++x)
            i.setPixel(x, y, 0);
    return i.convertToFormat(QImage::Format_ARGB32_Premultiplied);
}

s3::Light light(s3::LightType type, float intensity = 1)
{
    s3::Light l;
    l.type = type;
    l.intensity = intensity;
    l.model.translate(0.3f, 0.4f, 0.8f);
    l.model.rotate(-25, 1, 0, 0);
    l.model.rotate(15, 0, 1, 0);
    return l;
}

s3::Mesh cube(float size = 0.4f)
{
    s3::Mesh m = s3::makeShape(shapes3d::Cube, size, 2, 2);
    m.model.rotate(30, 1, 1, 0);
    m.material.color = {0.8f, 0.7f, 0.3f};
    return m;
}

s3::Mesh ball(bool pbr)
{
    s3::Mesh m = s3::makeShape(shapes3d::Sphere, 0.6, 48, 24);
    m.material.color = {0.8f, 0.3f, 0.2f};
    m.material.specular = 0.8f;
    m.material.pbr = pbr;
    return m;
}

s3::Mesh card(const QImage& image, float z = 0)
{
    s3::Mesh m = s3::makePlane(0.8, 0.45);
    m.model.translate(0, 0, z);
    m.model.rotate(20, 0, 1, 0);
    m.textured = true;
    m.image = image;
    return m;
}

/// A wall with a small cube in front of it, lit from above.
s3::Scene wall(s3::LightType type, float softness)
{
    s3::Scene scene;
    scene.meshes << s3::makeShape(shapes3d::Plane, 1, 4, 4);
    s3::Mesh c = s3::makeShape(shapes3d::Cube, 0.12, 1, 1);
    c.model.translate(0.02f, 0, 0.15f);
    scene.meshes << c;
    s3::Light l;
    l.type = type;
    l.model.translate(0, 0.3f, 0.45f);
    l.model.rotate(-45, 1, 0, 0);
    l.coneAngle = 60;
    l.shadows = true;
    l.softness = softness;
    scene.lights << l;
    return scene;
}

struct Case
{
    s3::Scene scene;
    s3::Camera camera = s3::defaultCamera();
    s3::RenderOptions options;
};

Case caseNamed(const QString& name)
{
    Case c;
    s3::Scene& s = c.scene;
    c.options.samples = 2;
    if (name == "unlit") {
        s.meshes << cube();
    } else if (name == "lambert") {
        s.meshes << cube() << ball(false);
        s.meshes[0].model.translate(-0.5f, 0, 0);
        s.lights << light(s3::LightType::Ambient, 0.2f) << light(s3::LightType::Directional, 0.6f)
                 << light(s3::LightType::Point, 0.5f) << light(s3::LightType::Spot, 0.8f);
    } else if (name == "blinn") {
        s.meshes << ball(false);
        s.lights << light(s3::LightType::Directional);
        c.options.blinnPhong = true;
    } else if (name == "standard" || name == "metal") {
        s.meshes << ball(true);
        s.meshes[0].material.roughness = 0.25f;
        s.meshes[0].material.metallic = name == "metal" ? 1 : 0;
        s.meshes[0].material.emission = {0, 0.15f, 0.1f};
        s.lights << light(s3::LightType::Ambient, 0.15f) << light(s3::LightType::Point);
    } else if (name == "maps") {
        s.meshes << card(checker()) << ball(true);
        s.meshes[0].model.translate(-0.4f, 0, 0);
        s.meshes[1].model.translate(0.45f, 0, -0.2f);
        s.meshes[1].material.metallic = 1;
        s.meshes[1].roughnessImage = picture(qRgb(0, 120, 140));
        s.meshes[1].normalImage = picture(qRgb(180, 160, 230));
        s.meshes[1].emissiveImage = picture(qRgb(40, 200, 90));
        s.meshes[1].material.emission = {0.2f, 0.2f, 0.2f};
        s.meshes[0].normalImage = picture(qRgb(200, 128, 220));
        s.lights << light(s3::LightType::Directional);
    } else if (name == "picture") {
        s.meshes << card(checker());
    } else if (name == "repeat") {
        s.meshes << card(checker());
        for (QVector2D& uv : s.meshes[0].uvs)
            uv = uv * 2.5f - QVector2D(0.7f, 0.3f);
        s.meshes[0].material.repeat = true;
    } else if (name == "see-through") {
        s.meshes << cube(0.3f) << card(checker(), 0.25f) << card(checker(), -0.3f) << ball(false);
        s.meshes[3].model.translate(0.2f, 0, 0.1f);
        s.meshes[3].material.opacity = 0.4f;
        s.lights << light(s3::LightType::Ambient, 0.3f) << light(s3::LightType::Directional);
    } else if (name == "shadow directional") {
        s = wall(s3::LightType::Directional, 0);
    } else if (name == "shadow point") {
        s = wall(s3::LightType::Point, 0.3f);
    } else if (name == "shadow spot") {
        s = wall(s3::LightType::Spot, 1);
    } else if (name == "shadow through a hole") {
        s = wall(s3::LightType::Directional, 0.2f);
        s3::Mesh leaf = card(checker(), 0.2f);
        leaf.model.translate(-0.2f, 0.05f, 0);
        s.meshes[1] = leaf;
    } else if (name == "near clipping") {
        s3::Mesh floor = s3::makeShape(shapes3d::Plane, 6, 2, 2);
        floor.model.translate(0, -0.3f, 0);
        floor.model.rotate(-90, 1, 0, 0);
        s.meshes << floor << cube();
        s.lights << light(s3::LightType::Point);
    } else if (name == "orthographic") {
        s.meshes << cube() << ball(false);
        s.meshes[1].model.translate(0.6f, 0, 0);
        s.lights << light(s3::LightType::Directional);
        c.camera.orthographic = true;
    } else if (name == "4x4 torus") {
        s3::Mesh ring = s3::makeShape(shapes3d::Torus, 0.7, 48, 16, 0.3);
        ring.model.rotate(60, 1, 0, 0);
        s.meshes << ring;
        s.lights << light(s3::LightType::Directional);
        c.options.samples = 4;
    } else if (name == "lens") {
        s.meshes << cube(0.7f) << card(checker(), -0.4f);
        c.options.lensK1 = -0.2;
    }
    return c;
}

constexpr int kSide = 224, kBones = 60; ///< 50,176 vertices

/// A tall strip of kSide x kSide vertices on a chain of kBones bones that curls up and back.
QByteArray characterGltf()
{
    QByteArray data;
    QJsonArray views, accessors;
    const auto add = [&](const void* bytes, qsizetype size, int componentType, int count,
                         const char* type) {
        while (data.size() % 4)
            data += '\0';
        views << QJsonObject {{"buffer", 0}, {"byteOffset", int(data.size())},
            {"byteLength", int(size)}};
        data.append(static_cast<const char*>(bytes), size);
        accessors << QJsonObject {{"bufferView", int(views.size()) - 1},
            {"componentType", componentType}, {"count", count}, {"type", type}};
        return int(accessors.size()) - 1;
    };
    const float step = 1.0f / kBones;
    std::vector<float> pos, nor, weights;
    std::vector<quint8> joints;
    std::vector<quint32> indices;
    for (int y = 0; y < kSide; ++y) {
        for (int x = 0; x < kSide; ++x) {
            const float u = float(x) / (kSide - 1), v = float(y) / (kSide - 1);
            pos.insert(pos.end(), {(u - 0.5f) * 0.3f, v - 0.5f, 0.02f * std::sin(u * 9)});
            nor.insert(nor.end(), {0, 0, 1});
            const float bone = std::min(v * kBones, float(kBones) - 1.001f);
            const int a = int(bone), b = std::min(a + 1, kBones - 1);
            joints.insert(joints.end(), {quint8(a), quint8(b), 0, 0});
            weights.insert(weights.end(), {1 - (bone - a), bone - a, 0, 0});
            if (x + 1 < kSide && y + 1 < kSide) {
                const quint32 i = quint32(y * kSide + x);
                indices.insert(indices.end(),
                    {i, i + 1, i + kSide + 1, i, i + kSide + 1, i + kSide});
            }
        }
    }
    const int n = kSide * kSide;
    const int aPos = add(pos.data(), qsizetype(pos.size() * 4), 5126, n, "VEC3");
    const int aNor = add(nor.data(), qsizetype(nor.size() * 4), 5126, n, "VEC3");
    const int aJoints = add(joints.data(), qsizetype(joints.size()), 5121, n, "VEC4");
    const int aWeights = add(weights.data(), qsizetype(weights.size() * 4), 5126, n, "VEC4");
    const int aIndices = add(
        indices.data(), qsizetype(indices.size() * 4), 5125, int(indices.size()), "SCALAR");
    std::vector<float> inverse;
    for (int j = 0; j < kBones; ++j)
        inverse.insert(inverse.end(),
            {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0.5f - j * step, 0, 1});
    const int aInverse
        = add(inverse.data(), qsizetype(inverse.size() * 4), 5126, kBones, "MAT4");
    const float times[] = {0, 0.5f, 1};
    const int aTimes = add(times, sizeof times, 5126, 3, "SCALAR");
    const float half = float(std::sin(0.02)), full = float(std::cos(0.02));
    const float turns[] = {0, 0, 0, 1, 0, 0, half, full, 0, 0, 0, 1};
    const int aTurns = add(turns, sizeof turns, 5126, 3, "VEC4");

    QJsonArray nodes {QJsonObject {{"mesh", 0}, {"skin", 0}}};
    QJsonArray bones, channels;
    for (int j = 0; j < kBones; ++j) {
        QJsonObject node {{"translation", QJsonArray {0, j ? step : -0.5f, 0}}};
        if (j + 1 < kBones)
            node["children"] = QJsonArray {j + 2};
        nodes << node;
        bones << j + 1;
        channels << QJsonObject {{"sampler", 0},
            {"target", QJsonObject {{"node", j + 1}, {"path", "rotation"}}}};
    }
    return QJsonDocument(QJsonObject {
        {"asset", QJsonObject {{"version", "2.0"}}},
        {"scene", 0},
        {"scenes", QJsonArray {QJsonObject {{"nodes", QJsonArray {0, 1}}}}},
        {"nodes", nodes},
        {"skins", QJsonArray {QJsonObject {{"joints", bones}, {"inverseBindMatrices", aInverse}}}},
        {"meshes",
            QJsonArray {QJsonObject {{"primitives",
                QJsonArray {QJsonObject {{"attributes",
                                             QJsonObject {{"POSITION", aPos}, {"NORMAL", aNor},
                                                 {"JOINTS_0", aJoints}, {"WEIGHTS_0", aWeights}}},
                    {"indices", aIndices}}}}}}},
        {"animations",
            QJsonArray {QJsonObject {{"channels", channels},
                {"samplers",
                    QJsonArray {QJsonObject {{"input", aTimes}, {"output", aTurns}}}}}}},
        {"buffers",
            QJsonArray {QJsonObject {{"byteLength", int(data.size())},
                {"uri",
                    QString::fromLatin1(
                        "data:application/octet-stream;base64," + data.toBase64())}}}},
        {"bufferViews", views},
        {"accessors", accessors},
    })
        .toJson(QJsonDocument::Compact);
}

} // namespace

class TestGlScene3D : public QObject
{
    Q_OBJECT

    std::unique_ptr<QOpenGLContext> m_context;
    std::unique_ptr<QOffscreenSurface> m_surface;
    std::unique_ptr<render::GlKit> m_kit;
    std::unique_ptr<render::GlScene3D> m_scene;

    QImage gpu(const Case& c, QSize size = kSize)
    {
        const render::PooledTarget t = m_scene->render(
            *m_kit, c.scene, c.camera, size, c.options, {});
        if (!t)
            return {};
        QImage image(size, QImage::Format_ARGB32_Premultiplied);
        render::GlFunctions* gl = m_kit->gl();
        gl->glBindFramebuffer(GL_READ_FRAMEBUFFER, t->fbo);
        gl->glPixelStorei(GL_PACK_ALIGNMENT, 4);
        gl->glReadPixels(0, 0, size.width(), size.height(), render::bgraReadFormat(),
            GL_UNSIGNED_BYTE, image.bits());
        render::fixBgraReadback(image.bits(), qsizetype(size.width()) * size.height());
        return image;
    }

    static QImage cpu(const Case& c, QSize size = kSize)
    {
        s3::Drawing d {c.scene, c.camera, c.options};
        return s3::rasterizeDrawing(d, size, {});
    }

    void compareBoth(const Case& c)
    {
        const QImage reference = cpu(c);
        const int64_t before = render::GlScene3D::drawnCount();
        const QImage drawn = gpu(c);
        QVERIFY2(!drawn.isNull(), qPrintable(m_scene->lastRefusal()));
        QVERIFY(render::GlScene3D::drawnCount() > before);
        QVERIFY(visible(reference));
        const Difference d = compare(reference, drawn);
        if (d.flat > 0.001 || d.all > 0.02) {
            reference.save(QStringLiteral("cpu-%1.png").arg(QTest::currentDataTag()));
            drawn.save(QStringLiteral("gpu-%1.png").arg(QTest::currentDataTag()));
        }
        QVERIFY2(d.flat <= 0.001 && d.all <= 0.02,
            qPrintable(QStringLiteral("flat %1 % (worst %2), edges %3 %")
                           .arg(d.flat * 100).arg(d.worstFlat).arg(d.all * 100)));
    }

private slots:
    void initTestCase()
    {
        qputenv("KK_GPU3D", "1");
        QSurfaceFormat format;
        format.setVersion(3, 3);
        format.setProfile(QSurfaceFormat::CoreProfile);
        m_context = std::make_unique<QOpenGLContext>();
        m_context->setFormat(format);
        m_surface = std::make_unique<QOffscreenSurface>();
        m_surface->setFormat(format);
        m_surface->create();
        if (!m_context->create() || !m_context->makeCurrent(m_surface.get()))
            QSKIP("no OpenGL");
        m_kit = std::make_unique<render::GlKit>(m_context->extraFunctions());
        QString why;
        QVERIFY2(m_kit->initialize(&why), qPrintable(why));
        m_scene = std::make_unique<render::GlScene3D>();
    }

    void cleanupTestCase()
    {
        if (m_kit) {
            m_scene->destroy(*m_kit);
            m_kit->destroy();
        }
        m_scene.reset();
        m_kit.reset();
        m_context.reset();
        m_surface.reset();
    }

    void sameAsTheRasterizer_data()
    {
        QTest::addColumn<QString>("name");
        for (const char* name : {"unlit", "lambert", "blinn", "standard", "metal", "maps", "picture",
                 "repeat", "see-through", "shadow directional", "shadow point", "shadow spot",
                 "shadow through a hole", "near clipping", "orthographic", "4x4 torus", "lens"})
            QTest::newRow(name) << QString::fromLatin1(name);
    }

    void sameAsTheRasterizer()
    {
        QFETCH(QString, name);
        compareBoth(caseNamed(name));
        // A moved camera: from the cached buffers and shadow maps.
        Case c = caseNamed(name);
        c.camera.model.translate(0.05f, 0.02f, 0);
        compareBoth(c);
    }

    /// Extruded text and an imported model, built from nodes.
    void textAndModels()
    {
        Composition comp;
        const quint64 text = co::addNode(comp, nodetypes::Text3D, {});
        comp.node(text)->params.setBase(k::ExtrudeDepth, 0.15);
        comp.node(text)->params.setBase(k::BevelDepth, 0.03);
        comp.node(text)->params.setBase(k::BevelWidth, 0.02);
        comp.node(text)->params.setBase(k::RotateY, 30);
        QTemporaryDir tmp;
        checker().save(tmp.filePath("c.png"));
        QFile mtl(tmp.filePath("a.mtl"));
        QVERIFY(mtl.open(QIODevice::WriteOnly));
        mtl.write("newmtl m\nKd 1 1 1\nmap_Kd c.png\n");
        mtl.close();
        QFile obj(tmp.filePath("a.obj"));
        QVERIFY(obj.open(QIODevice::WriteOnly));
        obj.write("mtllib a.mtl\nv -1 -1 0\nv 1 -1 0\nv 1 1 0.5\nv -1 1 0\nvt 0 0\nvt 1 0\nvt 1 1\n"
                  "vt 0 1\nusemtl m\nf 1/1 2/2 3/3 4/4\n");
        obj.close();
        const quint64 model = co::addNode(comp, nodetypes::Model3D, {});
        comp.node(model)->params.setStatic(k::ModelPath, tmp.filePath("a.obj"));
        comp.node(model)->params.setBase(k::TranslateZ, -0.4);
        for (const quint64 node : {text, model}) {
            Case c;
            c.options.samples = 2;
            c.scene = s3::buildScene(comp, node, 0, kSize, QSizeF(kSize), 1.0);
            QVERIFY(!c.scene.meshes.isEmpty());
            c.scene.lights << light(s3::LightType::Ambient, 0.3f)
                           << light(s3::LightType::Directional);
            compareBoth(c);
        }
    }

    /// Spec 384: a skinned character with 50,000 vertices and 60 bones: the card and the
    /// rasterizer give the same moving picture, and its bones are quick to apply.
    void skinnedCharacter()
    {
        QTemporaryDir tmp;
        QFile file(tmp.filePath("character.gltf"));
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write(characterGltf());
        file.close();
        Composition comp;
        const quint64 node = co::addNode(comp, nodetypes::Model3D, {});
        comp.node(node)->params.setStatic(k::ModelPath, file.fileName());
        const auto at = [&](int frame) {
            Case c;
            c.options.samples = 1;
            c.scene = s3::buildScene(comp, node, frame, kSize, QSizeF(kSize), 1.0, 25.0);
            c.scene.lights << light(s3::LightType::Ambient, 0.3f)
                           << light(s3::LightType::Directional);
            return c;
        };
        const Case first = at(3);
        QVERIFY2(first.scene.errors.isEmpty(), qPrintable(first.scene.errors.join(' ')));
        QCOMPARE(first.scene.meshes.value(0).positions.size(), qsizetype(kSide) * kSide);
        compareBoth(first);
        const Case bent = at(12);
        compareBoth(bent);
        QVERIFY(gpu(first) != gpu(bent));

        // Frames that were not drawn before: bones, upload and drawing.
        QElapsedTimer clock;
        double bones = 0, card = 0;
        constexpr int kFrames = 8;
        for (int i = 0; i < kFrames; ++i) {
            clock.start();
            const Case c = at(14 + i);
            bones += clock.nsecsElapsed() / 1e6;
            clock.start();
            QVERIFY(!gpu(c).isNull());
            card += clock.nsecsElapsed() / 1e6;
        }
        clock.start();
        QVERIFY(!cpu(at(23)).isNull());
        const double soft = clock.nsecsElapsed() / 1e6;
        const QString times = QStringLiteral("per frame: scene with bones %1 ms, card path %2 ms, "
                                             "processor path (with bones) %3 ms")
                                  .arg(bones / kFrames)
                                  .arg(card / kFrames)
                                  .arg(soft);
        qInfo("%s", qPrintable(times));
        // Applying the bones alone must leave a frame at 25 fps plenty of time.
        QVERIFY2(bones / kFrames < 40, qPrintable(times));
    }

    void whatItCannotDrawIsRefused()
    {
        Case c;
        c.scene.meshes << card(checker()) << card(picture(qRgb(10, 200, 30)));
        QVERIFY(gpu(c).isNull());
        QVERIFY(m_scene->lastRefusal().contains("same place"));
        c = caseNamed("unlit");
        for (int i = 0; i < 9; ++i)
            c.scene.lights << light(s3::LightType::Point, 0.1f);
        QVERIFY(gpu(c).isNull());
        QVERIFY(m_scene->lastRefusal().contains("lights"));
        c = caseNamed("unlit");
        qputenv("KK_GPU3D", "0");
        QVERIFY(gpu(c).isNull());
        // Software OpenGL is left to the rasterizer unless asked for.
        qunsetenv("KK_GPU3D");
        const QString renderer = QString::fromLatin1(
            reinterpret_cast<const char*>(m_kit->gl()->glGetString(GL_RENDERER)));
        if (renderer.contains("llvmpipe"))
            QVERIFY(gpu(c).isNull());
        qputenv("KK_GPU3D", "1");
        QVERIFY(!gpu(c).isNull());
    }

    /// Through the compositor: a node's picture as a texture (not read back) and the 3D viewer.
    void throughTheCompositor()
    {
        Compositor gl;
        Compositor::Options options;
        options.forceCpu = true;
        Compositor soft(options);
        if (!gl.isGpu())
            QSKIP("no OpenGL");
        Composition comp = co::defaultComposition();
        const quint64 bg = co::addNode(comp, nodetypes::Background, {});
        comp.node(bg)->params.setStatic(k::Color, QColor(30, 200, 120, 160));
        const quint64 plane = co::addNode(comp, nodetypes::ImagePlane3D, {});
        comp.node(plane)->params.setBase(k::Size, 0.8);
        comp.node(plane)->params.setBase(k::RotateY, 25);
        co::connect(comp, bg, 0, plane, nodeports::Texture);
        const quint64 shape = co::addNode(comp, nodetypes::Shape3D, {});
        comp.node(shape)->params.setStatic(k::Shape, shapes3d::Cube);
        comp.node(shape)->params.setBase(k::Size, 0.3);
        comp.node(shape)->params.setBase(k::RotateY, 30);
        comp.node(shape)->params.setBase(k::TranslateZ, 0.3);
        const quint64 sun = co::addNode(comp, nodetypes::DirectionalLight, {});
        comp.node(sun)->params.setBase(k::RotateX, -30);
        const quint64 merge = co::addNode(comp, nodetypes::Merge3D, {});
        co::connect(comp, plane, 0, merge, nodeports::Scene1);
        co::connect(comp, shape, 0, merge, nodeports::Scene2);
        co::connect(comp, sun, 0, merge, nodeports::Scene3);
        const quint64 renderer = co::addNode(comp, nodetypes::Renderer3D, {});
        co::connect(comp, merge, 0, renderer, nodeports::Input);
        co::connect(comp, renderer, 0, comp.mediaOutId, nodeports::Input);
        TimelineData tl = emptyTimeline(kSize.width(), kSize.height());
        ClipData clip = solidClip(tl, QColor(0, 0, 0), 0, 50);
        clip.composition = comp;
        addClip(tl, TrackType::Video, 0, clip);
        const auto draw = [&](Compositor& on, quint64 node) {
            const RenderedFramePtr f = on.renderCompositionNode(snap(tl),
                                            tl.videoTracks[0].clips[0].id, node, 0, {},
                                            Quality::Full, OutputImage, nullptr, nullptr, 0)
                                           .get();
            return f && f->ok ? f->image.convertToFormat(QImage::Format_ARGB32_Premultiplied)
                              : QImage();
        };
        for (const quint64 node : {renderer, merge}) { // the render, then the viewer's orbit view
            const int64_t before = render::GlScene3D::drawnCount();
            const QImage a = draw(gl, node);
            QVERIFY(!a.isNull());
            QCOMPARE(render::GlScene3D::drawnCount(), before + 1);
            const QImage b = draw(soft, node);
            const Difference d = compare(b, a);
            QVERIFY2(d.flat <= 0.001 && d.all <= 0.02,
                qPrintable(QStringLiteral("flat %1 % (worst %2), edges %3 %")
                               .arg(d.flat * 100).arg(d.worstFlat).arg(d.all * 100)));
        }
    }
};

int main(int argc, char** argv)
{
    return kk::test::glTestMain<TestGlScene3D>(argc, argv);
}

#include "test_glscene3d.moc"
