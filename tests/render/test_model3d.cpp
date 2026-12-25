// SPDX-License-Identifier: GPL-3.0-or-later
// Spec 352: OBJ / MTL and glTF / GLB models: meshes, materials, pictures, the node tree,
// animation, and that damaged or unfriendly files are refused.
#include "core/CompOps.h"
#include "core/FileParams.h"
#include "core/NodeRegistry.h"
#include "pack/ProjectArchive.h"
#include "pack/ProjectPackage.h"
#include "render/CompScene3D.h"
#include "render/Model3D.h"

#include <meshoptimizer.h>
#ifdef KK_HAVE_DRACO
#include <draco/compression/encode.h>
#include <draco/mesh/triangle_soup_mesh_builder.h>
#endif

#include <QDir>
#include <QFile>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QTest>

#include <clocale>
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

/// Puts a glTF together piece by piece: each add() is a buffer view and its accessor.
struct Gltf
{
    QByteArray data;
    QJsonArray views, accessors;

    int view(const QByteArray& bytes)
    {
        while (data.size() % 4)
            data += '\0';
        views << QJsonObject {{"buffer", 0}, {"byteOffset", int(data.size())},
            {"byteLength", int(bytes.size())}};
        data += bytes;
        return int(views.size()) - 1;
    }
    int add(const QByteArray& bytes, int componentType, int count, const char* type,
        bool normalized = false)
    {
        QJsonObject a {{"bufferView", view(bytes)}, {"componentType", componentType},
            {"count", count}, {"type", type}};
        if (normalized)
            a["normalized"] = true;
        accessors << a;
        return int(accessors.size()) - 1;
    }
    int floatsAccessor(std::initializer_list<float> v, int components)
    {
        static const char* types[] = {"SCALAR", "VEC2", "VEC3", "VEC4"};
        return add(floats(v), 5126, int(v.size()) / components, types[components - 1]);
    }
    QJsonObject finish(QJsonObject root)
    {
        root["asset"] = QJsonObject {{"version", "2.0"}};
        root["buffers"] = QJsonArray {QJsonObject {{"byteLength", int(data.size())},
            {"uri",
                QString::fromLatin1("data:application/octet-stream;base64," + data.toBase64())}}};
        root["bufferViews"] = views;
        root["accessors"] = accessors;
        return root;
    }
};

QByteArray bytes(std::initializer_list<int> v)
{
    QByteArray out;
    for (int b : v)
        out += char(b);
    return out;
}

/// A skinned triangle with two bones (the second one the first's child) and one morph shape that
/// pulls the third corner towards the viewer (a sparse accessor). Three animations: the second
/// bone slides right and the shape comes in (linear), it jumps up (step), it eases forward (cubic).
QJsonObject skinnedJson(int sparseIndex = 2)
{
    Gltf g;
    const int pos = g.floatsAccessor({0, 0, 0, 1, 0, 0, 0, 1, 0}, 3);
    const int joints = g.add(bytes({0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0}), 5121, 3, "VEC4");
    const int weights = g.add(
        bytes({255, 0, 0, 0, 255, 0, 0, 0, 128, 128, 0, 0}), 5121, 3, "VEC4", true);
    const int inverse = g.add(floats({1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, //
                                  1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1}),
        5126, 2, "MAT4");
    const int indices = g.view(QByteArray(1, char(sparseIndex)));
    const int values = g.view(floats({0, 0, 4}));
    g.accessors << QJsonObject {{"componentType", 5126}, {"count", 3}, {"type", "VEC3"},
        {"sparse",
            QJsonObject {{"count", 1},
                {"indices", QJsonObject {{"bufferView", indices}, {"componentType", 5121}}},
                {"values", QJsonObject {{"bufferView", values}}}}}};
    const int shape = int(g.accessors.size()) - 1;
    const int one = g.floatsAccessor({0, 1}, 1);
    const int two = g.floatsAccessor({0, 1, 2}, 1);
    const int slide = g.floatsAccessor({0, 0, 0, 2, 0, 0}, 3);
    const int shapeIn = g.floatsAccessor({0, 1}, 1);
    const int jumps = g.floatsAccessor({0, 0, 0, 0, 3, 0, 0, 0, 0}, 3);
    const int eased = g.floatsAccessor(
        {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 2, 0, 0, 0}, 3);
    const auto channel = [](int sampler, int node, const char* path) {
        return QJsonObject {
            {"sampler", sampler}, {"target", QJsonObject {{"node", node}, {"path", path}}}};
    };
    const auto sampler = [](int input, int output, const char* how) {
        return QJsonObject {{"input", input}, {"output", output}, {"interpolation", how}};
    };
    return g.finish(QJsonObject {
        {"scene", 0},
        {"scenes", QJsonArray {QJsonObject {{"nodes", QJsonArray {0, 1}}}}},
        {"nodes",
            QJsonArray {QJsonObject {{"mesh", 0}, {"skin", 0},
                            {"translation", QJsonArray {5, 0, 0}}},
                QJsonObject {{"children", QJsonArray {2}}}, QJsonObject {}}},
        {"skins",
            QJsonArray {QJsonObject {
                {"joints", QJsonArray {1, 2}}, {"inverseBindMatrices", inverse}}}},
        {"meshes",
            QJsonArray {QJsonObject {{"primitives",
                QJsonArray {QJsonObject {
                    {"attributes",
                        QJsonObject {{"POSITION", pos}, {"JOINTS_0", joints},
                            {"WEIGHTS_0", weights}}},
                    {"targets", QJsonArray {QJsonObject {{"POSITION", shape}}}}}}}}}},
        {"animations",
            QJsonArray {
                QJsonObject {{"name", "slide"},
                    {"channels",
                        QJsonArray {channel(0, 2, "translation"), channel(1, 0, "weights")}},
                    {"samplers",
                        QJsonArray {sampler(one, slide, "LINEAR"),
                            sampler(one, shapeIn, "LINEAR")}}},
                QJsonObject {{"channels", QJsonArray {channel(0, 2, "translation")}},
                    {"samplers", QJsonArray {sampler(two, jumps, "STEP")}}},
                QJsonObject {{"channels", QJsonArray {channel(0, 2, "translation")}},
                    {"samplers", QJsonArray {sampler(one, eased, "CUBICSPLINE")}}}}},
    });
}

bool isNear(const QVector3D& a, const QVector3D& b)
{
    return (a - b).length() < 0.02f; // weights are stored in bytes
}

/// A quad whose numbers are small whole ones (KHR_mesh_quantization), packed with
/// EXT_meshopt_compression; the node and the texture transform give them their size again.
QJsonObject meshoptJson(int cut = 0)
{
    const short positions[] = {0, 0, 0, 0, 100, 0, 0, 0, 100, 100, 0, 0, 0, 100, 0, 0};
    std::vector<unsigned char> v(meshopt_encodeVertexBufferBound(4, 8));
    v.resize(meshopt_encodeVertexBuffer(v.data(), v.size(), positions, 4, 8));
    std::vector<unsigned char> i(meshopt_encodeIndexBufferBound(6, 4));
    unsigned int wide[] = {0, 1, 2, 2, 1, 3};
    i.resize(meshopt_encodeIndexBuffer(i.data(), i.size(), wide, 6));
    const QByteArray packedV(reinterpret_cast<const char*>(v.data()), qsizetype(v.size()));
    QByteArray data = packedV.left(packedV.size() - cut);
    const int second = int(data.size());
    data += QByteArray(reinterpret_cast<const char*>(i.data()), qsizetype(i.size()));
    const auto view = [](int offset, int length, int count, int stride, const char* mode) {
        return QJsonObject {{"buffer", 1}, {"byteLength", count * stride},
            {"extensions",
                QJsonObject {{"EXT_meshopt_compression",
                    QJsonObject {{"buffer", 0}, {"byteOffset", offset}, {"byteLength", length},
                        {"count", count}, {"byteStride", stride}, {"mode", mode}}}}}};
    };
    QJsonObject first = view(0, second, 4, 8, "ATTRIBUTES");
    first["byteStride"] = 8;
    return QJsonObject {
        {"asset", QJsonObject {{"version", "2.0"}}},
        {"extensionsRequired",
            QJsonArray {"KHR_mesh_quantization", "EXT_meshopt_compression"}},
        {"extensionsUsed", QJsonArray {"KHR_mesh_quantization", "EXT_meshopt_compression"}},
        {"scene", 0},
        {"scenes", QJsonArray {QJsonObject {{"nodes", QJsonArray {0}}}}},
        {"nodes",
            QJsonArray {QJsonObject {{"mesh", 0}, {"scale", QJsonArray {0.01, 0.01, 0.01}}}}},
        {"meshes",
            QJsonArray {QJsonObject {{"primitives",
                QJsonArray {QJsonObject {
                    {"attributes", QJsonObject {{"POSITION", 0}}}, {"indices", 1}}}}}}},
        // The fallback buffer is not there at all.
        {"buffers",
            QJsonArray {QJsonObject {{"byteLength", int(data.size())},
                            {"uri",
                                QString::fromLatin1("data:application/octet-stream;base64,"
                                    + data.toBase64())}},
                QJsonObject {{"byteLength", 56},
                    {"extensions",
                        QJsonObject {{"EXT_meshopt_compression",
                            QJsonObject {{"fallback", true}}}}}}}},
        {"bufferViews",
            QJsonArray {first, view(second, int(data.size()) - second, 6, 4, "TRIANGLES")}},
        {"accessors",
            QJsonArray {QJsonObject {{"bufferView", 0}, {"componentType", 5122}, {"count", 4},
                            {"type", "VEC3"}},
                QJsonObject {{"bufferView", 1}, {"componentType", 5125}, {"count", 6},
                    {"type", "SCALAR"}}}},
    };
}

/// A textured triangle in centimetres with Z up, sliding two metres along X in a second.
QByteArray fbxText()
{
    return R"fbx(; FBX 7.4.0 project file
FBXHeaderExtension:  {
    FBXVersion: 7400
}
GlobalSettings:  {
    Version: 1000
    Properties70:  {
        P: "UpAxis", "int", "Integer", "",2
        P: "UpAxisSign", "int", "Integer", "",1
        P: "FrontAxis", "int", "Integer", "",1
        P: "FrontAxisSign", "int", "Integer", "",-1
        P: "CoordAxis", "int", "Integer", "",0
        P: "CoordAxisSign", "int", "Integer", "",1
        P: "UnitScaleFactor", "double", "Number", "",1
    }
}
Objects:  {
    Geometry: 100, "Geometry::t", "Mesh" {
        Vertices: *9 {
            a: 0,0,0,100,0,0,0,0,100
        }
        PolygonVertexIndex: *3 {
            a: 0,1,-3
        }
        GeometryVersion: 124
        LayerElementUV: 0 {
            Version: 101
            Name: "UVMap"
            MappingInformationType: "ByPolygonVertex"
            ReferenceInformationType: "Direct"
            UV: *6 {
                a: 0,0,1,0,0,1
            }
        }
        Layer: 0 {
            Version: 100
            LayerElement:  {
                Type: "LayerElementUV"
                TypedIndex: 0
            }
        }
    }
    Model: 200, "Model::tri", "Mesh" {
        Version: 232
    }
    Material: 300, "Material::m", "" {
        Version: 102
        ShadingModel: "lambert"
        Properties70:  {
            P: "DiffuseColor", "Color", "", "A",0.5,0.5,0.5
        }
    }
    Texture: 400, "Texture::red", "" {
        FileName: "C:\\somewhere\\red.png"
        RelativeFilename: "red.png"
    }
    AnimationStack: 500, "AnimStack::slide", "" {
        Properties70:  {
            P: "LocalStop", "KTime", "Time", "",46186158000
            P: "ReferenceStop", "KTime", "Time", "",46186158000
        }
    }
    AnimationLayer: 600, "AnimLayer::base", "" {
    }
    AnimationCurveNode: 700, "AnimCurveNode::T", "" {
        Properties70:  {
            P: "d|X", "Number", "", "A",0
            P: "d|Y", "Number", "", "A",0
            P: "d|Z", "Number", "", "A",0
        }
    }
    AnimationCurve: 800, "AnimCurve::", "" {
        Default: 0
        KeyVer: 4008
        KeyTime: *2 {
            a: 0,46186158000
        }
        KeyValueFloat: *2 {
            a: 0,200
        }
        KeyAttrFlags: *1 {
            a: 4
        }
        KeyAttrDataFloat: *4 {
            a: 0,0,0,0
        }
        KeyAttrRefCount: *1 {
            a: 2
        }
    }
}
Connections:  {
    C: "OO",200,0
    C: "OO",100,200
    C: "OO",300,200
    C: "OP",400,300, "DiffuseColor"
    C: "OO",600,500
    C: "OO",700,600
    C: "OP",700,200, "Lcl Translation"
    C: "OP",800,700, "d|X"
}
)fbx";
}

#ifdef KK_HAVE_DRACO
/// One triangle compressed with Draco.
QJsonObject dracoJson(bool damaged = false)
{
    draco::TriangleSoupMeshBuilder builder;
    builder.Start(1);
    const int at = builder.AddAttribute(draco::GeometryAttribute::POSITION, 3, draco::DT_FLOAT32);
    const float corners[3][3] = {{0, 0, 0}, {1, 0, 0}, {0, 1, 0}};
    builder.SetAttributeValuesForFace(
        at, draco::FaceIndex(0), corners[0], corners[1], corners[2]);
    const std::unique_ptr<draco::Mesh> mesh = builder.Finalize();
    draco::EncoderBuffer buffer;
    draco::Encoder encoder;
    if (!mesh || !encoder.EncodeMeshToBuffer(*mesh, &buffer).ok())
        return {};
    QByteArray data(buffer.data(), qsizetype(buffer.size()));
    if (damaged)
        data.truncate(data.size() / 2);
    Gltf g;
    g.view(data);
    g.accessors << QJsonObject {{"componentType", 5126}, {"count", 3}, {"type", "VEC3"}};
    g.accessors << QJsonObject {{"componentType", 5123}, {"count", 3}, {"type", "SCALAR"}};
    const int id = int(mesh->attribute(at)->unique_id());
    return g.finish(QJsonObject {
        {"extensionsRequired", QJsonArray {"KHR_draco_mesh_compression"}},
        {"extensionsUsed", QJsonArray {"KHR_draco_mesh_compression"}},
        {"scene", 0},
        {"scenes", QJsonArray {QJsonObject {{"nodes", QJsonArray {0}}}}},
        {"nodes", QJsonArray {QJsonObject {{"mesh", 0}}}},
        {"meshes",
            QJsonArray {QJsonObject {{"primitives",
                QJsonArray {QJsonObject {{"attributes", QJsonObject {{"POSITION", 0}}},
                    {"indices", 1},
                    {"extensions",
                        QJsonObject {{"KHR_draco_mesh_compression",
                            QJsonObject {{"bufferView", 0},
                                {"attributes", QJsonObject {{"POSITION", id}}}}}}}}}}}}},
    });
}
#endif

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

    void bonesShapesAndAnimations()
    {
        QTemporaryDir tmp;
        const QString path = write(QDir(tmp.path()), "s.gltf", json(skinnedJson()));
        const auto model = m3::load(path);
        QVERIFY2(model->error.isEmpty(), qPrintable(model->error));
        QVERIFY(model->warnings.isEmpty());
        QCOMPARE(model->animations.size(), 3);
        QCOMPARE(model->skins.size(), 1);
        const auto corner = [&model](int animation, double seconds, int vertex, bool loop = true) {
            return m3::meshesAt(model, animation, seconds, loop)->at(0).positions.at(vertex);
        };
        // At rest the bones decide where the mesh is, not its node.
        QVERIFY(isNear(corner(-1, 0, 1), {1, 0, 0}));
        QCOMPARE(model->max, QVector3D(1, 1, 0));
        QVERIFY(isNear(corner(0, 0.5, 0), {0, 0, 0}));
        QVERIFY(isNear(corner(0, 0.5, 1), {2, 0, 0}));
        QVERIFY(isNear(corner(0, 0.5, 2), {0.5f, 1, 2})); // the shape, then half of each bone
        QVERIFY(isNear(corner(0, 0.25, 2), {0.25f, 1, 1})); // seeking backwards
        QVERIFY(isNear(corner(0, 1.25, 1), {1.5f, 0, 0})); // repeats
        QVERIFY(isNear(corner(0, 7, 1, false), {3, 0, 0})); // holds the end
        QVERIFY(isNear(corner(1, 0.9, 1), {1, 0, 0})); // step
        QVERIFY(isNear(corner(1, 1.5, 1), {1, 3, 0}));
        QVERIFY(isNear(corner(2, 0.5, 1), {1, 0, 1})); // cubic spline
        // The same moment again has the very same arrays.
        const auto first = m3::meshesAt(model, 0, 0.5, true);
        m3::meshesAt(model, 0, 0.75, true);
        QCOMPARE(m3::meshesAt(model, 0, 2.5, true)->at(0).positions.constData(),
            first->at(0).positions.constData());
        // A shape that replaces a corner that is not there is refused.
        const m3::Model bad = m3::read(write(QDir(tmp.path()), "b.gltf", json(skinnedJson(200))));
        QVERIFY(!bad.error.isEmpty() || !bad.warnings.isEmpty()
            || bad.parts[0].morphs[0].positions.isEmpty());
    }

    void animationControlsOfTheNode()
    {
        QTemporaryDir tmp;
        const QString path = write(QDir(tmp.path()), "s.gltf", json(skinnedJson()));
        Composition c;
        const quint64 node = co::addNode(c, nodetypes::Model3D, {});
        c.node(node)->params.setStatic(k::ModelPath, path);
        const auto x = [&](int frame) {
            const s3::Scene scene
                = s3::buildScene(c, node, frame, {320, 180}, {320, 180}, 1.0, 25.0);
            const s3::Mesh& m = scene.meshes.at(0);
            return m.model.map(m.positions.at(1)).x() + 0.5f; // Fit to Size centres on 0.5
        };
        QVERIFY(std::abs(x(0) - 1) < 1e-3f);
        QVERIFY(std::abs(x(31) - 1.48f) < 1e-3f);
        c.node(node)->params.setBase(k::AnimationOffset, 5);
        QVERIFY(std::abs(x(0) - 1.4f) < 1e-3f);
        c.node(node)->params.setBase(k::AnimationOffset, 0);
        c.node(node)->params.setBase(k::AnimationSpeed, 0.5);
        QVERIFY(std::abs(x(25) - 2) < 1e-3f);
        c.node(node)->params.setBase(k::AnimationSpeed, -1.0);
        QVERIFY(std::abs(x(6) - 2.52f) < 1e-3f);
        c.node(node)->params.setStatic(k::LoopAnimation, false);
        QVERIFY(std::abs(x(0) - 3) < 1e-3f);
        c.node(node)->params.setBase(k::AnimationSpeed, 1.0);
        QVERIFY(std::abs(x(100) - 3) < 1e-3f);
        c.node(node)->params.setStatic(k::AnimationClip, "99"); // the last one
        QVERIFY(std::abs(x(100) - 1) < 1e-3f);
        // By name, also when the number no longer fits.
        const auto model = m3::load(path);
        QCOMPARE(m3::animationIndex(*model, ""), 0);
        QCOMPARE(m3::animationIndex(*model, "3:slide"), 0);
        QCOMPARE(m3::animationIndex(*model, "slide"), 0);
        QCOMPARE(m3::animationIndex(*model, "2:"), 1);
        QCOMPARE(m3::animationIndex(*model, "7:gone"), 2);
        c.node(node)->params.setStatic(k::PlayAnimation, false);
        QVERIFY(std::abs(x(100) - 1) < 1e-3f);
    }

    void movedProjectFindsItsModel()
    {
        QTemporaryDir tmp;
        QDir dir(tmp.path());
        QVERIFY(dir.mkpath("old/models") && dir.mkpath("new/models"));
        TimelineData t;
        t.videoTracks.resize(1);
        t.videoTracks[0].clips.resize(1);
        t.videoTracks[0].clips[0].composition = Composition();
        Composition& c = *t.videoTracks[0].clips[0].composition;
        const quint64 node = co::addNode(c, nodetypes::Model3D, {});
        c.node(node)->params.setStatic(k::ModelPath, dir.filePath("old/models/a.gltf"));
        QVERIFY(fileparams::hasFileParams(t));
        fileparams::encodeForSave(t, QDir(dir.filePath("old")));
        write(QDir(dir.filePath("new/models")), "a.gltf", "{}");
        fileparams::decodeAfterLoad(t, QDir(dir.filePath("new")));
        QCOMPARE(t.videoTracks[0].clips[0].composition->node(node)->params
                     .staticValue(k::ModelPath).toString(),
            dir.filePath("new/models/a.gltf"));
    }

    void fbxWithAnimation()
    {
        QTemporaryDir tmp;
        const QDir dir(tmp.path());
        QImage red(4, 4, QImage::Format_RGB32);
        red.fill(Qt::red);
        QVERIFY(red.save(dir.filePath("red.png")));
        const m3::Model model = m3::read(write(dir, "a.fbx", fbxText()));
        QVERIFY2(model.error.isEmpty(), qPrintable(model.error));
        QVERIFY2(model.warnings.isEmpty(), qPrintable(model.warnings.join(' ')));
        QCOMPARE(model.parts.size(), 1);
        QCOMPARE(model.parts[0].mesh.indices.size(), 3);
        QVERIFY(model.parts[0].mesh.textured);
        // Centimetres with Z up become metres with Y up.
        QVERIFY(isNear(model.min, {0, 0, 0}));
        QVERIFY(isNear(model.max, {1, 1, 0}));
        QCOMPARE(model.animations.size(), 1);
        QVERIFY(std::abs(model.animations[0].duration - 1) < 0.01f);
        const auto moved = m3::posed(model, model.pose(0, 0.5)).at(0);
        QVERIFY(isNear(moved.model.map(moved.positions.at(0)), {1, 0, 0}));
        QVERIFY(!m3::read(write(dir, "cut.fbx", fbxText().left(300))).error.isEmpty()
            || m3::read(dir.filePath("cut.fbx")).parts.isEmpty());
    }

    void compressedModels()
    {
        QTemporaryDir tmp;
        const QDir dir(tmp.path());
        const m3::Model packed = m3::read(write(dir, "m.gltf", json(meshoptJson())));
        QVERIFY2(packed.error.isEmpty(), qPrintable(packed.error));
        QVERIFY(packed.warnings.isEmpty());
        QCOMPARE(packed.parts.size(), 1);
        QVERIFY(isNear(packed.min, {0, 0, 0}));
        QVERIFY(isNear(packed.max, {1, 1, 0}));
        QVERIFY(!m3::read(write(dir, "cut.gltf", json(meshoptJson(5)))).error.isEmpty());
#ifdef KK_HAVE_DRACO
        const m3::Model draco = m3::read(write(dir, "d.gltf", json(dracoJson())));
        QVERIFY2(draco.error.isEmpty(), qPrintable(draco.error));
        QCOMPARE(draco.parts.size(), 1);
        QCOMPARE(draco.parts[0].mesh.indices.size(), 3);
        QVERIFY(isNear(draco.max, {1, 1, 0}));
        QVERIFY(!m3::read(write(dir, "dd.gltf", json(dracoJson(true)))).error.isEmpty());
#endif
        QJsonObject basis = triangleJson();
        basis["extensionsRequired"] = QJsonArray {"KHR_texture_basisu"};
        const m3::Model refused = m3::read(write(dir, "k.gltf", json(basis)));
        QVERIFY(refused.error.contains("KHR_texture_basisu"));
    }

    void archiveTakesTheModelAlong()
    {
        QTemporaryDir tmp;
        QDir dir(tmp.path());
        QVERIFY(dir.mkpath("src/model/pics"));
        const QDir in(dir.filePath("src/model"));
        QImage red(4, 4, QImage::Format_RGB32);
        red.fill(Qt::red);
        QVERIFY(red.save(in.filePath("pics/red.png")));
        write(in, "a.mtl", "newmtl m\nmap_Kd pics/red.png\n");
        const QString obj = write(in, "a.obj",
            "mtllib a.mtl\nv 0 0 0\nv 1 0 0\nv 0 1 0\nusemtl m\nf 1 2 3\n");
        const QJsonObject project {{"nodes",
            QJsonArray {QJsonObject {{"statics", QJsonObject {{"modelPath", obj}}}}}}};
        const auto archived = pack::exportArchive(
            json(project), dir.filePath("src"), "p.kk", dir.filePath("out"), {});
        QVERIFY2(archived.status == pack::Status::Ok, qPrintable(archived.error));
        for (const char* file : {"out/Models/001/a.obj", "out/Models/001/a.mtl",
                 "out/Models/001/pics/red.png"})
            QVERIFY2(QFileInfo(dir.filePath(file)).isFile(), file);
    }

    void singleFileProjectCarriesTheModel()
    {
        QTemporaryDir tmp;
        QDir dir(tmp.path());
        QVERIFY(dir.mkpath("src/pics"));
        const QDir in(dir.filePath("src"));
        QImage red(4, 4, QImage::Format_RGB32);
        red.fill(Qt::red);
        QVERIFY(red.save(in.filePath("pics/red.png")));
        write(in, "a.mtl", "newmtl m\nmap_Kd pics/red.png\n");
        const QString obj = write(in, "a.obj",
            "mtllib a.mtl\nv 0 0 0\nv 1 0 0\nv 0 1 0\nusemtl m\nf 1 2 3\n");
        const QString linked = write(in, "p.kkproj",
            json(QJsonObject {{"nodes",
                QJsonArray {QJsonObject {{"statics", QJsonObject {{"modelPath", obj}}}}}}}));
        const QString single = dir.filePath("p.kinoklip");
        const auto packed = pack::packProject(linked, single);
        QVERIFY2(packed.status == pack::Status::Ok, qPrintable(packed.error));
        QVERIFY(packed.skipped.isEmpty());
        QVERIFY(QDir(in.path()).removeRecursively());

        const auto modelIn = [](const QByteArray& document) {
            return QJsonDocument::fromJson(document)
                .object()["nodes"]
                .toArray()[0]
                .toObject()["statics"]
                .toObject()["modelPath"]
                .toString();
        };
        const auto check = [&modelIn, &single] {
            QString error;
            const auto package = pack::ProjectPackage::open(single, false, &error);
            QVERIFY2(package, qPrintable(error));
            const QString path = modelIn(package->document());
            const m3::Model model = m3::read(path);
            QVERIFY2(model.error.isEmpty(), qPrintable(path + model.error));
            QVERIFY2(model.warnings.isEmpty(), qPrintable(model.warnings.join(' ')));
            QVERIFY(model.parts[0].mesh.textured);
        };
        check();
        // Compact keeps the files beside the model.
        const auto compacted = pack::compactProject(single);
        QVERIFY2(compacted.status == pack::Status::Ok, qPrintable(compacted.error));
        QVERIFY(compacted.removedMedia.isEmpty());
        check();
        QVERIFY(pack::verifyContainer(single).ok);
        const auto unpacked = pack::unpackProject(single, dir.filePath("out"));
        QVERIFY2(unpacked.status == pack::Status::Ok, qPrintable(unpacked.error));
        QFile project(unpacked.projectFile);
        QVERIFY(project.open(QIODevice::ReadOnly));
        const QString entry = modelIn(project.readAll());
        const m3::Model out = m3::read(QDir(dir.filePath("out")).filePath(entry));
        QVERIFY2(out.error.isEmpty(), qPrintable(entry + out.error));
        QVERIFY(out.parts[0].mesh.textured);
    }

    /// Spec 384: the numbers of a glTF file are read the same where decimals have a comma.
    void numbersUnderACommaLocale()
    {
        const QByteArray before(std::setlocale(LC_NUMERIC, nullptr));
        if (!std::setlocale(LC_NUMERIC, "de_DE.UTF-8") && !std::setlocale(LC_NUMERIC, "ru_RU.UTF-8"))
            QSKIP("no locale with a decimal comma");
        QTemporaryDir dir;
        const QByteArray positions = floats({0, 0, 0, 1, 0, 0, 0, 2, 0});
        // (No raw string literals here: moc loses its place in them.)
        QByteArray gltf = "{'asset':{'version':'2.0'},'scene':0,'scenes':[{'nodes':[0]}],"
                          "'nodes':[{'mesh':0,'rotation':[0,0,0.70710678,0.70710678],"
                          "'scale':[1.5,1.5,1.5]}],"
                          "'meshes':[{'primitives':[{'attributes':{'POSITION':0}}]}],"
                          "'buffers':[{'byteLength':36,'uri':'data:application/octet-stream;base64,"
            + positions.toBase64()
            + "'}],'bufferViews':[{'buffer':0,'byteLength':36}],"
              "'accessors':[{'bufferView':0,'componentType':5126,'count':3,'type':'VEC3'}]}";
        gltf.replace('\'', '"');
        const QString turned = write(QDir(dir.path()), "turned.gltf", gltf);
        const m3::Model model = m3::read(turned);
        std::setlocale(LC_NUMERIC, before.constData());
        QVERIFY2(model.error.isEmpty(), qPrintable(model.error));
        QVERIFY(std::abs(model.max.x() - model.min.x() - 3.0f) < 0.01f);
        QVERIFY(std::abs(model.max.y() - model.min.y() - 1.5f) < 0.01f);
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
