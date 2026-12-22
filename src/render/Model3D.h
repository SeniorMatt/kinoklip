// SPDX-License-Identifier: GPL-3.0-or-later
// Model3D — reads OBJ (with MTL) and glTF 2.0 / GLB files into meshes, materials, pictures, a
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
    enum Path { Move, Turn, Size };
    int node = 0;
    Path path = Move;
    bool step = false, cubic = false;
    QVector<float> times; ///< seconds, rising
    QVector<float> values; ///< 3 (or 4: a quaternion x y z w) per key; cubic: in, value, out
};

struct Node
{
    int parent = -1; ///< always before this node in Model::nodes
    bool hasMatrix = false;
    QMatrix4x4 matrix;
    QVector3D translation;
    float rotation[4] = {0, 0, 0, 1};
    QVector3D scale {1, 1, 1};
};

/// One mesh with one material, hanging from a node (@c node -1: the root).
struct Part
{
    int node = -1;
    scene3d::Mesh mesh; ///< model and textureNode unused
};

struct Model
{
    QVector<Node> nodes;
    QVector<Part> parts;
    QVector<Channel> channels; ///< of the first animation
    float duration = 0;        ///< of that animation, seconds
    QVector3D min, max;        ///< around everything at rest
    QString error;             ///< why nothing (or not all) could be read, translated
    QStringList warnings;

    /// Where node @p i sits at @p seconds of the animation (which repeats); @p animate false:
    /// the rest pose.
    [[nodiscard]] QVector<QMatrix4x4> placements(double seconds, bool animate) const;
};

/// Reads the model at @p path now (tests; load() keeps what it read).
[[nodiscard]] Model read(const QString& path);

/// The model at @p path, kept while the file does not change (looked at most every two seconds).
/// Thread-safe.
[[nodiscard]] std::shared_ptr<const Model> load(const QString& path);

/// The file @p name (from inside a model file) means, next to the model in @p folder; empty when
/// it is absolute, a URL, leaves the folder or does not exist.
[[nodiscard]] QString resolveInFolder(const QString& folder, const QString& name);

} // namespace kk::render::model3d
