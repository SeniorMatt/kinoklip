// SPDX-License-Identifier: GPL-3.0-or-later
#include "matting/MatteStrokes.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

#include <algorithm>
#include <cmath>
#include <limits>
#include <vector>

namespace kk::matting {

namespace {

const char* const kTools[] = {"keep", "remove", "erase"};
const char* const kRanges[] = {"frame", "next", "clip"};

int indexOf(const char* const (&names)[3], const QString& name, int fallback)
{
    for (int i = 0; i < 3; ++i)
        if (name == QLatin1String(names[i]))
            return i;
    return fallback;
}

/// How much of the stroke covers each pixel of a @p w x @p h picture (0..1), inside @p box.
std::vector<float> coverage(const BrushStroke& s, int w, int h, QRect* box)
{
    const double radius = std::max(0.5, s.size * w / 2.0);
    // Half a pixel of antialiasing even for a hard brush.
    const double inner = std::max(0.0, radius * (1.0 - std::clamp(s.softness, 0.0, 1.0)) - 0.5);
    const double outer = radius + 0.5;
    QRectF bounds;
    QVector<QPointF> pts;
    pts.reserve(s.points.size());
    for (const QPointF& p : s.points)
        pts.push_back({p.x() * w, p.y() * h});
    for (const QPointF& p : pts)
        bounds |= QRectF(p.x() - outer, p.y() - outer, 2 * outer, 2 * outer);
    *box = bounds.toAlignedRect().intersected(QRect(0, 0, w, h));
    if (box->isEmpty())
        return {};
    std::vector<float> cover(size_t(box->width()) * size_t(box->height()), 0.f);
    for (int i = 0; i < std::max<int>(1, int(pts.size()) - 1); ++i) {
        const QPointF a = pts[i];
        const QPointF b = pts[std::min<int>(i + 1, int(pts.size()) - 1)];
        const QPointF d = b - a;
        const double len2 = d.x() * d.x() + d.y() * d.y();
        const QRect seg = QRectF(a, b)
                              .normalized()
                              .adjusted(-outer, -outer, outer, outer)
                              .toAlignedRect()
                              .intersected(*box);
        for (int y = seg.top(); y <= seg.bottom(); ++y) {
            for (int x = seg.left(); x <= seg.right(); ++x) {
                const double px = x + 0.5 - a.x();
                const double py = y + 0.5 - a.y();
                const double t
                    = len2 > 0 ? std::clamp((px * d.x() + py * d.y()) / len2, 0.0, 1.0) : 0.0;
                const double dist = std::hypot(px - t * d.x(), py - t * d.y());
                if (dist >= outer)
                    continue;
                const double u = std::clamp((outer - dist) / (outer - inner), 0.0, 1.0);
                float& c = cover[size_t(y - box->top()) * size_t(box->width())
                    + size_t(x - box->left())];
                c = std::max(c, float(u * u * (3.0 - 2.0 * u)));
            }
        }
    }
    return cover;
}

} // namespace

QString strokesToText(const QVector<BrushStroke>& strokes)
{
    if (strokes.isEmpty())
        return {};
    QJsonArray all;
    for (const BrushStroke& s : strokes) {
        QJsonArray points;
        for (const QPointF& p : s.points) {
            points.append(std::round(p.x() * 1e5) / 1e5);
            points.append(std::round(p.y() * 1e5) / 1e5);
        }
        all.append(QJsonObject {{QStringLiteral("tool"), QLatin1String(kTools[int(s.tool)])},
            {QStringLiteral("range"), QLatin1String(kRanges[int(s.range)])},
            {QStringLiteral("size"), s.size}, {QStringLiteral("soft"), s.softness},
            {QStringLiteral("t"), qint64(s.timeUs)}, {QStringLiteral("half"), qint64(s.halfUs)},
            {QStringLiteral("p"), points}});
    }
    return QString::fromUtf8(QJsonDocument(all).toJson(QJsonDocument::Compact));
}

QVector<BrushStroke> strokesFromText(const QString& text)
{
    QVector<BrushStroke> out;
    const QJsonArray all = QJsonDocument::fromJson(text.toUtf8()).array();
    for (const QJsonValue& v : all) {
        const QJsonObject o = v.toObject();
        BrushStroke s;
        s.tool = BrushStroke::Tool(indexOf(kTools, o.value(QStringLiteral("tool")).toString(), 0));
        s.range
            = BrushStroke::Range(indexOf(kRanges, o.value(QStringLiteral("range")).toString(), 1));
        s.size = std::clamp(o.value(QStringLiteral("size")).toDouble(0.05), 0.001, 1.0);
        s.softness = std::clamp(o.value(QStringLiteral("soft")).toDouble(0.4), 0.0, 1.0);
        s.timeUs = o.value(QStringLiteral("t")).toInteger();
        s.halfUs = std::max<qint64>(1, o.value(QStringLiteral("half")).toInteger(20000));
        const QJsonArray points = o.value(QStringLiteral("p")).toArray();
        for (qsizetype i = 0; i + 1 < points.size(); i += 2)
            s.points.push_back({points[i].toDouble(), points[i + 1].toDouble()});
        if (!s.points.isEmpty())
            out.push_back(std::move(s));
    }
    return out;
}

QVector<int> activeStrokes(const QVector<BrushStroke>& strokes, int64_t timeUs)
{
    QVector<int> out;
    for (int i = 0; i < strokes.size(); ++i) {
        const BrushStroke& s = strokes[i];
        bool on = s.range == BrushStroke::Range::Clip
            || std::abs(timeUs - s.timeUs) <= s.halfUs;
        if (!on && s.range == BrushStroke::Range::UntilNext && timeUs > s.timeUs) {
            int64_t next = std::numeric_limits<int64_t>::max();
            for (const BrushStroke& o : strokes)
                if (o.timeUs > s.timeUs + s.halfUs)
                    next = std::min(next, o.timeUs - o.halfUs);
            on = timeUs < next;
        }
        if (on)
            out.push_back(i);
    }
    return out;
}

QImage applyStrokes(
    const QImage& matte, const QVector<BrushStroke>& strokes, const QVector<int>& active)
{
    if (matte.isNull() || active.isEmpty())
        return matte;
    const QImage model = matte.convertToFormat(QImage::Format_Grayscale8);
    QImage out = model.copy();
    for (const int index : active) {
        const BrushStroke& s = strokes[index];
        QRect box;
        const std::vector<float> cover = coverage(s, out.width(), out.height(), &box);
        for (int y = box.top(); !cover.empty() && y <= box.bottom(); ++y) {
            uchar* line = out.scanLine(y);
            const uchar* original = model.constScanLine(y);
            const float* c = cover.data() + size_t(y - box.top()) * size_t(box.width());
            for (int x = box.left(); x <= box.right(); ++x, ++c) {
                const float to = s.tool == BrushStroke::Tool::Keep ? 255.f
                    : s.tool == BrushStroke::Tool::Remove          ? 0.f
                                                                   : float(original[x]);
                line[x] = uchar(std::lround(float(line[x]) + (to - float(line[x])) * *c));
            }
        }
    }
    return out;
}

QImage strokeOverlay(
    const QVector<BrushStroke>& strokes, const QVector<int>& active, QSize size)
{
    QImage out(size, QImage::Format_ARGB32_Premultiplied);
    out.fill(Qt::transparent);
    for (const int index : active) {
        const BrushStroke& s = strokes[index];
        QRect box;
        const std::vector<float> cover = coverage(s, out.width(), out.height(), &box);
        // Premultiplied target of the tool: translucent green or red, or nothing.
        const int alpha = s.tool == BrushStroke::Tool::Erase ? 0 : 120;
        const int r = s.tool == BrushStroke::Tool::Remove ? alpha : 0;
        const int g = s.tool == BrushStroke::Tool::Keep ? alpha : 0;
        for (int y = box.top(); !cover.empty() && y <= box.bottom(); ++y) {
            auto* line = reinterpret_cast<QRgb*>(out.scanLine(y));
            const float* c = cover.data() + size_t(y - box.top()) * size_t(box.width());
            for (int x = box.left(); x <= box.right(); ++x, ++c) {
                auto mix = [c](int from, int to) { return int(std::lround(from + (to - from) * *c)); };
                line[x] = qRgba(mix(qRed(line[x]), r), mix(qGreen(line[x]), g),
                    mix(qBlue(line[x]), 0), mix(qAlpha(line[x]), alpha));
            }
        }
    }
    return out;
}

} // namespace kk::matting
