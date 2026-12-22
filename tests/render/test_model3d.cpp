// SPDX-License-Identifier: GPL-3.0-or-later
// Spec 352: OBJ / MTL and glTF / GLB models: meshes, materials, pictures, the node tree,
// animation, and that damaged or unfriendly files are refused.
#include "core/CompOps.h"
#include "core/NodeRegistry.h"
#include "render/CompScene3D.h"
#include "render/Model3D.h"

#include <QDir>
#include <QFile>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QTest>

#include <cmath>

using namespace kk;
namespace co = kk::compops;
namespace m3 = kk::render::model3d;
namespace s3 = kk::render::scene3d;
namespace k = kk::nodekeys;

namespace {

QString write(const QDir& dir, const QString& name, const QByteArray& bytes)
{
    QFile f(dir.filePath(name));
    if (f.open(QIODevice::WriteOnly))
        f.write(bytes);
    return f.fileName();
}

QByteArray floats(std::initializer_list<float> v)
{
    return QByteArray(reinterpret_cast<const char*>(std::data(v)), qsizetype(v.size() * 4));
}

/// One triangle under a child node of a moved parent, the parent sliding right for a second.
/// @p vertexCount above 3 makes the accessor reach past its buffer.
QJsonObject triangleJson(int vertexCount = 3)
{
    QByteArray data = floats({0, 0, 0, 1, 0, 0, 0, 1, 0}); // 36 bytes: positions
    data += floats({0, 1});                                // times
    data += floats({0, 0, 0, 2, 0, 0});                    // translations
    const auto view = [](int offset, int length) {
        return QJsonObject {{"buffer", 0}, {"byteOffset", offset}, {"byteLength", length}};
    };
    const auto accessor = [](int view, int count, const char* type) {
        return QJsonObject {{"bufferView", view}, {"componentType", 5126}, {"count", count},
            {"type", type}};
    };
    return QJsonObject {
        {"asset", QJsonObject {{"version", "2.0"}}},
        {"scene", 0},
        {"scenes", QJsonArray {QJsonObject {{"nodes", QJsonArray {0}}}}},
        {"nodes",
            QJsonArray {QJsonObject {{"children", QJsonArray {1}}},
                QJsonObject {{"mesh", 0}, {"translation", QJsonArray {0, 3, 0}}}}},
        {"meshes",
            QJsonArray {QJsonObject {{"primitives",
                QJsonArray {QJsonObject {
                    {"attributes", QJsonObject {{"POSITION", 0}}}, {"material", 0}}}}}}},
        {"materials",
            QJsonArray {QJsonObject {{"pbrMetallicRoughness",
                QJsonObject {{"baseColorFactor", QJsonArray {1, 0, 0, 1}},
                    {"metallicFactor", 0.25}, {"roughnessFactor", 0.75}}}}}},
        {"buffers",
            QJsonArray {QJsonObject {{"byteLength", int(data.size())},
                {"uri",
                    QString::fromLatin1(
                        "data:application/octet-stream;base64," + data.toBase64())}}}},
        {"bufferViews", QJsonArray {view(0, 36), view(36, 8), view(44, 24)}},
        {"accessors",
            QJsonArray {accessor(0, vertexCount, "VEC3"), accessor(1, 2, "SCALAR"),
                accessor(2, 2, "VEC3")}},
        {"animations",
            QJsonArray {QJsonObject {
                {"channels",
                    QJsonArray {QJsonObject {{"sampler", 0},
                        {"target", QJsonObject {{"node", 0}, {"path", "translation"}}}}}},
                {"samplers", QJsonArray {QJsonObject {{"input", 1}, {"output", 2}}}}}}},
    };
}

QByteArray json(const QJsonObject& o)
{
    return QJsonDocument(o).toJson(QJsonDocument::Compact);
}

} // namespace

class TestModel3D : public QObject
{
    Q_OBJECT
private slots:
    void objWithMaterialsAndPicture()
    {
        QTemporaryDir tmp;
        const QDir dir(tmp.path());
        QImage red(4, 4, QImage::Format_RGB32);
        red.fill(Qt::red);
        QVERIFY(red.save(dir.filePath("red.png")));
        write(dir, "a.mtl",
            "newmtl painted\nKd 0.2 0.2 0.2\nmap_Kd -s 1 1 1 red.png\n"
            "newmtl glow\nKd 0 1 0\nKe 0 1 0\n");
        const QString obj = write(dir, "a.obj",
            "mtllib a.mtl\nv -1 -1 0\nv 1 -1 0\nv 1 1 0\nv -1 1 0\nvt 0 0\nvt 1 0\nvt 1 1\nvt 0 1\n"
            "usemtl painted\nf 1/1 2/2 3/3 4/4\nusemtl glow\nf -4 -3 -2\n");
        const m3::Model model = m3::read(obj);
        QVERIFY2(model.error.isEmpty(), qPrintable(model.error));
        QVERIFY(model.warnings.isEmpty());
        QCOMPARE(model.parts.size(), 2);
        QCOMPARE(model.min, QVector3D(-1, -1, 0));
        QCOMPARE(model.max, QVector3D(1, 1, 0));
        int textured = 0, glowing = 0;
        for (const m3::Part& p : model.parts) {
            textured += p.mesh.textured && p.mesh.image.pixel(0, 0) == qRgb(255, 0, 0);
            glowing += p.mesh.material.emission.y() > 0.5f;
            QCOMPARE(p.mesh.normals.value(0), QVector3D(0, 0, 1)); // computed
        }
        QCOMPARE(textured, 1);
        QCOMPARE(glowing, 1);
    }

    void gltfHierarchyMaterialAndAnimation()
    {
        QTemporaryDir tmp;
        const QString path = write(QDir(tmp.path()), "t.gltf", json(triangleJson()));
        const m3::Model model = m3::read(path);
        QVERIFY2(model.error.isEmpty(), qPrintable(model.error));
        QCOMPARE(model.parts.size(), 1);
        QCOMPARE(model.nodes.size(), 2);
        const s3::Material& material = model.parts[0].mesh.material;
        QVERIFY(material.pbr);
        QCOMPARE(material.metallic, 0.25f);
        QCOMPARE(material.roughness, 0.75f);
        QCOMPARE(material.color, QVector3D(1, 0, 0));
        // The child hangs 3 up; halfway through the second the parent is 1 to the right.
        QVERIFY((model.placements(0.5, true)[1].column(3).toVector3D() - QVector3D(1, 3, 0)).length()
            < 1e-4f);
        QVERIFY((model.placements(0.5, false)[1].column(3).toVector3D() - QVector3D(0, 3, 0)).length()
            < 1e-4f);
    }

    void glbWorksInTheScene()
    {
        QJsonObject o = triangleJson();
        const QByteArray uri = o["buffers"].toArray()[0].toObject()["uri"].toString().toLatin1();
        QByteArray bin = QByteArray::fromBase64(uri.mid(uri.indexOf(',') + 1));
        o["buffers"] = QJsonArray {QJsonObject {{"byteLength", int(bin.size())}}};
        QByteArray text = json(o);
        while (text.size() % 4)
            text += ' ';
        while (bin.size() % 4)
            bin += '\0';
        const auto u32 = [](quint32 v) { return QByteArray(reinterpret_cast<const char*>(&v), 4); };
        const QByteArray glb = "glTF" + u32(2) + u32(quint32(28 + text.size() + bin.size()))
            + u32(quint32(text.size())) + "JSON" + text + u32(quint32(bin.size()))
            + QByteArray("BIN\0", 4) + bin;
        QTemporaryDir tmp;
        const QString path = write(QDir(tmp.path()), "t.glb", glb);
        Composition c;
        const quint64 node = co::addNode(c, nodetypes::Model3D, {});
        c.node(node)->params.setStatic(k::ModelPath, path);
        const s3::Scene scene = s3::buildScene(c, node, 0, {320, 180}, {320, 180}, 1.0);
        QVERIFY2(scene.errors.isEmpty(), qPrintable(scene.errors.join(' ')));
        QCOMPARE(scene.meshes.size(), 1);
        // Fit to Size: one unit, in the middle.
        const QVector3D a = scene.meshes[0].model.map(scene.meshes[0].positions[0]);
        QVERIFY((a - QVector3D(-0.5f, -0.5f, 0)).length() < 1e-4f);
        // The next frame shares the arrays, so the drawing memory can know the scene again.
        const s3::Scene again = s3::buildScene(c, node, 0, {320, 180}, {320, 180}, 1.0);
        QCOMPARE(again.meshes[0].positions.constData(), scene.meshes[0].positions.constData());
    }

    void damagedAndUnfriendlyFilesAreRefused()
    {
        QTemporaryDir tmp;
        QDir dir(tmp.path());
        QVERIFY(dir.mkdir("in"));
        const QDir in(dir.filePath("in"));
        write(dir, "secret.mtl", "newmtl m\nKd 1 0 0\n");
        write(in, "near.mtl", "newmtl m\n");
        // Only files inside the model's folder.
        QVERIFY(!m3::resolveInFolder(in.path(), "near.mtl").isEmpty());
        for (const QString& bad : {QStringLiteral("../secret.mtl"), dir.filePath("secret.mtl"),
                 QStringLiteral("..\\secret.mtl"), QStringLiteral("file:near.mtl"), QString()})
            QVERIFY2(m3::resolveInFolder(in.path(), bad).isEmpty(), qPrintable(bad));
        const m3::Model escaping = m3::read(write(in, "e.obj",
            "mtllib ../secret.mtl\nv 0 0 0\nv 1 0 0\nv 0 1 0\nusemtl m\nf 1 2 3\n"));
        QVERIFY(!escaping.warnings.isEmpty());
        QCOMPARE(escaping.parts[0].mesh.material.color, QVector3D(1, 1, 1));
        // Faces that point nowhere are skipped.
        QVERIFY(!m3::read(write(in, "f.obj", "v 0 0 0\nf 1 2 3\nf 0 -9 99999999999\n"))
                     .error.isEmpty());
        // An accessor longer than its buffer, a file cut short, noise.
        const m3::Model past = m3::read(write(in, "p.gltf", json(triangleJson(300000))));
        QVERIFY(!past.error.isEmpty() && past.parts.isEmpty());
        const QByteArray whole = json(triangleJson());
        QVERIFY(!m3::read(write(in, "c.gltf", whole.left(whole.size() / 2))).error.isEmpty());
        QVERIFY(!m3::read(write(in, "n.glb", QByteArray(200, '\x7f'))).error.isEmpty());
        QVERIFY(!m3::read(in.filePath("missing.obj")).error.isEmpty());
        QVERIFY(!m3::read(write(in, "x.fbx", "x")).error.isEmpty());
        // The viewer says what is wrong.
        Composition c;
        const quint64 node = co::addNode(c, nodetypes::Model3D, {});
        c.node(node)->params.setStatic(k::ModelPath, in.filePath("missing.obj"));
        QCOMPARE(s3::buildScene(c, node, 0, {320, 180}, {320, 180}, 1.0).errors.size(), 1);
    }
};

QTEST_GUILESS_MAIN(TestModel3D)
#include "test_model3d.moc"
