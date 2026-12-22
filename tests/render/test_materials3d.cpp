// SPDX-License-Identifier: GPL-3.0-or-later
// Spec 351, 352: shadows, the standard material and its maps, emission, the torus and Duplicate 3D.
#include "core/CompOps.h"
#include "core/NodeRegistry.h"
#include "render/CompScene3D.h"

#include <QElapsedTimer>
#include <QTest>

using namespace kk;
namespace co = kk::compops;
namespace s3 = kk::render::scene3d;
namespace k = kk::nodekeys;

namespace {

const QSize kSize(320, 180);

QImage draw(const s3::Scene& scene, s3::RenderOptions options = {},
    const s3::Camera& camera = s3::defaultCamera())
{
    options.samples = 1;
    return s3::rasterize(scene, camera, kSize, options, {});
}

int grey(const QImage& image, int x, int y)
{
    return qGray(image.pixel(x, y));
}

/// A wall (plane) with a small cube in front of it.
s3::Scene wall(s3::LightType type, bool shadows, float softness)
{
    s3::Scene scene;
    s3::Mesh plane = s3::makeShape(shapes3d::Plane, 1, 4, 4);
    scene.meshes << plane;
    s3::Mesh cube = s3::makeShape(shapes3d::Cube, 0.1, 1, 1);
    cube.model.translate(0, 0, 0.15f);
    scene.meshes << cube;
    // From above and in front: the cube's shadow falls below it.
    s3::Light light;
    light.type = type;
    light.model.translate(0, 0.3f, 0.45f);
    light.model.rotate(-45, 1, 0, 0);
    light.coneAngle = 60;
    light.shadows = shadows;
    light.softness = softness;
    scene.lights << light;
    return scene;
}

} // namespace

class TestMaterials3D : public QObject
{
    Q_OBJECT
private slots:
    void shadows_data()
    {
        QTest::addColumn<int>("type");
        QTest::newRow("directional") << int(s3::LightType::Directional);
        QTest::newRow("point") << int(s3::LightType::Point);
        QTest::newRow("spot") << int(s3::LightType::Spot);
    }

    void shadows()
    {
        QFETCH(int, type);
        const auto t = s3::LightType(type);
        const QImage open = draw(wall(t, false, 0));
        const QImage cast = draw(wall(t, true, 0));
        // Under the cube: dark with shadows.
        QVERIFY2(grey(open, 160, 138) > 100, qPrintable(QString::number(grey(open, 160, 138))));
        QVERIFY2(grey(cast, 160, 138) < 20, qPrintable(QString::number(grey(cast, 160, 138))));
        // Elsewhere nothing changes: no surface shades itself.
        for (const QPoint p : {QPoint(30, 138), QPoint(290, 40), QPoint(30, 20), QPoint(160, 90)})
            QVERIFY2(std::abs(grey(cast, p.x(), p.y()) - grey(open, p.x(), p.y())) <= 2,
                qPrintable(QStringLiteral("%1,%2: %3 and %4").arg(p.x()).arg(p.y())
                               .arg(grey(open, p.x(), p.y())).arg(grey(cast, p.x(), p.y()))));
        // A soft edge has steps between lit and shadowed.
        const QImage soft = draw(wall(t, true, 1));
        int between = 0;
        for (int y = 100; y < 175; ++y) {
            const int s = grey(soft, 160, y), full = grey(open, 160, y);
            between += s > full / 8 && s < full * 7 / 8;
        }
        QVERIFY2(between >= 4, qPrintable(QString::number(between)));
    }

    void shadowMapsAreKeptWhileOnlyTheCameraMoves()
    {
        s3::Scene scene = wall(s3::LightType::Point, true, 0.3f);
        const int64_t before = s3::shadowMapBuilds();
        (void)draw(scene);
        QCOMPARE(s3::shadowMapBuilds(), before + 6);
        s3::Camera camera = s3::defaultCamera();
        camera.model.translate(0.1f, 0, 0);
        (void)draw(scene, {}, camera);
        QCOMPARE(s3::shadowMapBuilds(), before + 6);
        scene.meshes[1].model.translate(0.02f, 0, 0);
        (void)draw(scene, {}, camera);
        QCOMPARE(s3::shadowMapBuilds(), before + 12);
    }

    void standardMaterialAndEmission()
    {
        s3::Scene scene;
        s3::Mesh ball = s3::makeShape(shapes3d::Sphere, 0.5, 48, 24);
        ball.material.color = {0.8f, 0.2f, 0.2f};
        ball.material.pbr = true;
        ball.material.roughness = 0.9f;
        scene.meshes << ball;
        s3::Light sun;
        sun.type = s3::LightType::Directional;
        scene.lights << sun;
        const QImage matt = draw(scene);
        // Head on the matt red ball keeps about its colour.
        const QColor centre = matt.pixelColor(160, 90);
        QVERIFY2(centre.red() > 170 && centre.green() < 100, qPrintable(centre.name()));
        scene.meshes[0].material.roughness = 0.15f;
        const QImage glossy = draw(scene);
        QVERIFY(glossy.pixelColor(160, 90).green() > centre.green() + 30); // the highlight
        scene.meshes[0].material.metallic = 1;
        const QImage metal = draw(scene);
        QVERIFY(metal.pixelColor(130, 90).red() < glossy.pixelColor(130, 90).red());
        // Emission shows in the dark, on both materials.
        for (bool pbr : {true, false}) {
            s3::Scene dark = scene;
            dark.lights[0].intensity = 0;
            dark.meshes[0].material.pbr = pbr;
            dark.meshes[0].material.emission = {0, 1, 0};
            QVERIFY(draw(dark).pixelColor(160, 90).green() > 240);
        }
    }

    void mapsChangeTheSurface()
    {
        s3::Scene scene;
        s3::Mesh plane = s3::makeShape(shapes3d::Plane, 1, 1, 1);
        scene.meshes << plane;
        s3::Light sun;
        sun.type = s3::LightType::Directional;
        sun.model.rotate(50, 0, 1, 0); // from the right
        scene.lights << sun;
        const int flat = grey(draw(scene), 160, 90);
        const auto picture = [](QRgb c) {
            QImage i(4, 4, QImage::Format_ARGB32_Premultiplied);
            i.fill(c);
            return i;
        };
        // A normal leaning right faces the light more; leaning left less.
        scene.meshes[0].normalImage = picture(qRgb(218, 128, 218));
        const int towards = grey(draw(scene), 160, 90);
        scene.meshes[0].normalImage = picture(qRgb(38, 128, 218));
        const int away = grey(draw(scene), 160, 90);
        QVERIFY2(towards > flat + 30 && away < flat - 30,
            qPrintable(QStringLiteral("%1 %2 %3").arg(away).arg(flat).arg(towards)));
        // A roughness / metalness picture: its blue turns the metal off.
        scene.meshes[0].normalImage = QImage();
        scene.meshes[0].material.pbr = true;
        scene.meshes[0].material.metallic = 1;
        scene.meshes[0].material.color = {1, 0.5f, 0};
        const QImage metal = draw(scene);
        scene.meshes[0].roughnessImage = picture(qRgb(0, 255, 0));
        QVERIFY(draw(scene) != metal);
    }

    void torusHasAHole()
    {
        s3::Scene scene;
        s3::Mesh ring = s3::makeShape(shapes3d::Torus, 0.6, 32, 12, 0.3);
        ring.model.rotate(90, 1, 0, 0);
        scene.meshes << ring;
        const QImage image = draw(scene);
        QCOMPARE(qAlpha(image.pixel(160, 90)), 0);
        QCOMPARE(qAlpha(image.pixel(160 + 82, 90)), 255); // the tube
    }

    void duplicateCopiesShareTheMesh()
    {
        Composition c;
        const quint64 cube = co::addNode(c, nodetypes::Shape3D, {});
        const quint64 copies = co::addNode(c, nodetypes::Duplicate3D, {});
        c.node(copies)->params.setBase(k::Copies3D, 4);
        c.node(copies)->params.setBase(k::OffsetX, 2);
        c.node(copies)->params.setBase(k::TranslateY, 1);
        co::connect(c, cube, 0, copies, nodeports::Scene1);
        const s3::Scene scene = s3::buildScene(c, copies, 0, kSize, QSizeF(kSize), 1.0);
        QCOMPARE(scene.meshes.size(), 4);
        for (int i = 0; i < 4; ++i) {
            QVERIFY((scene.meshes[i].model.column(3).toVector3D() - QVector3D(2.f * i, 1, 0)).length()
                < 1e-4f);
            QCOMPARE(scene.meshes[i].positions.constData(), scene.meshes[0].positions.constData());
        }
    }

    /// Not a limit: the cost of a lit frame with and without shadows, printed for the record.
    void measure()
    {
        s3::Scene scene = wall(s3::LightType::Directional, false, 0.3f);
        s3::Mesh ball = s3::makeShape(shapes3d::Sphere, 0.3, 64, 32);
        ball.material.pbr = true;
        ball.model.translate(0.25f, 0, 0.2f);
        scene.meshes << ball;
        for (bool shadows : {false, true}) {
            scene.lights[0].shadows = shadows;
            s3::RenderOptions options;
            options.samples = 2;
            QElapsedTimer timer;
            timer.start();
            for (int i = 0; i < 4; ++i) {
                s3::Camera camera = s3::defaultCamera();
                camera.model.translate(0.001f * i, 0, 0);
                QVERIFY(!s3::rasterize(scene, camera, QSize(1920, 1080), options, {}).isNull());
            }
            qInfo("1080p 2x2, shadows %d: %.1f ms per frame", shadows, timer.elapsed() / 4.0);
        }
    }
};

QTEST_MAIN(TestMaterials3D)
#include "test_materials3d.moc"
