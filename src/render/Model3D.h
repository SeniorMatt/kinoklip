// SPDX-License-Identifier: GPL-3.0-or-later
// Model3D — reads OBJ (with MTL), FBX and glTF 2.0 / GLB files into meshes, materials, pictures, a
// node tree and node animation (spec 352). Files are untrusted: every size and index is checked,
// and a file may only refer to files inside its own folder.
#pragma once

#include "render/CompScene3D.h"

#include <QString>
#include <QStringList>

#include <memory>

namespace kk::render::model3d {

/// Limits of what is read.
constexpr qint64 kMaxFileBytes = 256LL * 1024 * 1024; ///< the file and each file it names
constexpr qint64 kMaxTriangles = 1000000;             ///< in all parts together
constexpr int kMaxPictureSide = 2048;                 ///< larger pictures are scaled down

/// Keyframes of one value of a node.
struct Channel
{
    enum Path { Move, Turn, Size, Weights };
    int node = 0;
    Path path = Move;
    bool step = false, cubic = false;
    int width = 3; ///< values per key: 3, 4 (a quaternion x y z w) or one per morph target
    int first = 0; ///< Weights: the first morph target they are for
    QVector<float> times; ///< seconds, rising
    QVector<float> values; ///< @c width per key; cubic: in, value, out
};

struct Animation
{
    QString name;
    QVector<Channel> channels;
    float duration = 0; ///< seconds
};

struct Node
{
    int parent = -1; ///< always before this node in Model::nodes
    bool hasMatrix = false;
    QMatrix4x4 matrix;
    QVector3D translation;
    float rotation[4] = {0, 0, 0, 1};
    QVector3D scale {1, 1, 1};
    QVector<float> weights; ///< of the morph targets of its mesh
};

/// The bones of a skinned mesh.
struct Skin
{
    QVector<int> joints; ///< node indices (-1: not in the scene)
    QVector<QMatrix4x4> inverseBind; ///< one per joint
};

/// A shape the mesh can be blended towards: what is added at weight 1.
struct Morph
{
    QVector<QVector3D> positions, normals; ///< one per vertex, or empty
};

/// One mesh with one material, hanging from a node (@c node -1: the root).
struct Part
{
    int node = -1;
    scene3d::Mesh mesh; ///< model and textureNode unused
    int skin = -1; ///< into Model::skins; a skinned part ignores its own node's place
    int influences = 0; ///< bones per vertex (4 or 8)
    QVector<quint16> joints; ///< @c influences per vertex, into Skin::joints
    QVector<float> weights; ///< the same size; they add up to 1 (or 0: not bound)
    QVector<Morph> morphs;
    bool flat = false; ///< came without normals: flat ones, made again after deforming

    [[nodiscard]] bool deforms() const { return skin >= 0 || !morphs.isEmpty(); }
};

/// The model at one moment.
struct Pose
{
    QVector<QMatrix4x4> nodes; ///< where each node sits
    QVector<QVector<float>> weights; ///< the morph weights of each node
};

struct Model
{
    QVector<Node> nodes;
    QVector<Part> parts;
    QVector<Skin> skins;
    QVector<Animation> animations;
    QVector3D min, max; ///< around everything at rest
    QStringList files; ///< the files beside the model it reads (data, materials, pictures)
    QString error; ///< why nothing (or not all) could be read, translated
    QStringList warnings;

    /// The second of animation @p animation that shows at @p seconds: repeating with @p loop,
    /// else held at its ends.
    [[nodiscard]] double localTime(int animation, double seconds, bool loop) const;
    /// Animation @p animation at @p seconds; an animation that does not exist (-1): the rest pose.
    [[nodiscard]] Pose pose(int animation, double seconds, bool loop = true) const;
    /// Where the nodes sit at @p seconds of the first animation; @p animate false: at rest.
    [[nodiscard]] QVector<QMatrix4x4> placements(double seconds, bool animate) const
    {
        return pose(animate ? 0 : -1, seconds).nodes;
    }
};

/// The meshes of @p model in @p pose, ready to draw: bones and morph targets applied, and each
/// mesh's @c model set to its place inside the model. Parts that do not deform share their arrays.
[[nodiscard]] QVector<scene3d::Mesh> posed(const Model& model, const Pose& pose);

/// posed() kept for the last moments asked for, so a frame drawn again has the very same arrays.
/// Thread-safe.
[[nodiscard]] std::shared_ptr<const QVector<scene3d::Mesh>> meshesAt(
    const std::shared_ptr<const Model>& model, int animation, double seconds, bool loop);

/// The animation @p choice means: "2:Run" (place and name; the name wins when the file's
/// order changed), "Run" or "2". Nothing, or nothing that fits: the first, or the nearest.
[[nodiscard]] int animationIndex(const Model& model, const QString& choice);

/// The choice string of animation @p i ("2:Run").
[[nodiscard]] QString animationChoice(const Model& model, int i);

/// True for the file names read() takes (by extension).
[[nodiscard]] bool isModelFile(const QString& path);

/// Reads the model at @p path now (tests; load() keeps what it read).
[[nodiscard]] Model read(const QString& path);

/// The model at @p path, kept while the file does not change (looked at most every two seconds).
/// Thread-safe.
[[nodiscard]] std::shared_ptr<const Model> load(const QString& path);

/// The file @p name (from inside a model file) means, next to the model in @p folder; empty when
/// it is absolute, a URL, leaves the folder or does not exist.
[[nodiscard]] QString resolveInFolder(const QString& folder, const QString& name);

} // namespace kk::render::model3d
