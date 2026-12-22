// SPDX-License-Identifier: GPL-3.0-or-later
// Model3D implementation (spec 352). glTF parsing is cgltf (MIT, third_party/cgltf); buffers,
// pictures, bounds checks and the OBJ / MTL reader are Kinoklip's.
#include "render/Model3D.h"

#define CGLTF_IMPLEMENTATION
#include <cgltf.h>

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
#include <mutex>
#include <optional>

namespace kk::render::model3d {

namespace {

constexpr int kMaxNodes = 20000;
constexpr qsizetype kMaxLine = 1 << 16;
constexpr qint64 kMaxPictureBytes = 512LL * 1024 * 1024; ///< decoded, all pictures together

QString tr(const char* text)
{
    return QCoreApplication::translate("kk::Model3D", text);
}

std::optional<QByteArray> readFile(const QString& path)
{
    QFile f(path);
    if (!QFileInfo(path).isFile() || !f.open(QIODevice::ReadOnly) || f.size() > kMaxFileBytes)
        return std::nullopt;
    return f.read(kMaxFileBytes);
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

float toDisplay(float linear)
{
    return std::pow(std::clamp(linear, 0.0f, 1.0f), 1.0f / 2.2f);
}

bool finite(const QVector3D& v)
{
    return std::isfinite(v.x()) && std::isfinite(v.y()) && std::isfinite(v.z());
}

/// Flat normals for a part that came without: each triangle gets corners of its own.
void flatNormals(scene3d::Mesh& m)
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
    qint64& budget, QStringList& warnings)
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
            else
                readMtl(file, folder, materials, budget, out.warnings);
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

/// @p count elements of @p a lie inside its buffer view, and the view inside its buffer.
bool accessorFits(const cgltf_accessor* a, qint64 maxCount)
{
    if (!a || a->is_sparse || !a->buffer_view || !a->buffer_view->buffer
        || !a->buffer_view->buffer->data || a->count > cgltf_size(maxCount))
        return false;
    const cgltf_buffer_view* v = a->buffer_view;
    const cgltf_size element = cgltf_calc_size(a->type, a->component_type);
    if (element == 0 || v->offset > v->buffer->size || v->size > v->buffer->size - v->offset
        || a->offset > v->size || a->stride > 4096)
        return false;
    return a->count == 0 || (a->count - 1) * a->stride + element <= v->size - a->offset;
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

struct GltfReader
{
    cgltf_data* data = nullptr;
    QString folder;
    Model& out;
    QHash<const cgltf_image*, QImage> pictures;
    qint64 budget = kMaxPictureBytes;
    qint64 triangles = 0;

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
            if (v->buffer && v->buffer->data && v->offset <= v->buffer->size
                && v->size <= v->buffer->size - v->offset && v->size <= cgltf_size(kMaxFileBytes))
                bytes = QByteArray(static_cast<const char*>(v->buffer->data) + v->offset,
                    qsizetype(v->size));
        } else if (image->uri) {
            if (QByteArray(image->uri).startsWith("data:")) {
                bytes = dataUri(image->uri);
            } else {
                const QString file = resolveInFolder(folder, uriName(image->uri));
                if (!file.isEmpty())
                    bytes = readFile(file).value_or(QByteArray());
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

    bool primitive(const cgltf_primitive& p, int node)
    {
        if (p.type != cgltf_primitive_type_triangles && p.type != cgltf_primitive_type_triangle_strip
            && p.type != cgltf_primitive_type_triangle_fan)
            return true; // points and lines are not drawn
        const cgltf_accessor* position = nullptr;
        const cgltf_accessor* normal = nullptr;
        const cgltf_accessor* uv = nullptr;
        for (cgltf_size i = 0; i < p.attributes_count; ++i) {
            const cgltf_attribute& a = p.attributes[i];
            if (a.type == cgltf_attribute_type_position)
                position = a.data;
            else if (a.type == cgltf_attribute_type_normal)
                normal = a.data;
            else if (a.type == cgltf_attribute_type_texcoord && a.index == 0)
                uv = a.data;
        }
        const qint64 maxVertices = kMaxTriangles * 3;
        const QVector<float> pos = floatsOf(position, maxVertices, 3);
        if (pos.isEmpty())
            return false;
        const quint32 count = quint32(pos.size() / 3);
        const QVector<float> nor = normal ? floatsOf(normal, maxVertices, 3) : QVector<float>();
        const QVector<float> tex = uv ? floatsOf(uv, maxVertices, 2) : QVector<float>();
        QVector<quint32> order;
        if (p.indices) {
            if (!accessorFits(p.indices, maxVertices))
                return false;
            order.reserve(qsizetype(p.indices->count));
            for (cgltf_size i = 0; i < p.indices->count; ++i) {
                const cgltf_size v = cgltf_accessor_read_index(p.indices, i);
                if (v >= count)
                    return false;
                order << quint32(v);
            }
        } else {
            for (quint32 i = 0; i < count; ++i)
                order << i;
        }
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
        if (p.type == cgltf_primitive_type_triangles) {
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
        if (!hasNormals)
            flatNormals(mesh);
        materialInto(p.material, mesh);
        out.parts << Part {node, mesh};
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
            for (cgltf_size i = 0; i < n->mesh->primitives_count && out.error.isEmpty(); ++i) {
                if (!primitive(n->mesh->primitives[i], index) && out.error.isEmpty())
                    out.warnings << tr("A damaged part of the model is left out.");
            }
        }
        for (cgltf_size i = 0; i < n->children_count; ++i)
            node(n->children[i], index, depth + 1, seen);
    }

    void animation(const cgltf_animation& a, const QHash<const cgltf_node*, int>& seen)
    {
        for (cgltf_size i = 0; i < a.channels_count && i < 20000; ++i) {
            const cgltf_animation_channel& c = a.channels[i];
            const int at = seen.value(c.target_node, -1);
            if (at < 0 || !c.sampler)
                continue;
            Channel out1;
            out1.node = at;
            if (c.target_path == cgltf_animation_path_type_translation)
                out1.path = Channel::Move;
            else if (c.target_path == cgltf_animation_path_type_rotation)
                out1.path = Channel::Turn;
            else if (c.target_path == cgltf_animation_path_type_scale)
                out1.path = Channel::Size;
            else
                continue; // morph weights are not supported
            out1.step = c.sampler->interpolation == cgltf_interpolation_type_step;
            out1.cubic = c.sampler->interpolation == cgltf_interpolation_type_cubic_spline;
            const int width = out1.path == Channel::Turn ? 4 : 3;
            out1.times = floatsOf(c.sampler->input, 100000, 1);
            out1.values = floatsOf(c.sampler->output, 300000, width);
            if (out1.times.isEmpty()
                || out1.values.size() != out1.times.size() * width * (out1.cubic ? 3 : 1))
                continue;
            out.duration = std::max(out.duration, out1.times.last());
            out.channels << out1;
        }
    }
};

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
        if (name.contains("draco") || name.contains("meshopt") || name.contains("basisu")) {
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
    for (cgltf_size i = 0; i < parsed->buffers_count; ++i) {
        cgltf_buffer& b = parsed->buffers[i];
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
                if (!file.isEmpty())
                    own = readFile(file).value_or(QByteArray());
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
    if (parsed->animations_count > 0)
        reader.animation(parsed->animations[0], seen);
}

} // namespace

QString resolveInFolder(const QString& folder, const QString& name)
{
    QString n = name;
    n.replace(QLatin1Char('\\'), QLatin1Char('/'));
    // No absolute paths, drive letters or URLs.
    if (n.isEmpty() || n.startsWith(QLatin1Char('/')) || n.contains(QLatin1Char(':'))
        || n.contains(QChar(u'\0')))
        return {};
    const QString root = QFileInfo(folder).canonicalFilePath();
    // canonicalFilePath() follows links and "..": what comes out must still be inside.
    const QString file = QFileInfo(QDir(folder).filePath(n)).canonicalFilePath();
    if (root.isEmpty() || file.isEmpty()
        || !file.startsWith(root.endsWith(QLatin1Char('/')) ? root : root + QLatin1Char('/')))
        return {};
    return file;
}

QVector<QMatrix4x4> Model::placements(double seconds, bool animate) const
{
    QVector<Node> pose = nodes;
    if (animate && duration > 0) {
        const float t = float(std::fmod(std::max(0.0, seconds), double(duration)));
        for (const Channel& c : channels) {
            const int width = c.path == Channel::Turn ? 4 : 3;
            const int stride = width * (c.cubic ? 3 : 1);
            const int middle = c.cubic ? width : 0;
            const auto next = std::upper_bound(c.times.cbegin(), c.times.cend(), t);
            const int b = int(std::clamp<qsizetype>(next - c.times.cbegin(), 0, c.times.size() - 1));
            const int a = std::max(0, next == c.times.cend() ? b : b - 1);
            const float span = c.times[b] - c.times[a];
            const float f = span > 0 ? std::clamp((t - c.times[a]) / span, 0.0f, 1.0f) : 0.0f;
            float v[4] = {0, 0, 0, 0};
            const float* va = c.values.constData() + a * stride + middle;
            const float* vb = c.values.constData() + b * stride + middle;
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
            Node& n = pose[c.node];
            if (c.path == Channel::Move)
                n.translation = {v[0], v[1], v[2]};
            else if (c.path == Channel::Size)
                n.scale = {v[0], v[1], v[2]};
            else
                std::copy(v, v + 4, n.rotation);
        }
    }
    QVector<QMatrix4x4> out(pose.size());
    for (int i = 0; i < pose.size(); ++i) {
        const Node& n = pose[i];
        QMatrix4x4 local;
        if (n.hasMatrix) {
            local = n.matrix;
        } else {
            local.translate(n.translation);
            local.rotate(
                QQuaternion(n.rotation[3], n.rotation[0], n.rotation[1], n.rotation[2]).normalized());
            local.scale(n.scale);
        }
        out[i] = n.parent >= 0 ? out[n.parent] * local : local;
    }
    return out;
}

Model read(const QString& path)
{
    Model out;
    const QFileInfo info(path);
    const QString ext = info.suffix().toLower();
    if (ext != QLatin1String("obj") && ext != QLatin1String("gltf") && ext != QLatin1String("glb")) {
        out.error = tr("Only OBJ, glTF and GLB models can be read.");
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
    const QVector<QMatrix4x4> at = out.placements(0, false);
    bool any = false;
    for (const Part& p : std::as_const(out.parts)) {
        for (const QVector3D& v : p.mesh.positions) {
            const QVector3D w = p.node >= 0 ? at[p.node].map(v) : v;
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

std::shared_ptr<const Model> load(const QString& path)
{
    struct Entry
    {
        QString path;
        QDateTime modified;
        qint64 size = 0;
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
        const QFileInfo info(path);
        if (info.lastModified() == e.modified && info.size() == e.size) {
            e.lookedAt = now;
            return e.model;
        }
        cache.removeAt(i);
        break;
    }
    const QFileInfo info(path);
    Entry e {path, info.lastModified(), info.size(), now,
        std::make_shared<const Model>(read(path))};
    cache.prepend(e);
    while (cache.size() > 6)
        cache.removeLast();
    return e.model;
}

} // namespace kk::render::model3d
