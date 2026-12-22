// SPDX-License-Identifier: GPL-3.0-or-later
// Gizmo3D implementation (spec 349, 350).
#include "render/Gizmo3D.h"

#include "core/NodeRegistry.h"

#include <QLineF>
#include <QVector4D>

#include <algorithm>
#include <cmath>
#include <numbers>

namespace kk::render::gizmo3d {

namespace k = nodekeys;

namespace {

constexpr double kDeg = 180.0 / std::numbers::pi;
constexpr double kHitPixels = 7.0;
constexpr double kMoveStep = 0.1;
constexpr double kTurnStep = 15.0;
constexpr double kScaleStep = 0.1;
constexpr double kMinScale = 0.0001;

double distanceToSegment(const QPointF& p, const QPointF& a, const QPointF& b)
{
    const QPointF d = b - a;
    const double len = d.x() * d.x() + d.y() * d.y();
    const double t = len > 0
        ? std::clamp(((p.x() - a.x()) * d.x() + (p.y() - a.y()) * d.y()) / len, 0.0, 1.0)
        : 0.0;
    return QLineF(p, a + d * t).length();
}

int axisOf(Part p)
{
    return p == Part::X ? 0 : p == Part::Y ? 1 : p == Part::Z ? 2 : -1;
}

/// The two axes of a plane handle.
std::pair<int, int> planeOf(Part p)
{
    if (p == Part::XY)
        return {0, 1};
    if (p == Part::YZ)
        return {1, 2};
    if (p == Part::XZ)
        return {0, 2};
    return {-1, -1};
}

/// How far along the line origin + t * axis the point nearest to the ray lies.
std::optional<double> alongAxis(const QVector3D& origin, const QVector3D& axis,
    const std::pair<QVector3D, QVector3D>& ray)
{
    const QVector3D w = origin - ray.first;
    const double b = QVector3D::dotProduct(axis, ray.second);
    const double d = QVector3D::dotProduct(axis, w);
    const double e = QVector3D::dotProduct(ray.second, w);
    const double den = 1.0 - b * b;
    if (den < 1e-4)
        return std::nullopt; // looking along the axis
    return (b * e - d) / den;
}

std::optional<QVector3D> onPlane(const QVector3D& origin, const QVector3D& normal,
    const std::pair<QVector3D, QVector3D>& ray)
{
    const double den = QVector3D::dotProduct(normal, ray.second);
    if (std::abs(den) < 0.02)
        return std::nullopt; // seen edge on
    const double t = QVector3D::dotProduct(normal, origin - ray.first) / den;
    return ray.first + float(t) * ray.second;
}

double snapped(double v, double step, bool snap)
{
    return snap ? std::round(v / step) * step : v;
}

double nearestTurn(double angle, double near)
{
    return angle + 360.0 * std::round((near - angle) / 360.0);
}

} // namespace

std::optional<QPointF> View::project(const QVector3D& p) const
{
    const QVector4D c = viewProj.map(QVector4D(p, 1));
    if (c.w() <= 1e-6f || c.z() < -c.w())
        return std::nullopt;
    return QPointF(rect.left() + (c.x() / c.w() * 0.5 + 0.5) * rect.width(),
        rect.top() + (0.5 - c.y() / c.w() * 0.5) * rect.height());
}

std::pair<QVector3D, QVector3D> View::ray(const QPointF& pos) const
{
    const float x = float((pos.x() - rect.left()) / std::max(1.0, rect.width()) * 2 - 1);
    const float y = float(1 - (pos.y() - rect.top()) / std::max(1.0, rect.height()) * 2);
    const QMatrix4x4 inv = viewProj.inverted();
    const QVector4D a = inv.map(QVector4D(x, y, -1, 1));
    const QVector4D b = inv.map(QVector4D(x, y, 0, 1));
    const QVector3D from = a.toVector3D() / a.w();
    const QVector3D to = b.toVector3D() / b.w();
    return {from, (to - from).normalized()};
}

double View::unitsPerPixel(const QVector3D& p) const
{
    // One picture-wide step in clip space at the depth of p, through the projection's x row.
    const float w = viewProj.map(QVector4D(p, 1)).w();
    const QVector3D xRow(viewProj(0, 0), viewProj(0, 1), viewProj(0, 2));
    const double scale = xRow.length() * rect.width() * 0.5;
    return scale > 0 ? std::abs(w) / scale : 0.01;
}

Gizmo gizmoFor(const View& view, const QMatrix4x4& world, Mode mode, bool local, double pixels)
{
    Gizmo g;
    g.mode = mode;
    g.origin = world.column(3).toVector3D();
    if (local || mode == Mode::Scale) {
        const QMatrix4x4 r = rotationOf(world);
        for (int i = 0; i < 3; ++i)
            g.axes[size_t(i)] = r.column(i).toVector3D();
    }
    g.length = float(std::max(1e-6, view.unitsPerPixel(g.origin) * pixels));
    return g;
}

QVector<Shape> shapesOf(const Gizmo& g, const View& view)
{
    QVector<Shape> out;
    const std::optional<QPointF> centre = view.project(g.origin);
    if (!centre)
        return out;
    constexpr Part axes[] = {Part::X, Part::Y, Part::Z};
    if (g.mode == Mode::Rotate) {
        for (int i = 0; i < 3; ++i) {
            const QVector3D u = g.axes[size_t((i + 1) % 3)], v = g.axes[size_t((i + 2) % 3)];
            Shape s;
            s.part = axes[i];
            for (int n = 0; n <= 64; ++n) {
                const double a = 2 * std::numbers::pi * n / 64;
                const auto p = view.project(
                    g.origin + g.length * (float(std::cos(a)) * u + float(std::sin(a)) * v));
                if (p)
                    s.points << *p;
            }
            if (s.points.size() > 1)
                out << s;
        }
        return out;
    }
    constexpr Part planes[] = {Part::YZ, Part::XZ, Part::XY};
    for (int i = 0; i < 3; ++i) {
        // Plane i spans the two axes that are not i.
        const QVector3D u = g.axes[size_t(i == 0 ? 1 : 0)], v = g.axes[size_t(i == 2 ? 1 : 2)];
        const QVector3D normal = QVector3D::crossProduct(u, v).normalized();
        const QVector3D toEye = view.orthographic ? -view.forward : (view.eye - g.origin).normalized();
        if (std::abs(QVector3D::dotProduct(normal, toEye)) < 0.15f)
            continue; // edge on: nothing to grab
        Shape s;
        s.part = planes[i];
        s.area = true;
        for (const auto& [a, b] : {std::pair {0.25f, 0.25f}, {0.5f, 0.25f}, {0.5f, 0.5f}, {0.25f, 0.5f}}) {
            const auto p = view.project(g.origin + g.length * (a * u + b * v));
            if (p)
                s.points << *p;
        }
        if (s.points.size() == 4)
            out << s;
    }
    for (int i = 0; i < 3; ++i) {
        const auto end = view.project(g.origin + g.length * g.axes[size_t(i)]);
        if (!end || QLineF(*centre, *end).length() < 8)
            continue; // pointing at the camera
        out << Shape {axes[i], QPolygonF {*centre, *end}, false};
    }
    Shape box {Part::Centre, {}, true};
    for (const QPointF& d : {QPointF(-6, -6), QPointF(6, -6), QPointF(6, 6), QPointF(-6, 6)})
        box.points << *centre + d;
    out << box;
    return out;
}

Part hit(const QVector<Shape>& shapes, const QPointF& pos)
{
    // The centre box first, then the plane squares, then the nearest line.
    for (auto it = shapes.crbegin(); it != shapes.crend(); ++it) {
        if (it->part == Part::Centre && it->points.containsPoint(pos, Qt::OddEvenFill))
            return it->part;
    }
    for (const Shape& s : shapes) {
        if (s.area && s.part != Part::Centre && s.points.containsPoint(pos, Qt::OddEvenFill))
            return s.part;
    }
    Part best = Part::None;
    double bestDistance = kHitPixels;
    for (const Shape& s : shapes) {
        if (s.area)
            continue;
        for (int i = 0; i + 1 < s.points.size(); ++i) {
            const double d = distanceToSegment(pos, s.points[i], s.points[i + 1]);
            if (d < bestDistance) {
                bestDistance = d;
                best = s.part;
            }
        }
    }
    return best;
}

QMatrix4x4 rotationOf(const QMatrix4x4& m)
{
    QVector3D x = m.column(0).toVector3D().normalized();
    QVector3D y = m.column(1).toVector3D();
    y = (y - QVector3D::dotProduct(y, x) * x).normalized();
    QVector3D z = QVector3D::crossProduct(x, y);
    if (QVector3D::dotProduct(z, m.column(2).toVector3D()) < 0)
        z = -z;
    QMatrix4x4 r;
    r.setColumn(0, QVector4D(x, 0));
    r.setColumn(1, QVector4D(y, 0));
    r.setColumn(2, QVector4D(z, 0));
    return r;
}

QVector3D eulerOf(const QMatrix4x4& r, const QVector3D& near)
{
    const double s = std::clamp(-double(r(2, 0)), -1.0, 1.0);
    double x = 0, y = std::asin(s) * kDeg, z = 0;
    if (std::abs(s) < 0.99999) {
        x = std::atan2(double(r(2, 1)), double(r(2, 2))) * kDeg;
        z = std::atan2(double(r(1, 0)), double(r(0, 0))) * kDeg;
    } else {
        // Looking straight along Y: only the sum of X and Z counts; keep Z as it was.
        z = near.z();
        const double rest = std::atan2(double(-r(1, 2)), double(r(1, 1))) * kDeg;
        x = s > 0 ? z + std::atan2(double(r(0, 1)), double(r(1, 1))) * kDeg : rest - z;
    }
    const auto close = [&near](double a, double b, double c) {
        return QVector3D(float(nearestTurn(a, near.x())), float(nearestTurn(b, near.y())),
            float(nearestTurn(c, near.z())));
    };
    // The same turn written the other way; the one nearer the start keeps keyframes smooth.
    const QVector3D first = close(x, y, z), second = close(x + 180, 180 - y, z + 180);
    return (first - near).lengthSquared() <= (second - near).lengthSquared() ? first : second;
}

Values dragged(const Gizmo& g, const View& view, Part part, const QPointF& from, const QPointF& to,
    const Values& start, const QMatrix4x4& parent, bool snap)
{
    Values out;
    const std::optional<QPointF> centre = view.project(g.origin);
    if (part == Part::None || !centre)
        return out;
    const int axis = axisOf(part);
    if (g.mode == Mode::Move) {
        QVector3D move;
        if (axis >= 0) {
            const QVector3D a = g.axes[size_t(axis)];
            const auto t0 = alongAxis(g.origin, a, view.ray(from));
            const auto t1 = alongAxis(g.origin, a, view.ray(to));
            if (!t0 || !t1)
                return out;
            move = float(snapped(*t1 - *t0, kMoveStep, snap)) * a;
        } else {
            const auto [i, j] = planeOf(part);
            const QVector3D normal = i < 0
                ? view.forward
                : QVector3D::crossProduct(g.axes[size_t(i)], g.axes[size_t(j)]).normalized();
            const auto p0 = onPlane(g.origin, normal, view.ray(from));
            const auto p1 = onPlane(g.origin, normal, view.ray(to));
            if (!p0 || !p1)
                return out;
            const QVector3D d = *p1 - *p0;
            if (i < 0) {
                move = snap ? QVector3D(float(snapped(d.x(), kMoveStep, true)),
                           float(snapped(d.y(), kMoveStep, true)),
                           float(snapped(d.z(), kMoveStep, true)))
                            : d;
            } else {
                for (int n : {i, j}) {
                    const QVector3D a = g.axes[size_t(n)];
                    move += float(snapped(QVector3D::dotProduct(d, a), kMoveStep, snap)) * a;
                }
            }
        }
        const QVector3D local = parent.inverted().mapVector(move);
        const QString keys[] = {k::TranslateX, k::TranslateY, k::TranslateZ};
        for (int i = 0; i < 3; ++i) {
            if (std::abs(local[i]) > 1e-6f)
                out.insert(keys[i], start.value(keys[i]) + double(local[i]));
        }
        return out;
    }
    if (g.mode == Mode::Rotate) {
        if (axis < 0)
            return out;
        const auto angleAt = [&centre](const QPointF& p) {
            return std::atan2(centre->y() - p.y(), p.x() - centre->x()) * kDeg;
        };
        double turn = std::remainder(angleAt(to) - angleAt(from), 360.0);
        const QVector3D a = g.axes[size_t(axis)];
        const QVector3D toEye = view.orthographic ? -view.forward : view.eye - g.origin;
        if (QVector3D::dotProduct(a, toEye) < 0)
            turn = -turn; // seen from behind, the screen turns the other way
        turn = snapped(turn, kTurnStep, snap);
        const QVector3D was(float(start.value(k::RotateX)), float(start.value(k::RotateY)),
            float(start.value(k::RotateZ)));
        QMatrix4x4 local;
        local.rotate(was.z(), 0, 0, 1);
        local.rotate(was.y(), 0, 1, 0);
        local.rotate(was.x(), 1, 0, 0);
        const QMatrix4x4 above = rotationOf(parent);
        QMatrix4x4 turned;
        turned.rotate(float(turn), a);
        const QVector3D e = eulerOf(above.transposed() * turned * above * local, was);
        const QString keys[] = {k::RotateX, k::RotateY, k::RotateZ};
        for (int i = 0; i < 3; ++i) {
            if (std::abs(e[i] - was[i]) > 1e-3f)
                out.insert(keys[i], std::round(double(e[i]) * 1000) / 1000);
        }
        return out;
    }
    // Scale: how much further from the centre the pointer is, along the handle.
    const auto scaledValue = [&](const QString& key, double factor) {
        const double v = std::max(kMinScale, start.value(key, 1.0) * factor);
        out.insert(key, snap ? std::max(kScaleStep, snapped(v, kScaleStep, true)) : v);
    };
    const auto ratio = [&centre](const QPointF& a, const QPointF& b, const QPointF& dir) {
        const double base = QPointF::dotProduct(a - *centre, dir);
        return std::abs(base) > 1e-3 ? std::max(0.0, QPointF::dotProduct(b - *centre, dir) / base)
                                     : 1.0;
    };
    if (part == Part::Centre) {
        // Dragging right or up grows, 100 px doubles.
        const QPointF d = to - from;
        scaledValue(k::ScaleUniform, std::max(0.0, 1.0 + (d.x() - d.y()) / 100.0));
        return out;
    }
    const QString keys[] = {k::ScaleX, k::ScaleY, k::ScaleZ};
    if (axis >= 0) {
        const auto end = view.project(g.origin + g.length * g.axes[size_t(axis)]);
        if (end)
            scaledValue(keys[axis], ratio(from, to, *end - *centre));
        return out;
    }
    const auto [i, j] = planeOf(part);
    const double base = QLineF(*centre, from).length();
    const double factor = base > 1e-3 ? QLineF(*centre, to).length() / base : 1.0;
    scaledValue(keys[i], factor);
    scaledValue(keys[j], factor);
    return out;
}

std::pair<QMatrix4x4, double> navigated(const QMatrix4x4& world, double distance, Navigation kind,
    double dx, double dy, double viewportWidth, double angleOfView)
{
    const QMatrix4x4 r = rotationOf(world);
    const QVector3D right = r.column(0).toVector3D();
    const QVector3D up = r.column(1).toVector3D();
    const QVector3D forward = -r.column(2).toVector3D();
    const QVector3D position = world.column(3).toVector3D();
    const QVector3D pivot = position + float(distance) * forward;
    QMatrix4x4 out = r;
    out.setColumn(3, QVector4D(position, 1));
    if (kind == Navigation::Orbit) {
        QMatrix4x4 yaw;
        yaw.rotate(float(-dx * 0.5), 0, 1, 0);
        // The pitch turns about the camera's right axis as it is after the yaw.
        QMatrix4x4 pitch;
        pitch.rotate(float(-dy * 0.5), yaw.mapVector(right));
        QMatrix4x4 m;
        m.translate(pivot);
        m *= pitch * yaw;
        m.translate(-pivot);
        return {m * out, distance};
    }
    if (kind == Navigation::Pan) {
        const double perPixel = 2.0 * distance * std::tan(angleOfView / kDeg / 2)
            / std::max(1.0, viewportWidth);
        out.setColumn(3,
            QVector4D(position + float(perPixel) * (-float(dx) * right + float(dy) * up), 1));
        return {out, distance};
    }
    const double next = std::clamp(distance * std::pow(0.9, dy), 0.05, 5000.0);
    out.setColumn(3, QVector4D(pivot - float(next) * forward, 1));
    return {out, next};
}

Values cameraValues(const QMatrix4x4& world, const QMatrix4x4& parent, const Values& start)
{
    const QVector3D t = parent.inverted().map(world.column(3).toVector3D());
    const QVector3D e = eulerOf(rotationOf(parent).transposed() * rotationOf(world),
        QVector3D(float(start.value(k::RotateX)), float(start.value(k::RotateY)),
            float(start.value(k::RotateZ))));
    return {{k::TranslateX, double(t.x())}, {k::TranslateY, double(t.y())},
        {k::TranslateZ, double(t.z())}, {k::RotateX, double(e.x())}, {k::RotateY, double(e.y())},
        {k::RotateZ, double(e.z())}};
}

} // namespace kk::render::gizmo3d
