// SPDX-License-Identifier: GPL-3.0-or-later
// CameraData — what a Camera Tracker node keeps (tracks, solve, the ground the user set) as one
// string in the node's parameters, so it is saved with the project and undone with it; and the
// solved camera in the coordinates of the 3D nodes (right handed, Y up, a camera looks along
// minus Z).
#pragma once

#include "compositing/tracking/camera/CameraSolver.h"

#include <QSet>
#include <QString>

#include <optional>

namespace kk::camtrack {

struct CameraData
{
    TrackSet tracks;
    SolveResult solve;
    /// The user's ground, origin and scale: scene = scale * turn * solved + shift.
    double scale = 1;
    M3 turn;
    V3 shift;

    [[nodiscard]] QString encode() const;
    /// nullopt for an empty or damaged string.
    [[nodiscard]] static std::optional<CameraData> decode(const QString& text);
    friend bool operator==(const CameraData&, const CameraData&) = default;
};

/// A camera of the 3D nodes: place, and Rotate X / Y / Z in degrees (applied X first).
struct ScenePose
{
    V3 position;
    V3 degrees;
};

/// The solved world laid into the 3D scene. Before the user sets anything, the first camera
/// sits where the default Camera3D sits and the middle depth of the points is the plane Z = 0,
/// so a Text3D with default settings is seen in the middle of the first frame.
class SceneMapping
{
public:
    explicit SceneMapping(const CameraData& data);
    [[nodiscard]] V3 point(V3 solved) const;
    /// The camera of data frame @p frame (held at the nearest solved frame); @p previous keeps
    /// the angles continuous.
    [[nodiscard]] ScenePose pose(int frame, const ScenePose* previous = nullptr) const;
    /// The scene points of the tracks @p ids that have one (all for an empty set).
    [[nodiscard]] std::vector<V3> points(const QSet<int>& ids = {}) const;

private:
    const CameraData& m_data;
    M3 m_base; ///< solved -> the first camera's axes
    V3 m_centre;
    double m_scale = 1;
};

/// Makes the plane through the points of @p ids the ground (Y = 0, their middle the origin).
/// False with fewer than three points or when they lie on one line.
[[nodiscard]] bool setGroundPlane(CameraData& data, const QSet<int>& ids);
/// Moves the origin to the middle of the points of @p ids.
[[nodiscard]] bool setOrigin(CameraData& data, const QSet<int>& ids);
/// Scales the scene so that the two points of @p ids are @p distance units apart.
[[nodiscard]] bool setScale(CameraData& data, const QSet<int>& ids, double distance);

/// How good a solve is, from its average error: 0 good, 1 usable, 2 poor (@p width of the
/// analysis picture).
[[nodiscard]] int solveQuality(double error, int width);

} // namespace kk::camtrack
