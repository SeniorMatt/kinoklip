// SPDX-License-Identifier: GPL-3.0-or-later
// Model3D implementation (spec 352). glTF parsing is cgltf (MIT, third_party/cgltf); buffers,
// pictures, bounds checks and the OBJ / MTL reader are Kinoklip's.
#include "render/Model3DRead.h"

#include "pack/EmbeddedMedia.h"

#include <QByteArray>

// cgltf reads numbers with atof(), which in a locale with a decimal comma (German, Russian...)
// stops at the dot: 0.7 became 0 and models lost their turns and sizes.
#define CGLTF_ATOF(str) QByteArray(str).toDouble()
#define CGLTF_IMPLEMENTATION
#include <cgltf.h>
#include <meshoptimizer.h>
#ifdef KK_HAVE_DRACO
#include <draco/compression/decode.h>
#endif

#include <QBuffer>
#include <QColor>
#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QImageReader>
#include <QQuaternion>
#include <QRegularExpression>
#include <QUrl>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <optional>

namespace kk::render::model3d {

namespace detail {

QString tr(const char* text)
{
    return QCoreApplication::translate("kk::Model3D", text);
}

std::optional<QByteArray> readFile(const QString& path)
{
    if (QFileInfo(path).isFile()) {
        QFile f(path);
        if (!f.open(QIODevice::ReadOnly) || f.size() > kMaxFileBytes)
            return std::nullopt;
        return f.read(kMaxFileBytes);
    }
    pack::RangeFile in; // a file stored in a single-file project
    if (!pack::mayBeEmbeddedPath(path) || !in.openPath(path) || in.size() > kMaxFileBytes)
        return std::nullopt;
    QByteArray out(qsizetype(in.size()), Qt::Uninitialized);
    if (in.read(0, out.data(), in.size()) != in.size())
        return std::nullopt;
    return out;
}

/// A picture from @p bytes, never larger than kMaxPictureSide, within the memory budget.
QImage decodePicture(const QByteArray& bytes, qint64& budget)
{
    QBuffer buffer;
    buffer.setData(bytes);
    if (!buffer.open(QIODevice::ReadOnly))
        return {};
    QImageReader reader(&buffer);
    reader.setDecideFormatFromContent(true);
    const QSize size = reader.size();
    if (!size.isValid() || size.width() > 16384 || size.height() > 16384)
        return {};
    if (size.width() > kMaxPictureSide || size.height() > kMaxPictureSide)
        reader.setScaledSize(size.scaled(kMaxPictureSide, kMaxPictureSide, Qt::KeepAspectRatio));
    QImage image = reader.read();
    if (image.isNull() || budget < image.sizeInBytes())
        return {};
    budget -= image.sizeInBytes();
    return image.convertToFormat(QImage::Format_ARGB32_Premultiplied);
}

} // namespace detail

using detail::decodePicture;
using detail::kMaxNodes;
using detail::kMaxPictureBytes;
using detail::readFile;
using detail::tr;

namespace {

constexpr qsizetype kMaxLine = 1 << 16;

float toDisplay(float linear)
{
    return std::pow(std::clamp(linear, 0.0f, 1.0f), 1.0f / 2.2f);
}

bool finite(const QVector3D& v)
{
    return std::isfinite(v.x()) && std::isfinite(v.y()) && std::isfinite(v.z());
}

/// Flat normals for a part that came without: each triangle gets corners of its own. @p from
/// receives the vertex each new corner was.
void flatNormals(scene3d::Mesh& m, QVector<quint32>* from = nullptr)
{
    QVector<QVector3D> positions, normals;
    QVector<QVector2D> uvs;
    QVector<quint32> indices;
    for (qsizetype i = 0; i + 2 < m.indices.size(); i += 3) {
        const QVector3D a = m.positions[m.indices[i]], b = m.positions[m.indices[i + 1]],
                        c = m.positions[m.indices[i + 2]];
        const QVector3D n = QVector3D::crossProduct(b - a, c - a).normalized();
        for (int j = 0; j < 3; ++j) {
            const quint32 v = m.indices[i + j];
            indices << quint32(positions.size());
            if (from)
                *from << v;
            positions << m.positions[v];
            normals << n;
            uvs << m.uvs[v];
        }
    }
    m.positions = positions;
    m.normals = normals;
    m.uvs = uvs;
    m.indices = indices;
}

// ---- OBJ / MTL ----

struct ObjMaterial
{
    scene3d::Material material;
    QImage colour, roughness, metalness, normal, emissive;
};

QVector3D vectorOf(const QList<QByteArray>& words)
{
    const auto at = [&words](int i) { return i < words.size() ? words[i].toFloat() : 0.f; };
    const QVector3D v(at(1), at(2), at(3));
    return finite(v) ? v : QVector3D();
}

/// The file name of a map_ line: what is left after its "-option value..." pairs.
QString mapName(const QByteArray& line)
{
    QList<QByteArray> words = line.simplified().split(' ');
    words.removeFirst();
    while (!words.isEmpty() && words.first().startsWith('-')) {
        const QByteArray option = words.takeFirst();
        bool number = false;
        int count = 0;
        while (words.size() > 1 && count < 3) {
            words.first().toFloat(&number);
            if (!number && words.first() != "on" && words.first() != "off")
                break;
            words.removeFirst();
            ++count;
        }
    }
    return QString::fromUtf8(words.join(' '));
}

void readMtl(const QString& path, const QString& folder, QHash<QByteArray, ObjMaterial>& out,
    qint64& budget, QStringList& warnings, QStringList& files)
{
    const auto data = readFile(path);
    if (!data) {
        warnings << tr("A material file could not be read.");
        return;
    }
    ObjMaterial* m = nullptr;
    QHash<QString, QImage> pictures;
    const auto picture = [&](const QByteArray& line) {
        const QString name = mapName(line);
        const auto it = pictures.constFind(name);
        if (it != pictures.constEnd())
            return *it;
        QImage image;
        const QString file = resolveInFolder(folder, name);
        if (!file.isEmpty())
            files << file;
        if (const auto bytes = file.isEmpty() ? std::nullopt : readFile(file))
            image = decodePicture(*bytes, budget);
        if (image.isNull())
            warnings << tr("A picture of the model could not be read: %1").arg(name);
        pictures.insert(name, image);
        return image;
    };
    for (const QByteArray& raw : data->split('\n')) {
        if (raw.size() > kMaxLine)
            continue;
        const QByteArray line = raw.trimmed();
        const QList<QByteArray> words = line.simplified().split(' ');
        const QByteArray key = words.value(0).toLower();
        if (key == "newmtl") {
            if (out.size() >= 1024)
                break;
            m = &out[line.mid(6).trimmed()];
            m->material.roughness = 1;
            continue;
        }
        if (!m)
            continue;
        const float value = words.value(1).toFloat();
        if (key == "kd") {
            m->material.color = vectorOf(words);
        } else if (key == "d" || key == "tr") {
            m->material.opacity = std::clamp(key == "d" ? value : 1 - value, 0.0f, 1.0f);
        } else if (key == "ks") {
            const QVector3D s = vectorOf(words);
            m->material.specular = std::clamp((s.x() + s.y() + s.z()) / 3, 0.0f, 1.0f);
        } else if (key == "ns") {
            m->material.shininess = std::clamp(value, 1.0f, 256.0f);
        } else if (key == "ke") {
            m->material.emission = vectorOf(words);
        } else if (key == "pr") {
            m->material.pbr = true;
            m->material.roughness = std::clamp(value, 0.04f, 1.0f);
        } else if (key == "pm") {
            m->material.pbr = true;
            m->material.metallic = std::clamp(value, 0.0f, 1.0f);
        } else if (key == "map_kd") {
            m->colour = picture(line);
        } else if (key == "map_ke") {
            m->emissive = picture(line);
            if (m->material.emission.isNull())
                m->material.emission = {1, 1, 1};
        } else if (key == "map_pr") {
            m->material.pbr = true;
            m->roughness = picture(line);
        } else if (key == "map_pm") {
            m->material.pbr = true;
            m->metalness = picture(line);
        } else if (key == "norm" || key == "map_kn") {
            m->normal = picture(line);
        }
    }
}

/// One picture with roughness in green and metalness in blue from the two of an MTL.
QImage roughMetal(const QImage& roughness, const QImage& metalness)
{
    if (roughness.isNull() && metalness.isNull())
        return {};
    const QSize size = roughness.isNull() ? metalness.size() : roughness.size();
    const QImage m = metalness.isNull() ? QImage() : metalness.scaled(size);
    QImage out(size, QImage::Format_ARGB32_Premultiplied);
    for (int y = 0; y < size.height(); ++y) {
        auto* line = reinterpret_cast<QRgb*>(out.scanLine(y));
        for (int x = 0; x < size.width(); ++x)
            line[x] = qRgb(255, roughness.isNull() ? 255 : qGray(roughness.pixel(x, y)),
                m.isNull() ? 255 : qGray(m.pixel(x, y)));
    }
    return out;
}

void readObj(const QByteArray& data, const QString& folder, Model& out)
{
    QVector<QVector3D> positions, normals;
    QVector<QVector2D> uvs;
    QHash<QByteArray, ObjMaterial> materials;
    qint64 budget = kMaxPictureBytes;
    struct Group
    {
        scene3d::Mesh mesh;
        QHash<QByteArray, quint32> corners; ///< by position / picture / normal index
        bool missingNormals = false;
    };
    QHash<QByteArray, int> byMaterial;
    std::vector<Group> groups;
    QByteArray current;
    qint64 triangles = 0;
    int libraries = 0;
    qsizetype from = 0;
    while (from < data.size()) {
        qsizetype to = data.indexOf('\n', from);
        if (to < 0)
            to = data.size();
        const QByteArray raw = data.mid(from, std::min(to - from, kMaxLine));
        from = to + 1;
        const QByteArray line = raw.trimmed();
        if (line.startsWith("v ")) {
            positions << vectorOf(line.simplified().split(' '));
        } else if (line.startsWith("vn ")) {
            normals << vectorOf(line.simplified().split(' '));
        } else if (line.startsWith("vt ")) {
            const QVector3D t = vectorOf(line.simplified().split(' '));
            uvs << QVector2D(t.x(), t.y());
        } else if (line.startsWith("mtllib ")) {
            if (++libraries > 16)
                continue;
            const QString file = resolveInFolder(folder, QString::fromUtf8(line.mid(7).trimmed()));
            if (file.isEmpty())
                out.warnings << tr("A material file could not be read.");
            else {
                out.files << file;
                readMtl(file, folder, materials, budget, out.warnings, out.files);
            }
        } else if (line.startsWith("usemtl ")) {
            current = line.mid(7).trimmed();
        } else if (line.startsWith("f ")) {
            const QList<QByteArray> words = line.simplified().split(' ');
            if (words.size() < 4 || words.size() > 1025)
                continue;
            auto found = byMaterial.constFind(current);
            if (found == byMaterial.constEnd()) {
                found = byMaterial.insert(current, int(groups.size()));
                groups.emplace_back();
            }
            Group& g = groups[size_t(*found)];
            QVector<quint32> face;
            bool bad = false;
            for (int w = 1; w < words.size() && !bad; ++w) {
                const QList<QByteArray> parts = words[w].split('/');
                const auto index = [&parts](int i, qsizetype count) {
                    const qint64 n = parts.value(i).toLongLong();
                    // 1 is the first; negative counts back from the last so far.
                    const qint64 at = n > 0 ? n - 1 : count + n;
                    return n != 0 && at >= 0 && at < count ? int(at) : -1;
                };
                const std::array<int, 3> key {index(0, positions.size()), index(1, uvs.size()),
                    index(2, normals.size())};
                if (key[0] < 0) {
                    bad = true;
                    break;
                }
                const QByteArray id(reinterpret_cast<const char*>(key.data()), sizeof(int) * 3);
                auto corner = g.corners.constFind(id);
                if (corner == g.corners.constEnd()) {
                    corner = g.corners.insert(id, quint32(g.mesh.positions.size()));
                    g.mesh.positions << positions[key[0]];
                    g.mesh.uvs << (key[1] >= 0 ? uvs[key[1]] : QVector2D());
                    g.mesh.normals << (key[2] >= 0 ? normals[key[2]].normalized() : QVector3D(0, 0, 1));
                }
                if (key[2] < 0)
                    g.missingNormals = true;
                face << *corner;
            }
            if (bad)
                continue;
            triangles += face.size() - 2;
            if (triangles > kMaxTriangles) {
                out.error = tr("The model has too many triangles (more than a million).");
                return;
            }
            for (int i = 2; i < face.size(); ++i)
                g.mesh.indices << face[0] << face[i - 1] << face[i];
        }
    }
    for (auto it = byMaterial.cbegin(); it != byMaterial.cend(); ++it) {
        Group& g = groups[size_t(it.value())];
        if (g.mesh.indices.isEmpty())
            continue;
        if (g.missingNormals)
            flatNormals(g.mesh);
        const ObjMaterial m = materials.value(it.key());
        g.mesh.material = m.material;
        g.mesh.material.repeat = true;
        // A picture replaces the colour in most files; exporters often leave Kd grey or black.
        if (!m.colour.isNull()) {
            g.mesh.image = m.colour;
            g.mesh.textured = true;
            g.mesh.material.color = {1, 1, 1};
        }
        g.mesh.roughnessImage = roughMetal(m.roughness, m.metalness);
        if (!m.roughness.isNull())
            g.mesh.material.roughness = 1;
        if (!m.metalness.isNull())
            g.mesh.material.metallic = 1;
        g.mesh.normalImage = m.normal;
        g.mesh.emissiveImage = m.emissive;
        out.parts << Part {-1, g.mesh};
    }
}

// ---- glTF ----

struct CgltfFree
{
    void operator()(cgltf_data* d) const { cgltf_free(d); }
};

/// The bytes of a data: URI; empty when it is not a base64 one.
QByteArray dataUri(const char* uri)
{
    const QByteArray all(uri);
    const qsizetype comma = all.indexOf(',');
    if (!all.startsWith("data:") || comma < 0 || !all.left(comma).endsWith(";base64"))
        return {};
    return QByteArray::fromBase64(all.mid(comma + 1));
}

QString uriName(const char* uri)
{
    return QUrl::fromPercentEncoding(QByteArray(uri));
}

/// @p count elements of @p element bytes, @p stride apart from @p offset, lie inside @p v.
bool viewFits(const cgltf_buffer_view* v, cgltf_size offset, cgltf_size stride, cgltf_size element,
    cgltf_size count)
{
    if (!v || !v->buffer || (!v->data && !v->buffer->data) || stride > 4096)
        return false;
    // A decompressed view (v->data) has its own bytes; others lie inside their buffer.
    if (!v->data && (v->offset > v->buffer->size || v->size > v->buffer->size - v->offset))
        return false;
    if (offset > v->size)
        return false;
    return count == 0
        || (element <= v->size - offset
            && (stride == 0 || (count - 1) <= (v->size - offset - element) / stride));
}

/// Every element of @p a (and of its sparse replacements) can be read.
bool accessorFits(const cgltf_accessor* a, qint64 maxCount)
{
    if (!a || a->count > cgltf_size(maxCount))
        return false;
    const cgltf_size element = cgltf_calc_size(a->type, a->component_type);
    if (element == 0)
        return false;
    if (a->buffer_view) {
        if (!viewFits(a->buffer_view, a->offset, a->stride, element, a->count))
            return false;
    } else if (!a->is_sparse) {
        return false;
    }
    if (!a->is_sparse)
        return true;
    const cgltf_accessor_sparse& s = a->sparse;
    const cgltf_size width = cgltf_component_size(s.indices_component_type);
    if (s.count > a->count || width == 0
        || (s.indices_component_type != cgltf_component_type_r_8u
            && s.indices_component_type != cgltf_component_type_r_16u
            && s.indices_component_type != cgltf_component_type_r_32u)
        || !viewFits(s.indices_buffer_view, s.indices_byte_offset, width, width, s.count)
        || !viewFits(s.values_buffer_view, s.values_byte_offset, a->stride, element, s.count))
        return false;
    const cgltf_buffer_view* v = s.indices_buffer_view;
    const uint8_t* at = cgltf_buffer_view_data(v) + s.indices_byte_offset;
    for (cgltf_size i = 0; i < s.count; ++i, at += width) {
        quint32 index = 0;
        std::memcpy(&index, at, width); // glTF is little-endian, as are our machines
        if (index >= a->count)
            return false;
    }
    return true;
}

QVector<float> floatsOf(const cgltf_accessor* a, qint64 maxCount, int components)
{
    if (!accessorFits(a, maxCount) || int(cgltf_num_components(a->type)) != components)
        return {};
    QVector<float> out(qsizetype(a->count) * components);
    if (cgltf_accessor_unpack_floats(a, out.data(), cgltf_size(out.size())) != cgltf_size(out.size()))
        return {};
    for (float& f : out)
        if (!std::isfinite(f))
            f = 0;
    return out;
}

QVector<QVector3D> vectorsOf(const QVector<float>& f)
{
    QVector<QVector3D> out(f.size() / 3);
    for (qsizetype i = 0; i < out.size(); ++i)
        out[i] = QVector3D(f[i * 3], f[i * 3 + 1], f[i * 3 + 2]);
    return out;
}

/// @p values (@p per of them per vertex) for the vertices @p from.
template<typename T>
QVector<T> remapped(const QVector<T>& values, const QVector<quint32>& from, int per = 1)
{
    if (values.isEmpty())
        return {};
    QVector<T> out(from.size() * per);
    for (qsizetype i = 0; i < from.size(); ++i)
        for (int j = 0; j < per; ++j)
            out[i * per + j] = values[qsizetype(from[i]) * per + j];
    return out;
}

#ifdef KK_HAVE_DRACO
/// The values the primitive's Draco data holds for @p wanted, one element per point.
QVector<float> dracoFloats(const draco::Mesh& mesh, const cgltf_primitive& p,
    const cgltf_data* data, const cgltf_attribute& wanted, int components)
{
    for (cgltf_size i = 0; i < p.draco_mesh_compression.attributes_count; ++i) {
        const cgltf_attribute& a = p.draco_mesh_compression.attributes[i];
        if (a.type != wanted.type || a.index != wanted.index || !a.data)
            continue;
        // cgltf keeps the Draco id where an accessor number would be.
        const draco::PointAttribute* att
            = mesh.GetAttributeByUniqueId(uint32_t(a.data - data->accessors));
        if (!att || att->num_components() != components)
            return {};
        const cgltf_accessor* type = wanted.data;
        float scale = 1;
        if (type && type->normalized && !att->normalized()) {
            if (type->component_type == cgltf_component_type_r_8u)
                scale = 1.0f / 255;
            else if (type->component_type == cgltf_component_type_r_16u)
                scale = 1.0f / 65535;
            else if (type->component_type == cgltf_component_type_r_8)
                scale = 1.0f / 127;
            else if (type->component_type == cgltf_component_type_r_16)
                scale = 1.0f / 32767;
        }
        QVector<float> out(qsizetype(mesh.num_points()) * components);
        for (uint32_t v = 0; v < mesh.num_points(); ++v) {
            float* to = out.data() + qsizetype(v) * components;
            const draco::AttributeValueIndex at = att->mapped_index(draco::PointIndex(v));
            if (at.value() >= att->size()
                || !att->ConvertValue<float>(at, int8_t(components), to))
                return {};
            for (int k = 0; k < components; ++k)
                to[k] = std::isfinite(to[k]) ? to[k] * scale : 0.0f;
        }
        return out;
    }
    return {};
}
#endif

/// Where the vertex data of one primitive comes from: its accessors, or its Draco data.
struct Vertices
{
    const cgltf_primitive& p;
    const cgltf_data* data;
#ifdef KK_HAVE_DRACO
    std::unique_ptr<draco::Mesh> packed;
#endif

    /// Attribute @p type number @p index, @p components numbers each; empty when there is none.
    QVector<float> floats(cgltf_attribute_type type, int index, int components) const
    {
        for (cgltf_size i = 0; i < p.attributes_count; ++i) {
            const cgltf_attribute& a = p.attributes[i];
            if (a.type != type || a.index != index)
                continue;
#ifdef KK_HAVE_DRACO
            if (packed) {
                QVector<float> out = dracoFloats(*packed, p, data, a, components);
                if (!out.isEmpty())
                    return out;
            }
#endif
            return floatsOf(a.data, kMaxTriangles * 3, components);
        }
        return {};
    }

    /// The vertex numbers of the triangles (or strip, or fan); false when damaged.
    bool order(quint32 count, QVector<quint32>& out) const
    {
#ifdef KK_HAVE_DRACO
        if (packed) {
            out.reserve(qsizetype(packed->num_faces()) * 3);
            for (uint32_t f = 0; f < packed->num_faces(); ++f) {
                for (const draco::PointIndex v : packed->face(draco::FaceIndex(f))) {
                    if (v.value() >= count)
                        return false;
                    out << v.value();
                }
            }
            return true;
        }
#endif
        if (!p.indices) {
            for (quint32 i = 0; i < count; ++i)
                out << i;
            return true;
        }
        if (!accessorFits(p.indices, kMaxTriangles * 3))
            return false;
        QVector<quint32> read(qsizetype(p.indices->count));
        if (p.indices->is_sparse || !p.indices->buffer_view)
            return false;
        out.reserve(read.size());
        for (cgltf_size i = 0; i < p.indices->count; ++i) {
            const cgltf_size v = cgltf_accessor_read_index(p.indices, i);
            if (v >= count)
                return false;
            out << quint32(v);
        }
        return true;
    }

    /// Unpacks the Draco data, if the primitive has any; false when it cannot be read.
    bool unpack()
    {
        if (!p.has_draco_mesh_compression)
            return true;
#ifdef KK_HAVE_DRACO
        const cgltf_buffer_view* v = p.draco_mesh_compression.buffer_view;
        if (!viewFits(v, 0, 1, 1, v ? v->size : 0) || v->size == 0)
            return false;
        draco::DecoderBuffer buffer;
        buffer.Init(reinterpret_cast<const char*>(cgltf_buffer_view_data(v)), v->size);
        try {
            draco::Decoder decoder;
            auto decoded = decoder.DecodeMeshFromBuffer(&buffer);
            if (!decoded.ok())
                return false;
            packed = std::move(decoded).value();
        } catch (const std::exception&) {
            return false; // a damaged file may ask for more memory than there is
        }
        return packed && packed->num_faces() <= kMaxTriangles
            && packed->num_points() <= 3 * kMaxTriangles;
#else
        return false;
#endif
    }
};

struct GltfReader
{
    cgltf_data* data = nullptr;
    QString folder;
    Model& out;
    QHash<const cgltf_image*, QImage> pictures;
    qint64 budget = kMaxPictureBytes;
    qint64 triangles = 0;
    qint64 morphed = 0; ///< morph target vertices, all together
    QVector<const cgltf_skin*> skins; ///< of Model::skins, resolved after the nodes

    QImage picture(const cgltf_texture_view& view)
    {
        const cgltf_image* image = view.texture ? view.texture->image : nullptr;
        if (!image)
            return {};
        const auto it = pictures.constFind(image);
        if (it != pictures.constEnd())
            return *it;
        QByteArray bytes;
        if (const cgltf_buffer_view* v = image->buffer_view) {
            if (v->size <= cgltf_size(kMaxFileBytes) && viewFits(v, 0, 1, 1, v->size))
                bytes = QByteArray(reinterpret_cast<const char*>(cgltf_buffer_view_data(v)),
                    qsizetype(v->size));
        } else if (image->uri) {
            if (QByteArray(image->uri).startsWith("data:")) {
                bytes = dataUri(image->uri);
            } else {
                const QString file = resolveInFolder(folder, uriName(image->uri));
                if (!file.isEmpty()) {
                    out.files << file;
                    bytes = readFile(file).value_or(QByteArray());
                }
            }
        }
        const QImage decoded = bytes.isEmpty() ? QImage() : decodePicture(bytes, budget);
        if (decoded.isNull())
            out.warnings << tr("A picture of the model could not be read: %1")
                                .arg(image->uri ? QString::fromUtf8(image->uri).left(80) : QString());
        pictures.insert(image, decoded);
        return decoded;
    }

    void materialInto(const cgltf_material* m, scene3d::Mesh& mesh)
    {
        scene3d::Material& mat = mesh.material;
        mat.pbr = true;
        mat.repeat = true;
        mat.roughness = 1;
        mat.metallic = 1;
        if (!m) {
            mat.metallic = 0;
            return;
        }
        QImage colour;
        float alpha = 1;
        if (m->has_pbr_metallic_roughness) {
            const auto& p = m->pbr_metallic_roughness;
            mat.color = {toDisplay(p.base_color_factor[0]), toDisplay(p.base_color_factor[1]),
                toDisplay(p.base_color_factor[2])};
            alpha = std::clamp(p.base_color_factor[3], 0.0f, 1.0f);
            mat.metallic = std::clamp(p.metallic_factor, 0.0f, 1.0f);
            mat.roughness = std::clamp(p.roughness_factor, 0.04f, 1.0f);
            colour = picture(p.base_color_texture);
            mesh.roughnessImage = picture(p.metallic_roughness_texture);
        } else {
            mat.metallic = 0;
        }
        mesh.normalImage = picture(m->normal_texture);
        mesh.emissiveImage = picture(m->emissive_texture);
        const float strength
            = m->has_emissive_strength ? m->emissive_strength.emissive_strength : 1.0f;
        mat.emission = QVector3D(toDisplay(m->emissive_factor[0]), toDisplay(m->emissive_factor[1]),
                           toDisplay(m->emissive_factor[2]))
            * std::clamp(strength, 0.0f, 10.0f);
        if (m->alpha_mode == cgltf_alpha_mode_blend) {
            mat.opacity = alpha;
        } else if (!colour.isNull()) {
            // Opaque ignores the picture's alpha; Mask cuts it at the cutoff.
            const bool mask = m->alpha_mode == cgltf_alpha_mode_mask;
            const int cutoff = int(std::clamp(m->alpha_cutoff, 0.0f, 1.0f) * 255);
            QImage straight = colour.convertToFormat(QImage::Format_ARGB32);
            for (int y = 0; y < straight.height(); ++y) {
                auto* line = reinterpret_cast<QRgb*>(straight.scanLine(y));
                for (int x = 0; x < straight.width(); ++x)
                    line[x] = (line[x] & 0x00ffffffu)
                        | (mask && qAlpha(line[x]) * alpha < cutoff ? 0u : 0xff000000u);
            }
            colour = straight.convertToFormat(QImage::Format_ARGB32_Premultiplied);
        }
        if (!colour.isNull()) {
            mesh.image = colour;
            mesh.textured = true;
        }
    }

    /// The bone numbers and weights of the @p count vertices of @p from into @p part.
    static void bindings(const Vertices& from, quint32 count, Part& part)
    {
        QVector<float> j[2], w[2];
        int sets = 0;
        for (; sets < 2; ++sets) {
            j[sets] = from.floats(cgltf_attribute_type_joints, sets, 4);
            w[sets] = from.floats(cgltf_attribute_type_weights, sets, 4);
            if (j[sets].size() != qsizetype(count) * 4 || w[sets].size() != j[sets].size())
                break;
        }
        if (sets == 0)
            return;
        part.influences = sets * 4;
        part.joints.resize(qsizetype(count) * part.influences);
        part.weights.resize(part.joints.size());
        for (qsizetype v = 0; v < qsizetype(count); ++v) {
            float sum = 0;
            for (int i = 0; i < part.influences; ++i) {
                const qsizetype at = v * part.influences + i;
                const float bone = j[i / 4][v * 4 + i % 4];
                part.joints[at] = quint16(std::clamp(bone, 0.0f, 65535.0f));
                part.weights[at] = std::max(0.0f, w[i / 4][v * 4 + i % 4]);
                sum += part.weights[at];
            }
            for (int i = 0; sum > 0 && i < part.influences; ++i)
                part.weights[v * part.influences + i] /= sum;
        }
    }

    /// The morph targets of @p p into @p part.
    void targets(const cgltf_primitive& p, quint32 count, qint64 maxVertices, Part& part)
    {
        const cgltf_size n = std::min<cgltf_size>(p.targets_count, 256);
        morphed += qint64(n) * count;
        if (morphed > 16 * kMaxTriangles) {
            out.warnings << tr("The model has too many morph shapes; some are left out.");
            return;
        }
        for (cgltf_size t = 0; t < n; ++t) {
            Morph morph;
            for (cgltf_size i = 0; i < p.targets[t].attributes_count; ++i) {
                const cgltf_attribute& a = p.targets[t].attributes[i];
                if (a.type != cgltf_attribute_type_position && a.type != cgltf_attribute_type_normal)
                    continue;
                QVector<QVector3D> v = vectorsOf(floatsOf(a.data, maxVertices, 3));
                if (v.size() != qsizetype(count))
                    continue;
                (a.type == cgltf_attribute_type_position ? morph.positions : morph.normals) = v;
            }
            part.morphs << morph; // kept even when empty: the weights count by place
        }
    }

    /// KHR_texture_transform of the base colour picture (exporters that store small whole
    /// numbers use it to give them their size again): offset * turn * scale.
    static void transformUvs(const cgltf_material* m, QVector<float>& uv)
    {
        if (!m || !m->has_pbr_metallic_roughness
            || !m->pbr_metallic_roughness.base_color_texture.has_transform)
            return;
        const cgltf_texture_transform& t = m->pbr_metallic_roughness.base_color_texture.transform;
        const float c = std::cos(t.rotation), s = std::sin(t.rotation);
        for (qsizetype i = 0; i + 1 < uv.size(); i += 2) {
            const float u = uv[i] * t.scale[0], v = uv[i + 1] * t.scale[1];
            uv[i] = c * u - s * v + t.offset[0];
            uv[i + 1] = s * u + c * v + t.offset[1];
        }
    }

    bool primitive(const cgltf_primitive& p, int node, int skin)
    {
        if (p.type != cgltf_primitive_type_triangles && p.type != cgltf_primitive_type_triangle_strip
            && p.type != cgltf_primitive_type_triangle_fan)
            return true; // points and lines are not drawn
        Vertices from {p, data};
        if (!from.unpack())
            return false;
        const qint64 maxVertices = kMaxTriangles * 3;
        const QVector<float> pos = from.floats(cgltf_attribute_type_position, 0, 3);
        if (pos.isEmpty())
            return false;
        const quint32 count = quint32(pos.size() / 3);
        const QVector<float> nor = from.floats(cgltf_attribute_type_normal, 0, 3);
        QVector<float> tex = from.floats(cgltf_attribute_type_texcoord, 0, 2);
        transformUvs(p.material, tex);
        QVector<quint32> order;
        if (!from.order(count, order))
            return false;
        scene3d::Mesh mesh;
        const bool hasNormals = nor.size() == pos.size();
        for (quint32 i = 0; i < count; ++i) {
            mesh.positions << QVector3D(pos[i * 3], pos[i * 3 + 1], pos[i * 3 + 2]);
            mesh.normals << (hasNormals ? QVector3D(nor[i * 3], nor[i * 3 + 1], nor[i * 3 + 2])
                                        : QVector3D(0, 0, 1));
            // glTF counts v downwards, the scene upwards.
            mesh.uvs << (tex.size() == qsizetype(count) * 2
                    ? QVector2D(tex[i * 2], 1 - tex[i * 2 + 1])
                    : QVector2D());
        }
        if (p.type == cgltf_primitive_type_triangles || p.has_draco_mesh_compression) {
            mesh.indices = order.mid(0, order.size() / 3 * 3);
        } else {
            for (qsizetype i = 2; i < order.size(); ++i) {
                if (p.type == cgltf_primitive_type_triangle_fan)
                    mesh.indices << order[0] << order[i - 1] << order[i];
                else if (i % 2 == 0)
                    mesh.indices << order[i - 2] << order[i - 1] << order[i];
                else
                    mesh.indices << order[i - 1] << order[i - 2] << order[i];
            }
        }
        triangles += mesh.indices.size() / 3;
        if (triangles > kMaxTriangles) {
            out.error = tr("The model has too many triangles (more than a million).");
            return false;
        }
        Part part;
        part.node = node;
        bindings(from, count, part);
        part.skin = part.influences > 0 ? skin : -1;
        if (part.skin < 0) {
            part.influences = 0;
            part.joints.clear();
            part.weights.clear();
        }
        targets(p, count, maxVertices, part);
        if (!hasNormals) {
            part.flat = true;
            QVector<quint32> from;
            flatNormals(mesh, &from);
            part.joints = remapped(part.joints, from, part.influences);
            part.weights = remapped(part.weights, from, part.influences);
            for (Morph& m : part.morphs) {
                m.positions = remapped(m.positions, from);
                m.normals.clear();
            }
        }
        materialInto(p.material, mesh);
        part.mesh = mesh;
        out.parts << part;
        return true;
    }

    void node(const cgltf_node* n, int parent, int depth, QHash<const cgltf_node*, int>& seen)
    {
        // Seen guards against a file whose nodes form a ring.
        if (!n || depth > 64 || seen.contains(n) || out.nodes.size() >= kMaxNodes
            || !out.error.isEmpty())
            return;
        const int index = int(out.nodes.size());
        seen.insert(n, index);
        Node own;
        own.parent = parent;
        if (n->has_matrix) {
            own.hasMatrix = true;
            // cgltf keeps columns first, the constructor takes rows.
            own.matrix = QMatrix4x4(n->matrix).transposed();
        } else {
            if (n->has_translation)
                own.translation = {n->translation[0], n->translation[1], n->translation[2]};
            if (n->has_rotation)
                std::copy(n->rotation, n->rotation + 4, own.rotation);
            if (n->has_scale)
                own.scale = {n->scale[0], n->scale[1], n->scale[2]};
        }
        out.nodes << own;
        if (n->mesh) {
            int skin = -1;
            if (n->skin && n->skin->joints_count > 0 && n->skin->joints_count <= 4096) {
                skin = int(skins.indexOf(n->skin));
                if (skin < 0) {
                    skin = int(skins.size());
                    skins << n->skin;
                }
            }
            // The morph weights at rest: the node's, else the mesh's, else none.
            cgltf_size morphs = 0;
            for (cgltf_size i = 0; i < n->mesh->primitives_count; ++i)
                morphs = std::max(morphs, std::min<cgltf_size>(n->mesh->primitives[i].targets_count, 256));
            QVector<float>& weights = out.nodes[index].weights;
            weights.resize(qsizetype(morphs));
            const cgltf_float* rest = n->weights_count ? n->weights : n->mesh->weights;
            const cgltf_size given = n->weights_count ? n->weights_count : n->mesh->weights_count;
            for (cgltf_size i = 0; i < std::min(morphs, given); ++i)
                weights[qsizetype(i)] = std::isfinite(rest[i]) ? rest[i] : 0.0f;
            for (cgltf_size i = 0; i < n->mesh->primitives_count && out.error.isEmpty(); ++i) {
                if (!primitive(n->mesh->primitives[i], index, skin) && out.error.isEmpty())
                    out.warnings << tr("A damaged part of the model is left out.");
            }
        }
        for (cgltf_size i = 0; i < n->children_count; ++i)
            node(n->children[i], index, depth + 1, seen);
    }

    void bones(const QHash<const cgltf_node*, int>& seen)
    {
        for (const cgltf_skin* skin : std::as_const(skins)) {
            Skin own;
            const cgltf_size n = skin->joints_count;
            const QVector<float> inverse = skin->inverse_bind_matrices
                ? floatsOf(skin->inverse_bind_matrices, 4096, 16)
                : QVector<float>();
            for (cgltf_size i = 0; i < n; ++i) {
                own.joints << seen.value(skin->joints[i], -1);
                // glTF keeps columns first, the constructor takes rows.
                own.inverseBind << (inverse.size() >= qsizetype(i + 1) * 16
                        ? QMatrix4x4(inverse.constData() + i * 16).transposed()
                        : QMatrix4x4());
            }
            out.skins << own;
        }
    }

    void animation(const cgltf_animation& a, const QHash<const cgltf_node*, int>& seen,
        qint64& keyed)
    {
        Animation anim;
        anim.name = QString::fromUtf8(a.name ? a.name : "").left(80);
        for (cgltf_size i = 0; i < a.channels_count && i < 20000; ++i) {
            const cgltf_animation_channel& c = a.channels[i];
            const int at = seen.value(c.target_node, -1);
            if (at < 0 || !c.sampler)
                continue;
            Channel out1;
            out1.node = at;
            if (c.target_path == cgltf_animation_path_type_translation) {
                out1.path = Channel::Move;
            } else if (c.target_path == cgltf_animation_path_type_rotation) {
                out1.path = Channel::Turn;
                out1.width = 4;
            } else if (c.target_path == cgltf_animation_path_type_scale) {
                out1.path = Channel::Size;
            } else if (c.target_path == cgltf_animation_path_type_weights
                && !out.nodes[at].weights.isEmpty()) {
                out1.path = Channel::Weights;
                out1.width = int(out.nodes[at].weights.size());
            } else {
                continue;
            }
            out1.step = c.sampler->interpolation == cgltf_interpolation_type_step;
            out1.cubic = c.sampler->interpolation == cgltf_interpolation_type_cubic_spline;
            const bool weights = out1.path == Channel::Weights;
            out1.times = floatsOf(c.sampler->input, 100000, 1);
            // Weights are single numbers, width of them per key.
            out1.values = floatsOf(c.sampler->output, weights ? 2000000 : 300000,
                weights ? 1 : out1.width);
            keyed += out1.values.size();
            if (out1.times.isEmpty() || keyed > 16000000
                || out1.values.size()
                    != out1.times.size() * out1.width * (out1.cubic ? 3 : 1))
                continue;
            anim.duration = std::max(anim.duration, out1.times.last());
            anim.channels << out1;
        }
        out.animations << anim; // kept even when empty: animations are chosen by number
    }
};

/// Unpacks the buffer views of EXT_meshopt_compression; false when one is damaged.
bool unpackMeshopt(cgltf_data* parsed)
{
    cgltf_size total = 0;
    for (cgltf_size i = 0; i < parsed->buffer_views_count; ++i) {
        cgltf_buffer_view& v = parsed->buffer_views[i];
        if (!v.has_meshopt_compression)
            continue;
        const cgltf_meshopt_compression& c = v.meshopt_compression;
        if (!c.buffer || !c.buffer->data || c.offset > c.buffer->size
            || c.size > c.buffer->size - c.offset || c.stride == 0 || c.stride > 256
            || c.count == 0 || c.count > cgltf_size(kMaxTriangles) * 12
            || c.count * c.stride != v.size)
            return false;
        total += v.size;
        if (total > cgltf_size(2 * kMaxFileBytes))
            return false;
        v.data = std::malloc(v.size); // freed by cgltf_free
        if (!v.data)
            return false;
        const auto* from = static_cast<const unsigned char*>(c.buffer->data) + c.offset;
        const bool wholeIndex = c.stride == 2 || c.stride == 4;
        int failed = -1;
        if (c.mode == cgltf_meshopt_compression_mode_attributes && c.stride % 4 == 0)
            failed = meshopt_decodeVertexBuffer(v.data, c.count, c.stride, from, c.size);
        else if (c.mode == cgltf_meshopt_compression_mode_triangles && wholeIndex
            && c.count % 3 == 0)
            failed = meshopt_decodeIndexBuffer(v.data, c.count, c.stride, from, c.size);
        else if (c.mode == cgltf_meshopt_compression_mode_indices && wholeIndex)
            failed = meshopt_decodeIndexSequence(v.data, c.count, c.stride, from, c.size);
        if (failed != 0)
            return false;
        const bool attributes = c.mode == cgltf_meshopt_compression_mode_attributes;
        if (c.filter == cgltf_meshopt_compression_filter_none)
            continue;
        if (attributes && c.filter == cgltf_meshopt_compression_filter_octahedral
            && (c.stride == 4 || c.stride == 8))
            meshopt_decodeFilterOct(v.data, c.count, c.stride);
        else if (attributes && c.filter == cgltf_meshopt_compression_filter_quaternion
            && c.stride == 8)
            meshopt_decodeFilterQuat(v.data, c.count, c.stride);
        else if (attributes && c.filter == cgltf_meshopt_compression_filter_exponential
            && c.stride % 4 == 0)
            meshopt_decodeFilterExp(v.data, c.count, c.stride);
        else
            return false;
    }
    return true;
}

void readGltf(const QByteArray& data, const QString& folder, Model& out)
{
    cgltf_options options {};
    cgltf_data* parsed = nullptr;
    const QString damaged = tr("The file is not a glTF model or is damaged.");
    if (cgltf_parse(&options, data.constData(), cgltf_size(data.size()), &parsed)
        != cgltf_result_success) {
        out.error = damaged;
        return;
    }
    const std::unique_ptr<cgltf_data, CgltfFree> holder(parsed);
    for (cgltf_size i = 0; i < parsed->extensions_required_count; ++i) {
        const QByteArray name(parsed->extensions_required[i]);
#ifdef KK_HAVE_DRACO
        const bool unsupported = name.contains("basisu");
#else
        const bool unsupported = name.contains("basisu") || name.contains("draco");
#endif
        if (unsupported) {
            out.error = tr("This model is compressed (%1), which is not supported. Export it "
                           "without compression.")
                            .arg(QString::fromLatin1(name));
            return;
        }
    }
    // The buffers: the GLB's own block, base64 data, or a file next to the model.
    if (parsed->buffers_count > 256) {
        out.error = damaged;
        return;
    }
    QVector<QByteArray> buffers(qsizetype(parsed->buffers_count));
    qint64 total = 0;
    // A buffer only meshopt's unpacked views name (its "fallback") need not be there.
    QVector<bool> needed(qsizetype(parsed->buffers_count), false);
    for (cgltf_size i = 0; i < parsed->buffer_views_count; ++i) {
        const cgltf_buffer_view& v = parsed->buffer_views[i];
        const cgltf_buffer* used
            = v.has_meshopt_compression ? v.meshopt_compression.buffer : v.buffer;
        if (used)
            needed[qsizetype(used - parsed->buffers)] = true;
    }
    for (cgltf_size i = 0; i < parsed->buffers_count; ++i) {
        cgltf_buffer& b = parsed->buffers[i];
        if (!needed[qsizetype(i)])
            continue;
        const void* bytes = nullptr;
        cgltf_size size = 0;
        if (!b.uri && i == 0 && parsed->bin) {
            bytes = parsed->bin;
            size = parsed->bin_size;
        } else if (b.uri) {
            QByteArray& own = buffers[qsizetype(i)];
            if (QByteArray(b.uri).startsWith("data:")) {
                own = dataUri(b.uri);
            } else {
                const QString file = resolveInFolder(folder, uriName(b.uri));
                if (!file.isEmpty()) {
                    out.files << file;
                    own = readFile(file).value_or(QByteArray());
                }
            }
            total += own.size();
            bytes = own.constData();
            size = cgltf_size(own.size());
        }
        if (!bytes || size < b.size || total > 2 * kMaxFileBytes) {
            out.error = tr("A data file of the model is missing or too short.");
            return;
        }
        b.data = const_cast<void*>(bytes);
        b.data_free_method = cgltf_data_free_method_none;
    }
    if (!unpackMeshopt(parsed)) {
        out.error = damaged;
        return;
    }
    if (cgltf_validate(parsed) != cgltf_result_success) {
        out.error = damaged;
        return;
    }
    GltfReader reader {parsed, folder, out, {}};
    QHash<const cgltf_node*, int> seen;
    const cgltf_scene* scene = parsed->scene ? parsed->scene
        : parsed->scenes_count               ? &parsed->scenes[0]
                                             : nullptr;
    if (scene) {
        for (cgltf_size i = 0; i < scene->nodes_count; ++i)
            reader.node(scene->nodes[i], -1, 0, seen);
    } else {
        for (cgltf_size i = 0; i < parsed->nodes_count; ++i)
            if (!parsed->nodes[i].parent)
                reader.node(&parsed->nodes[i], -1, 0, seen);
    }
    reader.bones(seen);
    qint64 keyed = 0;
    for (cgltf_size i = 0; i < parsed->animations_count && i < 1000; ++i)
        reader.animation(parsed->animations[i], seen, keyed);
}

} // namespace

int animationIndex(const Model& model, const QString& choice)
{
    const int count = int(model.animations.size());
    const qsizetype colon = choice.indexOf(QLatin1Char(':'));
    bool isNumber = false;
    const int number = (colon < 0 ? choice : choice.left(colon)).toInt(&isNumber);
    const QString name = colon >= 0 && isNumber ? choice.mid(colon + 1)
        : isNumber ? QString()
                   : choice;
    const int at = isNumber ? std::clamp(number - 1, 0, std::max(0, count - 1)) : 0;
    if (!name.isEmpty() && at < count && model.animations[at].name != name)
        for (int i = 0; i < count; ++i)
            if (model.animations[i].name == name)
                return i;
    return at;
}

QString animationChoice(const Model& model, int i)
{
    return QString::number(i + 1) + QLatin1Char(':') + model.animations.value(i).name;
}

bool isModelFile(const QString& path)
{
    static const QStringList types {QStringLiteral("obj"), QStringLiteral("fbx"),
        QStringLiteral("gltf"), QStringLiteral("glb")};
    return types.contains(QFileInfo(path).suffix().toLower());
}

QString resolveInFolder(const QString& folder, const QString& name)
{
    QString n = name;
    n.replace(QLatin1Char('\\'), QLatin1Char('/'));
    // No absolute paths, drive letters or URLs.
    if (n.isEmpty() || n.startsWith(QLatin1Char('/')) || n.contains(QLatin1Char(':'))
        || n.contains(QChar(u'\0')))
        return {};
    // Inside a single-file project the "folder" is a group of entries of the container.
    if (pack::mayBeEmbeddedPath(folder + QLatin1Char('/')) && !QFileInfo(folder).isDir()) {
        const QString inside = QDir::cleanPath(folder + QLatin1Char('/') + n);
        pack::EntryLocation where;
        return inside.startsWith(QDir::cleanPath(folder) + QLatin1Char('/'))
                && pack::locateEmbedded(inside, &where)
            ? inside
            : QString();
    }
    const QString root = QFileInfo(folder).canonicalFilePath();
    // canonicalFilePath() follows links and "..": what comes out must still be inside.
    const QString file = QFileInfo(QDir(folder).filePath(n)).canonicalFilePath();
    if (root.isEmpty() || file.isEmpty()
        || !file.startsWith(root.endsWith(QLatin1Char('/')) ? root : root + QLatin1Char('/')))
        return {};
    return file;
}

double Model::localTime(int animation, double seconds, bool loop) const
{
    if (animation < 0 || animation >= animations.size() || !std::isfinite(seconds))
        return 0;
    const double duration = animations[animation].duration;
    if (duration <= 0)
        return 0;
    if (!loop)
        return std::clamp(seconds, 0.0, duration);
    const double t = std::fmod(seconds, duration);
    return t < 0 ? t + duration : t;
}

namespace {

/// The value of @p c at @p t into @p v (c.width numbers).
void sample(const Channel& c, float t, float* v)
{
    const int width = c.width;
    const int stride = width * (c.cubic ? 3 : 1);
    const int middle = c.cubic ? width : 0;
    const auto next = std::upper_bound(c.times.cbegin(), c.times.cend(), t);
    const int b = int(std::clamp<qsizetype>(next - c.times.cbegin(), 0, c.times.size() - 1));
    const int a = std::max(0, next == c.times.cend() ? b : b - 1);
    const float span = c.times[b] - c.times[a];
    const float f = span > 0 ? std::clamp((t - c.times[a]) / span, 0.0f, 1.0f) : 0.0f;
    const float* va = c.values.constData() + qsizetype(a) * stride + middle;
    const float* vb = c.values.constData() + qsizetype(b) * stride + middle;
    if (c.step || a == b) {
        std::copy(va, va + width, v);
    } else if (c.cubic) {
        const float f2 = f * f, f3 = f2 * f;
        for (int i = 0; i < width; ++i)
            v[i] = (2 * f3 - 3 * f2 + 1) * va[i] + (f3 - 2 * f2 + f) * span * va[i + width]
                + (-2 * f3 + 3 * f2) * vb[i] + (f3 - f2) * span * vb[i - width];
    } else if (c.path == Channel::Turn) {
        const QQuaternion q = QQuaternion::slerp(QQuaternion(va[3], va[0], va[1], va[2]),
            QQuaternion(vb[3], vb[0], vb[1], vb[2]), f);
        v[0] = q.x();
        v[1] = q.y();
        v[2] = q.z();
        v[3] = q.scalar();
    } else {
        for (int i = 0; i < width; ++i)
            v[i] = va[i] + (vb[i] - va[i]) * f;
    }
}

/// The three rows of a 3x4 matrix and of the matrix its normals turn with.
struct Bone
{
    float m[12];
    float n[9];
};

/// Morph targets, then bones.
void deform(const Model& model, const Part& part, const Pose& pose, scene3d::Mesh& mesh)
{
    const qsizetype count = part.mesh.positions.size();
    QVector<QVector3D> positions = part.mesh.positions;
    QVector<QVector3D> normals = part.mesh.normals;
    const QVector<float> weights
        = part.node >= 0 ? pose.weights.value(part.node) : QVector<float>();
    for (qsizetype t = 0; t < std::min(part.morphs.size(), weights.size()); ++t) {
        const float w = weights[t];
        const Morph& m = part.morphs[t];
        if (w == 0)
            continue;
        if (m.positions.size() == count) {
            QVector3D* to = positions.data();
            for (qsizetype i = 0; i < count; ++i)
                to[i] += m.positions[i] * w;
        }
        if (m.normals.size() == count) {
            QVector3D* to = normals.data();
            for (qsizetype i = 0; i < count; ++i)
                to[i] += m.normals[i] * w;
        }
    }
    if (part.skin >= 0 && part.skin < model.skins.size()) {
        const Skin& skin = model.skins[part.skin];
        std::vector<Bone> bones(size_t(skin.joints.size()));
        for (int j = 0; j < skin.joints.size(); ++j) {
            const int at = skin.joints[j];
            const QMatrix4x4 m
                = (at >= 0 ? pose.nodes[at] : QMatrix4x4()) * skin.inverseBind[j];
            const QMatrix3x3 n = m.normalMatrix();
            for (int r = 0; r < 3; ++r) {
                for (int c = 0; c < 4; ++c)
                    bones[size_t(j)].m[r * 4 + c] = m(r, c);
                for (int c = 0; c < 3; ++c)
                    bones[size_t(j)].n[r * 3 + c] = n(r, c);
            }
        }
        QVector3D* p = positions.data();
        QVector3D* n = normals.data();
        const bool turn = !part.flat && normals.size() == count;
        for (qsizetype i = 0; i < count; ++i) {
            Bone sum {};
            bool bound = false;
            for (int k = 0; k < part.influences; ++k) {
                const float w = part.weights[i * part.influences + k];
                const quint16 j = part.joints[i * part.influences + k];
                if (w <= 0 || j >= bones.size())
                    continue;
                bound = true;
                for (int e = 0; e < 12; ++e)
                    sum.m[e] += bones[j].m[e] * w;
                for (int e = 0; turn && e < 9; ++e)
                    sum.n[e] += bones[j].n[e] * w;
            }
            if (!bound)
                continue;
            const QVector3D v = p[i];
            p[i] = QVector3D(sum.m[0] * v.x() + sum.m[1] * v.y() + sum.m[2] * v.z() + sum.m[3],
                sum.m[4] * v.x() + sum.m[5] * v.y() + sum.m[6] * v.z() + sum.m[7],
                sum.m[8] * v.x() + sum.m[9] * v.y() + sum.m[10] * v.z() + sum.m[11]);
            if (turn) {
                const QVector3D d = n[i];
                n[i] = QVector3D(sum.n[0] * d.x() + sum.n[1] * d.y() + sum.n[2] * d.z(),
                    sum.n[3] * d.x() + sum.n[4] * d.y() + sum.n[5] * d.z(),
                    sum.n[6] * d.x() + sum.n[7] * d.y() + sum.n[8] * d.z());
            }
        }
    }
    if (part.flat) {
        // Every triangle has corners of its own (flatNormals).
        for (qsizetype i = 0; i + 2 < mesh.indices.size(); i += 3) {
            const quint32 a = mesh.indices[i], b = mesh.indices[i + 1], c = mesh.indices[i + 2];
            const QVector3D n = QVector3D::crossProduct(
                positions[b] - positions[a], positions[c] - positions[a])
                                    .normalized();
            normals[a] = normals[b] = normals[c] = n;
        }
    } else {
        for (QVector3D& n : normals)
            n.normalize();
    }
    mesh.positions = positions;
    mesh.normals = normals;
}

} // namespace

Pose Model::pose(int animation, double seconds, bool loop) const
{
    QVector<Node> moved = nodes;
    if (animation >= 0 && animation < animations.size()) {
        const float t = float(localTime(animation, seconds, loop));
        QVector<float> v;
        for (const Channel& c : animations[animation].channels) {
            v.resize(std::max(c.width, 4));
            sample(c, t, v.data());
            Node& n = moved[c.node];
            if (c.path == Channel::Move)
                n.translation = {v[0], v[1], v[2]};
            else if (c.path == Channel::Size)
                n.scale = {v[0], v[1], v[2]};
            else if (c.path == Channel::Turn)
                std::copy(v.cbegin(), v.cbegin() + 4, n.rotation);
            else if (c.first >= 0 && c.first + c.width <= n.weights.size())
                std::copy(v.cbegin(), v.cbegin() + c.width, n.weights.begin() + c.first);
        }
    }
    Pose out;
    out.nodes.resize(moved.size());
    out.weights.resize(moved.size());
    for (int i = 0; i < moved.size(); ++i) {
        const Node& n = moved[i];
        QMatrix4x4 local;
        if (n.hasMatrix) {
            local = n.matrix;
        } else {
            local.translate(n.translation);
            local.rotate(
                QQuaternion(n.rotation[3], n.rotation[0], n.rotation[1], n.rotation[2]).normalized());
            local.scale(n.scale);
        }
        out.nodes[i] = n.parent >= 0 ? out.nodes[n.parent] * local : local;
        out.weights[i] = n.weights;
    }
    return out;
}

QVector<scene3d::Mesh> posed(const Model& model, const Pose& pose)
{
    QVector<scene3d::Mesh> out;
    out.reserve(model.parts.size());
    for (const Part& part : model.parts) {
        scene3d::Mesh mesh = part.mesh; // the arrays and pictures are shared, not copied
        if (part.deforms())
            deform(model, part, pose, mesh);
        // A skinned mesh is placed by its bones alone.
        mesh.model = part.skin < 0 && part.node >= 0 ? pose.nodes[part.node] : QMatrix4x4();
        out << mesh;
    }
    return out;
}

std::shared_ptr<const QVector<scene3d::Mesh>> meshesAt(
    const std::shared_ptr<const Model>& model, int animation, double seconds, bool loop)
{
    struct Entry
    {
        std::shared_ptr<const Model> model;
        int animation = -1;
        double time = 0;
        qint64 bytes = 0;
        std::shared_ptr<const QVector<scene3d::Mesh>> meshes;
    };
    constexpr qint64 kKeptBytes = 96LL * 1024 * 1024;
    static std::mutex lock;
    static QList<Entry> cache;
    if (animation < 0 || animation >= model->animations.size())
        animation = -1;
    const double time = model->localTime(animation, seconds, loop);
    const auto find = [&]() -> std::shared_ptr<const QVector<scene3d::Mesh>> {
        for (int i = 0; i < cache.size(); ++i) {
            const Entry& e = cache[i];
            if (e.model == model && e.animation == animation && e.time == time) {
                cache.move(i, 0);
                return cache.first().meshes;
            }
        }
        return nullptr;
    };
    {
        const std::lock_guard<std::mutex> g(lock);
        if (auto found = find())
            return found;
    }
    Entry e {model, animation, time, 0, nullptr};
    e.meshes = std::make_shared<const QVector<scene3d::Mesh>>(
        posed(*model, model->pose(animation, time, false)));
    for (const Part& part : model->parts)
        e.bytes += part.deforms() ? qint64(part.mesh.positions.size()) * 24 : 256;
    const std::lock_guard<std::mutex> g(lock);
    if (auto found = find())
        return found;
    cache.prepend(e);
    qint64 total = 0;
    for (int i = 0; i < cache.size(); ++i) {
        total += cache[i].bytes;
        if (i > 0 && (total > kKeptBytes || i >= 64)) {
            cache.erase(cache.begin() + i, cache.end());
            break;
        }
    }
    return e.meshes;
}

Model read(const QString& path)
{
    Model out;
    const QFileInfo info(path);
    const QString ext = info.suffix().toLower();
    if (!isModelFile(path)) {
        out.error = tr("Only OBJ, glTF, GLB and FBX models can be read.");
        return out;
    }
    const auto data = readFile(path);
    if (!data) {
        out.error = info.size() > kMaxFileBytes ? tr("The model file is too large (over 256 MB).")
                                                : tr("The model file could not be read.");
        return out;
    }
    if (ext == QLatin1String("obj"))
        readObj(*data, info.absolutePath(), out);
    else if (ext == QLatin1String("fbx"))
        detail::readFbx(*data, info.absolutePath(), out);
    else
        readGltf(*data, info.absolutePath(), out);
    if (!out.error.isEmpty()) {
        out.parts.clear();
        return out;
    }
    if (out.parts.isEmpty()) {
        out.error = tr("The file has no triangles to show.");
        return out;
    }
    bool any = false;
    for (const scene3d::Mesh& mesh : posed(out, out.pose(-1, 0))) {
        for (const QVector3D& v : mesh.positions) {
            const QVector3D w = mesh.model.map(v);
            if (!finite(w))
                continue;
            if (!any) {
                out.min = out.max = w;
                any = true;
            }
            for (int i = 0; i < 3; ++i) {
                out.min[i] = std::min(out.min[i], w[i]);
                out.max[i] = std::max(out.max[i], w[i]);
            }
        }
    }
    return out;
}

namespace {

/// When the file at @p path was last written, and its size (also inside a single-file project).
std::pair<qint64, qint64> stampOf(const QString& path)
{
    const QFileInfo info(path);
    pack::EntryLocation where;
    if (!info.isFile() && pack::mayBeEmbeddedPath(path) && pack::locateEmbedded(path, &where))
        return {where.modifiedMs, where.size};
    return {info.lastModified().toMSecsSinceEpoch(), info.size()};
}

} // namespace

std::shared_ptr<const Model> load(const QString& path)
{
    struct Entry
    {
        QString path;
        std::pair<qint64, qint64> stamp;
        qint64 lookedAt = 0;
        std::shared_ptr<const Model> model;
    };
    static std::mutex lock;
    static QList<Entry> cache;
    const std::lock_guard<std::mutex> g(lock);
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    for (int i = 0; i < cache.size(); ++i) {
        Entry& e = cache[i];
        if (e.path != path)
            continue;
        if (now - e.lookedAt < 2000)
            return e.model;
        if (stampOf(path) == e.stamp) {
            e.lookedAt = now;
            return e.model;
        }
        cache.removeAt(i);
        break;
    }
    Entry e {path, stampOf(path), now,
        std::make_shared<const Model>(read(path))};
    cache.prepend(e);
    while (cache.size() > 6)
        cache.removeLast();
    return e.model;
}

} // namespace kk::render::model3d
