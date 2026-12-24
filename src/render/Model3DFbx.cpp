// SPDX-License-Identifier: GPL-3.0-or-later
// The FBX reader of Model3D (spec 384): meshes, materials with pictures, the node tree, skins,
// blend shapes and every animation stack, turned to metres with Y up. Parsing and animation
// baking are ufbx (MIT, third_party/ufbx); what it hands out is put into the same Model the
// glTF reader fills.
#include "render/Model3DRead.h"

#include <ufbx.h>

#include <QFileInfo>
#include <QHash>
#include <QQuaternion>

#include <algorithm>
#include <array>
#include <cmath>
#include <memory>
#include <vector>

namespace kk::render::model3d::detail {

namespace {

constexpr qint64 kMaxParseBytes = 1024LL * 1024 * 1024; ///< ufbx's own memory
constexpr qint64 kMaxKeys = 16000000; ///< animation numbers, all together

struct SceneFree
{
    void operator()(ufbx_scene* s) const { ufbx_free_scene(s); }
};
struct BakeFree
{
    void operator()(ufbx_baked_anim* b) const { ufbx_free_baked_anim(b); }
};

QString textOf(const ufbx_string& s)
{
    return QString::fromUtf8(s.data, qsizetype(s.length));
}

float number(double v)
{
    const float f = float(v);
    return std::isfinite(f) ? f : 0.0f;
}

QVector3D vectorOf(const ufbx_vec3& v)
{
    return {number(v.x), number(v.y), number(v.z)};
}

/// ufbx's 3x4 matrix (columns first) as Qt's.
QMatrix4x4 matrixOf(const ufbx_matrix& m)
{
    return QMatrix4x4(number(m.m00), number(m.m01), number(m.m02), number(m.m03), number(m.m10),
        number(m.m11), number(m.m12), number(m.m13), number(m.m20), number(m.m21), number(m.m22),
        number(m.m23), 0, 0, 0, 1);
}

struct FbxReader
{
    const ufbx_scene& scene;
    QString folder;
    Model& out;
    QHash<const ufbx_texture*, QImage> pictures;
    qint64 budget = kMaxPictureBytes;
    qint64 triangles = 0;
    qint64 morphed = 0;
    /// Where the blend channel sits in a node's weights: element id -> (node, place).
    QHash<quint32, QVector<QPair<int, int>>> shapes;

    /// The picture of @p texture: inside the FBX file, or a file in the model's folder. The
    /// file may remember a path on another computer, so its name alone is looked for too.
    QImage picture(const ufbx_texture* texture)
    {
        if (!texture)
            return {};
        const auto it = pictures.constFind(texture);
        if (it != pictures.constEnd())
            return *it;
        QByteArray bytes;
        const QString name = QFileInfo(textOf(texture->filename).replace(u'\\', u'/')).fileName();
        if (texture->content.size > 0 && texture->content.size <= size_t(kMaxFileBytes)) {
            bytes = QByteArray(static_cast<const char*>(texture->content.data),
                qsizetype(texture->content.size));
        } else {
            const QString fbm = QStringLiteral("textures/") + name;
            for (const QString& at : {textOf(texture->relative_filename), name, fbm}) {
                const QString file = resolveInFolder(folder, at);
                if (file.isEmpty())
                    continue;
                out.files << file;
                bytes = readFile(file).value_or(QByteArray());
                break;
            }
        }
        const QImage image = bytes.isEmpty() ? QImage() : decodePicture(bytes, budget);
        if (image.isNull())
            out.warnings << tr("A picture of the model could not be read: %1").arg(name.left(80));
        pictures.insert(texture, image);
        return image;
    }

    void materialInto(const ufbx_material* m, scene3d::Mesh& mesh)
    {
        scene3d::Material& mat = mesh.material;
        mat.repeat = true;
        mat.roughness = 1;
        if (!m)
            return;
        const bool pbr = m->features.pbr.enabled;
        const ufbx_material_map& colour = pbr ? m->pbr.base_color : m->fbx.diffuse_color;
        const ufbx_material_map& factor = pbr ? m->pbr.base_factor : m->fbx.diffuse_factor;
        if (colour.has_value)
            mat.color = vectorOf(colour.value_vec3)
                * (factor.has_value ? std::clamp(number(factor.value_real), 0.0f, 1.0f) : 1.0f);
        if (colour.texture && colour.texture_enabled) {
            mesh.image = picture(colour.texture);
            if (!mesh.image.isNull()) {
                mesh.textured = true;
                mat.color = {1, 1, 1}; // the picture replaces the colour
            }
        }
        if (pbr) {
            mat.pbr = true;
            if (m->pbr.roughness.has_value)
                mat.roughness = std::clamp(number(m->pbr.roughness.value_real), 0.04f, 1.0f);
            if (m->pbr.metalness.has_value)
                mat.metallic = std::clamp(number(m->pbr.metalness.value_real), 0.0f, 1.0f);
        } else {
            if (m->fbx.specular_color.has_value) {
                const QVector3D s = vectorOf(m->fbx.specular_color.value_vec3);
                mat.specular = std::clamp((s.x() + s.y() + s.z()) / 3, 0.0f, 1.0f);
            }
            if (m->fbx.specular_exponent.has_value)
                mat.shininess
                    = std::clamp(number(m->fbx.specular_exponent.value_real), 1.0f, 256.0f);
        }
        // Many exporters write nonsense into the old transparency values; only Opacity counts.
        if (m->pbr.opacity.has_value) {
            const float opacity = number(m->pbr.opacity.value_real);
            if (opacity > 0 && opacity < 1)
                mat.opacity = opacity;
        }
        if (m->pbr.emission_color.has_value) {
            const float strength = m->pbr.emission_factor.has_value
                ? std::clamp(number(m->pbr.emission_factor.value_real), 0.0f, 10.0f)
                : 1.0f;
            mat.emission = vectorOf(m->pbr.emission_color.value_vec3) * strength;
        }
        if (m->pbr.emission_color.texture && m->pbr.emission_color.texture_enabled) {
            mesh.emissiveImage = picture(m->pbr.emission_color.texture);
            if (mat.emission.isNull())
                mat.emission = {1, 1, 1};
        }
        if (m->pbr.normal_map.texture && m->pbr.normal_map.texture_enabled)
            mesh.normalImage = picture(m->pbr.normal_map.texture);
    }

    /// The faces of one material of @p mesh, hanging from @p node.
    void part(const ufbx_mesh& mesh, const ufbx_mesh_part& faces, int node,
        const ufbx_material* material, const std::vector<const ufbx_blend_channel*>& channels)
    {
        if (faces.num_triangles == 0 || !mesh.vertex_position.exists)
            return;
        triangles += qint64(faces.num_triangles);
        if (triangles > kMaxTriangles || mesh.max_face_triangles > 100000) {
            out.error = tr("The model has too many triangles (more than a million).");
            return;
        }
        Part part;
        part.node = node;
        scene3d::Mesh& m = part.mesh;
        std::vector<uint32_t> corners(std::max<size_t>(1, mesh.max_face_triangles) * 3);
        // One vertex for each different (position, normal, picture position).
        QHash<QByteArray, quint32> known;
        QVector<quint32> source; ///< the FBX vertex each vertex came from
        for (const uint32_t f : faces.face_indices) {
            const uint32_t n = ufbx_triangulate_face(
                corners.data(), corners.size(), &mesh, mesh.faces[f]);
            for (uint32_t c = 0; c < n * 3; ++c) {
                const uint32_t i = corners[c];
                const std::array<uint32_t, 3> key {mesh.vertex_indices[i],
                    mesh.vertex_normal.exists ? mesh.vertex_normal.indices[i] : 0u,
                    mesh.vertex_uv.exists ? mesh.vertex_uv.indices[i] : 0u};
                const QByteArray id(reinterpret_cast<const char*>(key.data()), sizeof(key));
                auto at = known.constFind(id);
                if (at == known.constEnd()) {
                    at = known.insert(id, quint32(m.positions.size()));
                    m.positions << vectorOf(ufbx_get_vertex_vec3(&mesh.vertex_position, i));
                    m.normals << (mesh.vertex_normal.exists
                            ? vectorOf(ufbx_get_vertex_vec3(&mesh.vertex_normal, i)).normalized()
                            : QVector3D(0, 0, 1));
                    if (mesh.vertex_uv.exists) {
                        const ufbx_vec2 uv = ufbx_get_vertex_vec2(&mesh.vertex_uv, i);
                        m.uvs << QVector2D(number(uv.x), number(uv.y));
                    } else {
                        m.uvs << QVector2D();
                    }
                    source << key[0];
                }
                m.indices << *at;
            }
        }
        if (m.indices.isEmpty())
            return;
        bind(mesh, source, part);
        morph(source, mesh.num_vertices, channels, part);
        materialInto(material, m);
        out.parts << part;
    }

    /// The skin of @p mesh: the strongest (up to 8) bones of every vertex.
    void bind(const ufbx_mesh& mesh, const QVector<quint32>& source, Part& part)
    {
        if (mesh.skin_deformers.count == 0)
            return;
        const ufbx_skin_deformer& skin = *mesh.skin_deformers[0];
        if (skin.clusters.count == 0 || skin.clusters.count > 4096
            || skin.vertices.count < mesh.num_vertices)
            return;
        Skin own;
        for (const ufbx_skin_cluster* c : skin.clusters) {
            own.joints << (c->bone_node && int(c->bone_node->typed_id) < out.nodes.size()
                    ? int(c->bone_node->typed_id)
                    : -1);
            own.inverseBind << matrixOf(c->geometry_to_bone);
        }
        part.skin = int(out.skins.size());
        out.skins << own;
        part.influences = skin.max_weights_per_vertex > 4 ? 8 : 4;
        part.joints.fill(0, source.size() * part.influences);
        part.weights.fill(0, source.size() * part.influences);
        for (qsizetype v = 0; v < source.size(); ++v) {
            const ufbx_skin_vertex& sv = skin.vertices[source[v]];
            float sum = 0;
            // The weights of a vertex come strongest first.
            for (uint32_t k = 0; k < std::min<uint32_t>(sv.num_weights, part.influences); ++k) {
                const ufbx_skin_weight& w = skin.weights[sv.weight_begin + k];
                const qsizetype at = v * part.influences + k;
                part.joints[at] = quint16(w.cluster_index);
                part.weights[at] = std::max(0.0f, number(w.weight));
                sum += part.weights[at];
            }
            for (int k = 0; sum > 0 && k < part.influences; ++k)
                part.weights[v * part.influences + k] /= sum;
        }
    }

    /// The blend shapes of @p channels as morph targets of @p part.
    void morph(const QVector<quint32>& source, size_t vertices,
        const std::vector<const ufbx_blend_channel*>& channels, Part& part)
    {
        for (const ufbx_blend_channel* channel : channels) {
            Morph morph;
            const ufbx_blend_shape* shape = channel->target_shape;
            morphed += source.size();
            if (shape && morphed <= 16 * kMaxTriangles) {
                QVector<qsizetype> offset(qsizetype(vertices), -1);
                for (size_t i = 0; i < shape->num_offsets; ++i)
                    if (shape->offset_vertices[i] < vertices)
                        offset[shape->offset_vertices[i]] = qsizetype(i);
                const bool normals = shape->normal_offsets.count == shape->num_offsets;
                morph.positions.fill({}, source.size());
                if (normals)
                    morph.normals.fill({}, source.size());
                for (qsizetype v = 0; v < source.size(); ++v) {
                    const qsizetype i = offset[source[v]];
                    if (i < 0)
                        continue;
                    morph.positions[v] = vectorOf(shape->position_offsets[size_t(i)]);
                    if (normals)
                        morph.normals[v] = vectorOf(shape->normal_offsets[size_t(i)]);
                }
            }
            part.morphs << morph;
        }
    }

    void nodes()
    {
        // ufbx lists parents before their children, the root first.
        for (const ufbx_node* n : scene.nodes) {
            Node own;
            own.parent = n->parent ? int(n->parent->typed_id) : -1;
            const ufbx_transform& t = n->local_transform;
            own.translation = vectorOf(t.translation);
            own.rotation[0] = number(t.rotation.x);
            own.rotation[1] = number(t.rotation.y);
            own.rotation[2] = number(t.rotation.z);
            own.rotation[3] = number(t.rotation.w);
            own.scale = vectorOf(t.scale);
            out.nodes << own;
        }
        for (const ufbx_node* n : scene.nodes) {
            const ufbx_mesh* mesh = n->mesh;
            if (!mesh || !n->visible)
                continue;
            const int index = int(n->typed_id);
            std::vector<const ufbx_blend_channel*> channels;
            for (const ufbx_blend_deformer* d : mesh->blend_deformers)
                for (const ufbx_blend_channel* c : d->channels)
                    if (channels.size() < 256)
                        channels.push_back(c);
            for (size_t i = 0; i < channels.size(); ++i) {
                out.nodes[index].weights << number(channels[i]->weight);
                shapes[channels[i]->element_id] << qMakePair(index, int(i));
            }
            for (const ufbx_mesh_part& faces : mesh->material_parts) {
                const ufbx_material* material = faces.index < n->materials.count
                    ? n->materials[faces.index]
                    : faces.index < mesh->materials.count ? mesh->materials[faces.index]
                                                          : nullptr;
                part(*mesh, faces, index, material, channels);
                if (!out.error.isEmpty())
                    return;
            }
        }
    }

    template<typename Keys, typename Put>
    static bool keys(const Keys& from, int width, Channel& c, qint64& kept, Put&& put)
    {
        kept += qint64(from.count) * width;
        if (from.count == 0 || kept > kMaxKeys)
            return false;
        c.width = width;
        c.times.reserve(qsizetype(from.count));
        c.values.reserve(qsizetype(from.count) * width);
        for (const auto& key : from) {
            c.times << number(key.time);
            put(key.value, c.values);
        }
        return true;
    }

    /// Every animation stack, baked to keys that are joined by straight lines.
    void animations()
    {
        qint64 kept = 0;
        for (const ufbx_anim_stack* stack : scene.anim_stacks) {
            if (out.animations.size() >= 1000)
                break;
            Animation anim;
            anim.name = textOf(stack->name).left(80);
            ufbx_bake_opts opts = {};
            opts.trim_start_time = true;
            opts.temp_allocator.memory_limit = size_t(kMaxParseBytes);
            opts.result_allocator.memory_limit = size_t(kMaxParseBytes);
            const double length = stack->time_end - stack->time_begin;
            std::unique_ptr<ufbx_baked_anim, BakeFree> baked;
            if (length >= 0 && length <= 3600 && kept <= kMaxKeys)
                baked.reset(ufbx_bake_anim(&scene, stack->anim, &opts, nullptr));
            if (baked) {
                                const auto three = [](const ufbx_vec3& v, QVector<float>& to) {
                    to << number(v.x) << number(v.y) << number(v.z);
                };
                const auto four = [](const ufbx_quat& q, QVector<float>& to) {
                    to << number(q.x) << number(q.y) << number(q.z) << number(q.w);
                };
                for (const ufbx_baked_node& n : baked->nodes) {
                    if (int(n.typed_id) >= out.nodes.size())
                        continue;
                    Channel move, turn, size;
                    move.node = turn.node = size.node = int(n.typed_id);
                    turn.path = Channel::Turn;
                    size.path = Channel::Size;
                    if (keys(n.translation_keys, 3, move, kept, three))
                        anim.channels << move;
                    if (keys(n.rotation_keys, 4, turn, kept, four))
                        anim.channels << turn;
                    if (keys(n.scale_keys, 3, size, kept, three))
                        anim.channels << size;
                }
                for (const ufbx_baked_element& e : baked->elements) {
                    const auto where = shapes.constFind(e.element_id);
                    if (where == shapes.constEnd())
                        continue;
                    for (const ufbx_baked_prop& p : e.props) {
                        if (textOf(p.name) != QLatin1String("DeformPercent"))
                            continue;
                        for (const auto& [node, place] : *where) {
                            Channel c;
                            c.node = node;
                            c.path = Channel::Weights;
                            c.first = place;
                            if (keys(p.keys, 1, c, kept,
                                    [](const ufbx_vec3& v, QVector<float>& to) {
                                        to << number(v.x) / 100;
                                    }))
                                anim.channels << c;
                        }
                    }
                }
            }
            // Like glTF: an animation ends at its last key.
            for (const Channel& c : std::as_const(anim.channels))
                anim.duration = std::max(anim.duration, c.times.last());
            out.animations << anim;
        }
    }
};

} // namespace

void readFbx(const QByteArray& data, const QString& folder, Model& out)
{
    ufbx_load_opts opts = {};
    opts.temp_allocator.memory_limit = size_t(kMaxParseBytes);
    opts.result_allocator.memory_limit = size_t(kMaxParseBytes);
    opts.node_depth_limit = 64;
    opts.file_format = UFBX_FILE_FORMAT_FBX;
    opts.generate_missing_normals = true;
    opts.target_axes = ufbx_axes_right_handed_y_up;
    opts.target_unit_meters = 1;
    opts.space_conversion = UFBX_SPACE_CONVERSION_ADJUST_TRANSFORMS;
    // Offsets FBX keeps beside the node transform become nodes of their own.
    opts.geometry_transform_handling = UFBX_GEOMETRY_TRANSFORM_HANDLING_HELPER_NODES;
    opts.inherit_mode_handling = UFBX_INHERIT_MODE_HANDLING_HELPER_NODES;
    ufbx_error error;
    const std::unique_ptr<ufbx_scene, SceneFree> scene(
        ufbx_load_memory(data.constData(), size_t(data.size()), &opts, &error));
    if (!scene) {
        out.error = tr("The file is not an FBX model or is damaged.");
        return;
    }
    if (scene->nodes.count > size_t(kMaxNodes)) {
        out.error = tr("The file is not an FBX model or is damaged.");
        return;
    }
    FbxReader reader {*scene, folder, out, {}};
    reader.nodes();
    if (out.error.isEmpty())
        reader.animations();
}

} // namespace kk::render::model3d::detail
