// SPDX-License-Identifier: GPL-3.0-or-later
#include "compositing/tracking/PlanarLayers.h"

#include "core/NodeRegistry.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPainter>
#include <QPainterPath>

#include <algorithm>
#include <cmath>

namespace kk::tracking {

namespace {

constexpr int kSteps = 16; ///< polygon points per spline segment

double rounded(double v)
{
    return std::round(v * 1e6) / 1e6;
}

/// The four corners of a box in pixels (y down), in the track's order.
QPolygonF boxPixels(const std::array<double, 4>& box, QSizeF size)
{
    const double l = box[0] * size.width(), r = box[2] * size.width();
    const double b = (1 - box[1]) * size.height(), t = (1 - box[3]) * size.height();
    return QPolygonF({QPointF(l, t), QPointF(r, t), QPointF(r, b), QPointF(l, b)});
}

} // namespace

QString encodeLayers(const PlanarLayers& layers)
{
    if (layers.isEmpty())
        return {};
    QJsonArray all;
    for (const PlanarLayer& layer : layers) {
        QJsonArray points, box, track;
        for (const QPointF& p : layer.points) {
            points.append(rounded(p.x()));
            points.append(rounded(p.y()));
        }
        for (const double v : layer.box)
            box.append(rounded(v));
        for (const auto& [frame, corners] : layer.track) {
            QJsonArray row {double(frame)};
            for (const double v : corners)
                row.append(rounded(v));
            track.append(row);
        }
        all.append(QJsonObject {{QStringLiteral("name"), layer.name},
            {QStringLiteral("ref"), double(layer.refFrame)}, {QStringLiteral("points"), points},
            {QStringLiteral("box"), box}, {QStringLiteral("track"), track}});
    }
    return QString::fromUtf8(QJsonDocument(all).toJson(QJsonDocument::Compact));
}

PlanarLayers decodeLayers(const QString& text)
{
    PlanarLayers layers;
    const QJsonArray all = QJsonDocument::fromJson(text.toUtf8()).array();
    for (const QJsonValue& value : all) {
        const QJsonObject o = value.toObject();
        PlanarLayer layer;
        layer.name = o.value(QStringLiteral("name")).toString();
        layer.refFrame = int64_t(o.value(QStringLiteral("ref")).toDouble());
        const QJsonArray points = o.value(QStringLiteral("points")).toArray();
        for (qsizetype i = 0; i + 1 < points.size(); i += 2)
            layer.points.append(QPointF(points[i].toDouble(), points[i + 1].toDouble()));
        const QJsonArray box = o.value(QStringLiteral("box")).toArray();
        for (qsizetype i = 0; i < 4 && i < box.size(); ++i)
            layer.box[size_t(i)] = box[i].toDouble();
        for (const QJsonValue& row : o.value(QStringLiteral("track")).toArray()) {
            const QJsonArray r = row.toArray();
            if (r.size() != 9)
                continue;
            std::array<double, 8> corners {};
            for (int i = 0; i < 8; ++i)
                corners[size_t(i)] = r[i + 1].toDouble();
            layer.track[int64_t(r[0].toDouble())] = corners;
        }
        if (layer.points.size() >= 3)
            layers.append(layer);
    }
    return layers;
}

QPolygonF splinePolygon(const QVector<QPointF>& points)
{
    QPolygonF out;
    const qsizetype n = points.size();
    if (n < 3) {
        for (const QPointF& p : points)
            out << p;
        return out;
    }
    for (qsizetype i = 0; i < n; ++i) {
        const QPointF a = points[(i + n - 1) % n], b = points[i], c = points[(i + 1) % n],
                      d = points[(i + 2) % n];
        for (int k = 0; k < kSteps; ++k) {
            const double t = double(k) / kSteps, t2 = t * t, t3 = t2 * t;
            out << 0.5
                    * (2 * b + (c - a) * t + (2 * a - 5 * b + 4 * c - d) * t2
                        + (3 * b - a - 3 * c + d) * t3);
        }
    }
    return out;
}

std::array<double, 4> shapeBox(const PlanarLayer& layer)
{
    const QRectF r = splinePolygon(layer.points).boundingRect();
    return {r.left(), r.top(), r.right(), r.bottom()}; // y up: QRectF's top is the lower side
}

QTransform layerMotion(const PlanarLayer& layer, int64_t frame, QSizeF size)
{
    if (layer.track.empty())
        return {};
    auto it = layer.track.lower_bound(frame);
    if (it == layer.track.end())
        --it;
    else if (it->first != frame && it != layer.track.begin()) {
        const auto before = std::prev(it);
        if (frame - before->first <= it->first - frame)
            it = before;
    }
    QPolygonF to;
    for (int i = 0; i < 4; ++i)
        to << QPointF(it->second[size_t(2 * i)] * size.width(),
            (1 - it->second[size_t(2 * i + 1)]) * size.height());
    QTransform t;
    return QTransform::quadToQuad(boxPixels(layer.box, size), to, t) ? t : QTransform();
}

QPolygonF layerShape(const PlanarLayer& layer, int64_t frame, QSizeF size)
{
    QVector<QPointF> px;
    px.reserve(layer.points.size());
    for (const QPointF& p : layer.points)
        px.append(QPointF(p.x() * size.width(), (1 - p.y()) * size.height()));
    return layerMotion(layer, frame, size).map(splinePolygon(px));
}

QImage layerMatte(const PlanarLayers& layers, int index, int64_t frame, QSize size,
    const QTransform* motion)
{
    QImage out(size, QImage::Format_ARGB32_Premultiplied);
    out.fill(Qt::transparent);
    if (index < 0 || index >= layers.size())
        return out;
    QPainter p(&out);
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(Qt::NoPen);
    p.setBrush(Qt::white);
    QPolygonF own;
    if (motion) {
        QVector<QPointF> px;
        for (const QPointF& pt : layers[index].points)
            px.append(QPointF(pt.x() * size.width(), (1 - pt.y()) * size.height()));
        own = motion->map(splinePolygon(px));
    } else {
        own = layerShape(layers[index], frame, size);
    }
    p.drawPolygon(own, Qt::WindingFill);
    p.setCompositionMode(QPainter::CompositionMode_DestinationOut);
    for (int i = 0; i < index; ++i)
        p.drawPolygon(layerShape(layers[i], frame, size), Qt::WindingFill);
    return out;
}

double surfaceCorner(const ParamSet& params, int corner, bool y, int64_t frame, double fallback)
{
    return params.value(nodekeys::planarCorner(corner, y), frame, fallback)
        + params.value(nodekeys::planarAdjust(corner, y), frame, 0.0);
}

} // namespace kk::tracking
