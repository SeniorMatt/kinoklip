// SPDX-License-Identifier: GPL-3.0-or-later
// Gizmo3D — the move / turn / scale handles of the 3D viewer (spec 349) and the moves of a scene
// camera by navigating (spec 350). Pure maths: the handles in widget coordinates, what a pointer
// hits, and the parameter values a drag gives. The widget is ui/comp/Scene3DOverlay.
#pragma once

#include <QHash>
#include <QMatrix4x4>
#include <QPointF>
#include <QPolygonF>
#include <QRectF>
#include <QString>
#include <QVector3D>
#include <QVector>

#include <array>
#include <optional>

namespace kk::render::gizmo3d {

enum class Mode { Move, Rotate, Scale };
/// What a handle acts on: one axis, one plane, or all (Centre).
enum class Part { None, X, Y, Z, XY, YZ, XZ, Centre };

/// How scene points reach the widget.
struct View
{
    QMatrix4x4 viewProj;
    QVector3D eye;
    QVector3D forward; ///< the way the camera looks
    QRectF rect; ///< the picture in widget coordinates
    bool orthographic = false;

    [[nodiscard]] std::optional<QPointF> project(const QVector3D& p) const;
    /// The ray under widget position @p pos (origin, unit direction).
    [[nodiscard]] std::pair<QVector3D, QVector3D> ray(const QPointF& pos) const;
    /// Scene units one widget pixel covers at @p p.
    [[nodiscard]] double unitsPerPixel(const QVector3D& p) const;
};

struct Gizmo
{
    Mode mode = Mode::Move;
    QVector3D origin;
    std::array<QVector3D, 3> axes {QVector3D(1, 0, 0), QVector3D(0, 1, 0), QVector3D(0, 0, 1)};
    float length = 1; ///< scene units
};

/// The gizmo of a node placed at @p world: world axes, or the node's own with @p local (scaling is
/// always along the node's own). The arms are @p pixels long on screen.
[[nodiscard]] Gizmo gizmoFor(const View& view, const QMatrix4x4& world, Mode mode, bool local,
    double pixels = 90);

struct Shape
{
    Part part = Part::None;
    QPolygonF points; ///< a line / ring, or the outline of an area
    bool area = false; ///< filled: a plane square or the centre box
};

/// The handles of @p g in drawing order.
[[nodiscard]] QVector<Shape> shapesOf(const Gizmo& g, const View& view);
/// The handle under @p pos (areas before lines; within 7 px of a line).
[[nodiscard]] Part hit(const QVector<Shape>& shapes, const QPointF& pos);

/// The Translate / Rotate / Scale values of a node, keyed by nodekeys.
using Values = QHash<QString, double>;

/// The values after dragging @p part from @p from to @p to: only the ones that change. @p start
/// holds the node's values at the press, @p parent is everything above it. @p snap: 0.1 units,
/// 15 degrees, scale steps of 0.1.
[[nodiscard]] Values dragged(const Gizmo& g, const View& view, Part part, const QPointF& from,
    const QPointF& to, const Values& start, const QMatrix4x4& parent, bool snap);

/// Rotate X / Y / Z in degrees of the turn @p r (Rz * Ry * Rx), the solution nearest @p near.
[[nodiscard]] QVector3D eulerOf(const QMatrix4x4& r, const QVector3D& near);
/// @p m without its move and scale: the three axes made orthonormal.
[[nodiscard]] QMatrix4x4 rotationOf(const QMatrix4x4& m);

enum class Navigation { Orbit, Pan, Zoom };

/// A camera at @p world moved as the 3D viewer's free camera moves: turned about the point
/// @p distance in front of it, shifted, or (Zoom, @p dy = wheel notches) moved in and out.
/// Returns the new placement and distance.
[[nodiscard]] std::pair<QMatrix4x4, double> navigated(const QMatrix4x4& world, double distance,
    Navigation kind, double dx, double dy, double viewportWidth, double angleOfView);

/// Translate and Rotate values that put a camera under @p parent at @p world.
[[nodiscard]] Values cameraValues(const QMatrix4x4& world, const QMatrix4x4& parent,
    const Values& start);

} // namespace kk::render::gizmo3d
