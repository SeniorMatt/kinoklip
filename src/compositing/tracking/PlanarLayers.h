// SPDX-License-Identifier: GPL-3.0-or-later
// PlanarLayers — the spline shapes of the Planar Tracker (spec 348). Every layer is a closed
// spline drawn on a flat part of the picture; the pixels inside it are tracked, minus the shapes
// of the layers above it (they are in front). A layer's track is where the four corners of its
// reference box went, frame by frame. Positions are normalised like the node parameters
// (x from the left, y from the BOTTOM).
#pragma once

#include "compositing/tracking/PointTracker.h"
#include "core/Animation.h"

#include <QImage>
#include <QPointF>
#include <QPolygonF>
#include <QSizeF>
#include <QString>
#include <QTransform>
#include <QVector>

#include <array>
#include <map>

namespace kk::tracking {

struct PlanarLayer
{
    QString name;
    int64_t refFrame = 0; ///< the comp frame the shape was drawn on
    QVector<QPointF> points; ///< the spline's points as they are on refFrame
    /// The box the track refers to: left, bottom, right, top (normalised), set by the analysis.
    std::array<double, 4> box {0, 0, 0, 0};
    /// Comp frame -> where the box's corners are (top-left, top-right, bottom-right, bottom-left).
    std::map<int64_t, std::array<double, 8>> track;

    [[nodiscard]] bool isTracked() const { return !track.empty(); }
};

/// The layers, the top (front) one first.
using PlanarLayers = QVector<PlanarLayer>;

[[nodiscard]] QString encodeLayers(const PlanarLayers& layers);
[[nodiscard]] PlanarLayers decodeLayers(const QString& text);

/// The closed spline through @p points (Catmull-Rom), as a polygon; in the points' units.
[[nodiscard]] QPolygonF splinePolygon(const QVector<QPointF>& points);

/// The box of @p layer's spline on its reference frame: left, bottom, right, top.
[[nodiscard]] std::array<double, 4> shapeBox(const PlanarLayer& layer);

/// The motion of @p layer from its reference frame to @p frame, in frame pixels (y down) of a
/// picture of @p size. Frames outside the track take its nearest end; no track: the identity.
[[nodiscard]] QTransform layerMotion(const PlanarLayer& layer, int64_t frame, QSizeF size);

/// The shape of @p layer on @p frame, in frame pixels of a picture of @p size.
[[nodiscard]] QPolygonF layerShape(const PlanarLayer& layer, int64_t frame, QSizeF size);

/// White where layer @p index is visible on @p frame (its shape, moved by @p motion, minus the
/// shapes of the layers above on that frame), transparent elsewhere; premultiplied ARGB.
[[nodiscard]] QImage layerMatte(const PlanarLayers& layers, int index, int64_t frame,
    QSize size, const QTransform* motion = nullptr);

/// Where corner @p corner of the Planar Tracker's surface is on @p frame: the tracked (or
/// placed) position plus the correction keyframed by hand.
[[nodiscard]] double surfaceCorner(
    const ParamSet& params, int corner, bool y, int64_t frame, double fallback);

} // namespace kk::tracking
