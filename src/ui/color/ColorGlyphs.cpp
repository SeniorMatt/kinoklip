// SPDX-License-Identifier: GPL-3.0-or-later
// ColorGlyphs implementation: every glyph is drawn on a 16 x 16 grid with a round 1.4 px pen.
#include "ui/color/ColorGlyphs.h"

#include "ui/common/Icons.h"
#include "ui/common/StyleTokens.h"

#include <QHash>
#include <QPainter>
#include <QPainterPath>
#include <QPolygonF>

#include <cmath>

namespace kk {

namespace {

constexpr int kGlyphSize = 16;

void ring(QPainter& p, qreal cx, qreal cy, qreal r)
{
    p.drawEllipse(QPointF(cx, cy), r, r);
}

void dot(QPainter& p, const QColor& color, qreal cx, qreal cy, qreal r)
{
    p.save();
    p.setPen(Qt::NoPen);
    p.setBrush(color);
    p.drawEllipse(QPointF(cx, cy), r, r);
    p.restore();
}

void line(QPainter& p, qreal x1, qreal y1, qreal x2, qreal y2)
{
    p.drawLine(QPointF(x1, y1), QPointF(x2, y2));
}

void drawGlyph(QPainter& p, ColorGlyph glyph, const QColor& color)
{
    switch (glyph) {
    case ColorGlyph::Primaries:
        ring(p, 8, 8, 5.8);
        line(p, 8, 4.2, 8, 11.8);
        line(p, 4.2, 8, 11.8, 8);
        dot(p, color, 8, 8, 1.4);
        break;
    case ColorGlyph::RgbMixer:
        ring(p, 6.2, 6.3, 3.6);
        ring(p, 9.8, 6.3, 3.6);
        ring(p, 8, 9.6, 3.6);
        break;
    case ColorGlyph::Log: {
        line(p, 2.5, 2.5, 2.5, 13.5);
        line(p, 2.5, 13.5, 13.5, 13.5);
        QPainterPath path;
        path.moveTo(3.5, 12.5);
        path.cubicTo(5, 5, 8.5, 4, 13.5, 3.8);
        p.drawPath(path);
        break;
    }
    case ColorGlyph::Hdr:
        ring(p, 8, 8, 2.8);
        for (int i = 0; i < 8; ++i) {
            const qreal a = i * M_PI / 4;
            line(p, 8 + 4.6 * std::cos(a), 8 + 4.6 * std::sin(a), 8 + 6.6 * std::cos(a),
                8 + 6.6 * std::sin(a));
        }
        break;
    case ColorGlyph::Agx: {
        p.drawRoundedRect(QRectF(2.5, 2.5, 11, 11), 1.5, 1.5);
        QPainterPath path;
        path.moveTo(4.5, 11.5);
        path.cubicTo(8, 11.5, 8, 4.5, 11.5, 4.5);
        p.drawPath(path);
        break;
    }
    case ColorGlyph::Curves: {
        QPainterPath path;
        path.moveTo(3.5, 12.5);
        path.cubicTo(8, 12.5, 8, 3.5, 12.5, 3.5);
        p.drawPath(path);
        dot(p, color, 3.5, 12.5, 1.5);
        dot(p, color, 12.5, 3.5, 1.5);
        break;
    }
    case ColorGlyph::Warper:
        p.drawRect(QRectF(2.5, 2.5, 11, 11));
        line(p, 6.2, 2.5, 6.2, 13.5);
        line(p, 9.8, 2.5, 9.8, 13.5);
        line(p, 2.5, 6.2, 13.5, 6.2);
        line(p, 2.5, 9.8, 13.5, 9.8);
        dot(p, color, 9.8, 6.2, 2.0);
        break;
    case ColorGlyph::Qualifier:
        p.drawPolygon(QPolygonF({{4.8, 9.8}, {10, 4.6}, {11.8, 6.4}, {6.6, 11.6}}));
        line(p, 9.4, 3.2, 13, 6.8);
        line(p, 4.8, 9.8, 2.8, 13.2);
        line(p, 2.8, 13.2, 6.6, 11.6);
        break;
    case ColorGlyph::Windows:
        p.drawEllipse(QRectF(2, 2, 8.5, 8.5));
        p.drawRect(QRectF(6.5, 6.5, 7.5, 7.5));
        break;
    case ColorGlyph::Tracker:
        ring(p, 8, 8, 3.2);
        line(p, 8, 1.8, 8, 4.4);
        line(p, 8, 11.6, 8, 14.2);
        line(p, 1.8, 8, 4.4, 8);
        line(p, 11.6, 8, 14.2, 8);
        break;
    case ColorGlyph::Blur: {
        QPainterPath path;
        path.moveTo(8, 2.2);
        path.cubicTo(8, 2.2, 3.6, 7, 3.6, 10);
        path.cubicTo(3.6, 12.6, 5.5, 14, 8, 14);
        path.cubicTo(10.5, 14, 12.4, 12.6, 12.4, 10);
        path.cubicTo(12.4, 7, 8, 2.2, 8, 2.2);
        p.drawPath(path);
        break;
    }
    case ColorGlyph::CameraRaw:
        p.drawRect(QRectF(2.0, 5.0, 12, 8.5));
        p.drawPolyline(QPolygonF({{5, 5}, {6.2, 2.8}, {9.8, 2.8}, {11, 5}}));
        p.drawEllipse(QRectF(5.6, 6.8, 4.8, 4.8));
        break;
    case ColorGlyph::Sizing:
        p.drawRect(QRectF(5.2, 5.2, 5.6, 5.6));
        p.drawPolyline(QPolygonF({{2, 5.5}, {2, 2}, {5.5, 2}}));
        p.drawPolyline(QPolygonF({{14, 5.5}, {14, 2}, {10.5, 2}}));
        p.drawPolyline(QPolygonF({{2, 10.5}, {2, 14}, {5.5, 14}}));
        p.drawPolyline(QPolygonF({{14, 10.5}, {14, 14}, {10.5, 14}}));
        break;
    case ColorGlyph::Luts:
        p.drawPolygon(QPolygonF({{8, 2}, {13.5, 5}, {13.5, 11}, {8, 14}, {2.5, 11}, {2.5, 5}}));
        line(p, 8, 8, 2.5, 5);
        line(p, 8, 8, 13.5, 5);
        line(p, 8, 8, 8, 14);
        break;
    case ColorGlyph::Keyframes:
        p.drawPolygon(QPolygonF({{8, 2.5}, {13.5, 8}, {8, 13.5}, {2.5, 8}}));
        break;
    case ColorGlyph::Scopes:
        p.drawRect(QRectF(2.5, 3, 11, 10));
        p.drawPolyline(QPolygonF({{4, 10.5}, {6, 6.5}, {8, 9}, {10, 5.5}, {12, 8}}));
        break;
    case ColorGlyph::Key:
        ring(p, 5, 8, 2.6);
        line(p, 7.6, 8, 14, 8);
        line(p, 11.5, 8, 11.5, 10.5);
        line(p, 13.8, 8, 13.8, 10.5);
        break;
    case ColorGlyph::Lightbox:
        for (int row = 0; row < 3; ++row) {
            for (int col = 0; col < 3; ++col)
                p.drawRect(QRectF(2.5 + col * 4.0, 2.5 + row * 4.0, 3, 3));
        }
        break;
    case ColorGlyph::Highlight:
        p.drawPolygon(QPolygonF(
            {{8, 2}, {9.6, 6.4}, {14, 8}, {9.6, 9.6}, {8, 14}, {6.4, 9.6}, {2, 8}, {6.4, 6.4}}));
        break;
    case ColorGlyph::Wipe: {
        p.drawRect(QRectF(2.5, 3.5, 11, 9));
        QColor fill = color;
        fill.setAlphaF(fill.alphaF() * 0.45);
        p.fillRect(QRectF(2.5, 3.5, 5.5, 9), fill);
        line(p, 8, 2, 8, 14);
        break;
    }
    case ColorGlyph::Split:
        p.drawRect(QRectF(2.5, 3, 11, 10));
        line(p, 8, 3, 8, 13);
        line(p, 2.5, 8, 13.5, 8);
        break;
    case ColorGlyph::Bypass: {
        QPainterPath path;
        path.arcMoveTo(QRectF(3, 3.5, 10, 10), 120);
        path.arcTo(QRectF(3, 3.5, 10, 10), 120, -300);
        p.drawPath(path);
        line(p, 8, 1.8, 8, 7.2);
        break;
    }
    case ColorGlyph::ClipMode:
        p.drawRoundedRect(QRectF(2.5, 3.5, 11, 9), 1.2, 1.2);
        p.save();
        p.setPen(Qt::NoPen);
        p.setBrush(color);
        p.drawPolygon(QPolygonF({{6.6, 5.8}, {10.4, 8}, {6.6, 10.2}}));
        p.restore();
        break;
    case ColorGlyph::TimelineMode:
        p.drawRoundedRect(QRectF(2.5, 3.5, 7, 2.6), 0.8, 0.8);
        p.drawRoundedRect(QRectF(5.5, 6.7, 8, 2.6), 0.8, 0.8);
        p.drawRoundedRect(QRectF(2.5, 9.9, 5, 2.6), 0.8, 0.8);
        break;
    case ColorGlyph::PlayReverse:
        p.save();
        p.setPen(Qt::NoPen);
        p.setBrush(color);
        p.drawPolygon(QPolygonF({{12, 3.2}, {12, 12.8}, {4, 8}}));
        p.restore();
        break;
    case ColorGlyph::MagicMask: {
        QPen dashed = p.pen();
        dashed.setStyle(Qt::DashLine);
        p.save();
        p.setPen(dashed);
        p.drawRoundedRect(QRectF(1.8, 1.8, 12.4, 12.4), 2, 2);
        p.restore();
        ring(p, 8, 6.4, 2.2);
        QPainterPath body;
        body.moveTo(3.8, 13.2);
        body.cubicTo(4.2, 10.4, 5.8, 9.4, 8, 9.4);
        body.cubicTo(10.2, 9.4, 11.8, 10.4, 12.2, 13.2);
        p.drawPath(body);
        break;
    }
    case ColorGlyph::MotionEffects:
        p.drawRoundedRect(QRectF(7.2, 4.6, 6.4, 6.8), 1.2, 1.2);
        line(p, 1.8, 6.2, 5.2, 6.2);
        line(p, 1.8, 8, 5.2, 8);
        line(p, 1.8, 9.8, 5.2, 9.8);
        break;
    case ColorGlyph::ColorMatch:
        for (int row = 0; row < 2; ++row)
            for (int column = 0; column < 3; ++column)
                p.drawRoundedRect(QRectF(1.8 + column * 4.5, 4.0 + row * 4.5, 3.4, 3.4), 0.8, 0.8);
        break;
    }
}

/// The Kinoklip icon set's version of every glyph (used while the Kinoklip style is active): own
/// constructions on the same 16 px grid and 1.4 px round pen, a little more solid where a
/// glyph is a point or a pip.
void drawGlyphKinoklip(QPainter& p, ColorGlyph glyph, const QColor& color)
{
    auto fillOn = [&] {
        p.save();
        p.setPen(QPen(color, 1.0, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p.setBrush(color);
    };
    auto soft = [&](qreal alpha) {
        QColor c = color;
        c.setAlphaF(c.alphaF() * alpha);
        return c;
    };
    switch (glyph) {
    case ColorGlyph::Primaries:
        ring(p, 8, 8, 5.8);
        dot(p, color, 10.4, 5.6, 1.6);
        break;
    case ColorGlyph::RgbMixer:
        for (int i = 0; i < 3; ++i) {
            const qreal y = 4.2 + i * 3.8;
            const qreal x = 5.0 + ((i * 5) % 3) * 2.6;
            line(p, 2.5, y, x - 1.8, y);
            line(p, x + 1.8, y, 13.5, y);
            ring(p, x, y, 1.5);
        }
        break;
    case ColorGlyph::Log: {
        QPainterPath path;
        path.moveTo(2.5, 13.5);
        path.cubicTo(3, 6, 8, 3.2, 13.5, 3);
        p.drawPath(path);
        dot(p, color, 2.7, 13.2, 1.3);
        break;
    }
    case ColorGlyph::Hdr: {
        QPainterPath path;
        path.arcMoveTo(QRectF(4.2, 6.7, 7.6, 7.6), 0);
        path.arcTo(QRectF(4.2, 6.7, 7.6, 7.6), 0, 180);
        p.drawPath(path);
        line(p, 2, 10.5, 14, 10.5);
        line(p, 8, 2.2, 8, 4.2);
        line(p, 3.2, 4.4, 4.5, 5.8);
        line(p, 12.8, 4.4, 11.5, 5.8);
        break;
    }
    case ColorGlyph::Agx: {
        QPainterPath path;
        path.moveTo(2.5, 12.5);
        path.cubicTo(8.5, 12.5, 7.5, 3.5, 13.5, 3.5);
        p.drawPath(path);
        line(p, 2.5, 3.5, 5, 3.5);
        line(p, 11, 12.5, 13.5, 12.5);
        break;
    }
    case ColorGlyph::Curves: {
        QPainterPath path;
        path.moveTo(2.5, 11.5);
        path.cubicTo(6.5, 11.5, 5, 4.5, 8, 8);
        path.cubicTo(11, 11.5, 9.5, 4.5, 13.5, 4.5);
        p.drawPath(path);
        p.save();
        p.setBrush(soft(0.4));
        ring(p, 8, 8, 1.7);
        p.restore();
        break;
    }
    case ColorGlyph::Warper:
        for (int row = 0; row < 3; ++row) {
            for (int col = 0; col < 3; ++col) {
                if (row == 1 && col == 1)
                    continue;
                dot(p, color, 3.5 + col * 4.5, 3.5 + row * 4.5, 1.0);
            }
        }
        ring(p, 8.6, 7.6, 1.9);
        break;
    case ColorGlyph::Qualifier:
        line(p, 3.2, 12.8, 8.6, 7.4);
        p.drawEllipse(QPointF(11, 5), 2.6, 2.6);
        break;
    case ColorGlyph::Windows: {
        QPen dashed = p.pen();
        dashed.setStyle(Qt::DashLine);
        p.save();
        p.setPen(dashed);
        ring(p, 8, 8, 5.5);
        p.restore();
        dot(p, color, 8, 2.5, 1.2);
        dot(p, color, 8, 13.5, 1.2);
        dot(p, color, 2.5, 8, 1.2);
        dot(p, color, 13.5, 8, 1.2);
        break;
    }
    case ColorGlyph::Tracker:
        dot(p, color, 5, 8, 1.5);
        for (const qreal r : {3.6, 6.8}) {
            QPainterPath path;
            path.arcMoveTo(QRectF(5 - r, 8 - r, 2 * r, 2 * r), -45);
            path.arcTo(QRectF(5 - r, 8 - r, 2 * r, 2 * r), -45, 90);
            p.drawPath(path);
        }
        break;
    case ColorGlyph::Blur:
        ring(p, 8, 8, 5.8);
        p.save();
        p.setBrush(soft(0.35));
        ring(p, 8, 8, 3.2);
        p.restore();
        dot(p, color, 8, 8, 1.1);
        break;
    case ColorGlyph::CameraRaw:
        p.drawRect(QRectF(2.0, 5.0, 12, 8.5));
        p.drawPolyline(QPolygonF({{5, 5}, {6.2, 2.8}, {9.8, 2.8}, {11, 5}}));
        p.drawEllipse(QRectF(5.6, 6.8, 4.8, 4.8));
        break;
    case ColorGlyph::Sizing:
        p.drawRoundedRect(QRectF(2.5, 2.5, 11, 11), 1.5, 1.5);
        p.save();
        p.setBrush(soft(0.4));
        p.drawRoundedRect(QRectF(5.5, 5.5, 5, 5), 0.8, 0.8);
        p.restore();
        break;
    case ColorGlyph::Luts:
        p.drawPolygon(QPolygonF({{8, 2.5}, {13.5, 5.2}, {8, 7.9}, {2.5, 5.2}}));
        p.drawPolyline(QPolygonF({{2.5, 8.4}, {8, 11.1}, {13.5, 8.4}}));
        p.drawPolyline(QPolygonF({{2.5, 11.4}, {8, 14.1}, {13.5, 11.4}}));
        break;
    case ColorGlyph::Keyframes:
        fillOn();
        p.drawPolygon(QPolygonF({{8, 4}, {12, 8}, {8, 12}, {4, 8}}));
        p.restore();
        line(p, 1.8, 8, 3.2, 8);
        line(p, 12.8, 8, 14.2, 8);
        break;
    case ColorGlyph::Scopes:
        for (int i = 0; i < 5; ++i) {
            const qreal h[] = {3, 6.5, 9, 5.5, 4};
            line(p, 3 + i * 2.5, 13.5, 3 + i * 2.5, 13.5 - h[i]);
        }
        break;
    case ColorGlyph::Key:
        p.drawRoundedRect(QRectF(2.5, 2.5, 11, 11), 2, 2);
        fillOn();
        p.drawPolygon(QPolygonF({{13, 6.5}, {13, 13}, {6.5, 13}}));
        p.restore();
        break;
    case ColorGlyph::Lightbox:
        for (int row = 0; row < 2; ++row) {
            for (int col = 0; col < 2; ++col) {
                p.save();
                if (row == 0 && col == 0)
                    p.setBrush(soft(0.4));
                p.drawRoundedRect(QRectF(2.5 + col * 5.8, 2.5 + row * 5.8, 5.2, 5.2), 1.2, 1.2);
                p.restore();
            }
        }
        break;
    case ColorGlyph::Highlight: {
        fillOn();
        QPainterPath star;
        star.moveTo(7, 2.5);
        star.quadTo(7.4, 7.4, 12, 8);
        star.quadTo(7.4, 8.6, 7, 13.5);
        star.quadTo(6.6, 8.6, 2, 8);
        star.quadTo(6.6, 7.4, 7, 2.5);
        p.drawPath(star);
        p.restore();
        dot(p, color, 12.2, 3.6, 1.0);
        break;
    }
    case ColorGlyph::Wipe:
        p.drawRoundedRect(QRectF(2.5, 3, 11, 10), 1.5, 1.5);
        fillOn();
        p.setBrush(soft(0.45));
        p.drawPolygon(QPolygonF({{3.4, 12.2}, {12.6, 3.8}, {12.6, 12.2}}));
        p.restore();
        break;
    case ColorGlyph::Split:
        p.save();
        p.setBrush(soft(0.4));
        p.drawRoundedRect(QRectF(2.5, 3.5, 4.6, 9), 1.2, 1.2);
        p.restore();
        p.drawRoundedRect(QRectF(8.9, 3.5, 4.6, 9), 1.2, 1.2);
        break;
    case ColorGlyph::Bypass:
        p.drawPolyline(QPolygonF({{2.5, 11}, {5, 11}, {5, 5.5}, {11, 5.5}, {11, 11}, {13.5, 11}}));
        break;
    case ColorGlyph::ClipMode:
        p.drawRoundedRect(QRectF(2.5, 4, 11, 8), 1.6, 1.6);
        line(p, 6.4, 4, 6.4, 12);
        dot(p, color, 10, 8, 1.2);
        break;
    case ColorGlyph::TimelineMode:
        p.drawRoundedRect(QRectF(2.5, 3.5, 6.5, 3), 0.8, 0.8);
        p.drawRoundedRect(QRectF(6.5, 9.5, 7, 3), 0.8, 0.8);
        line(p, 10.8, 2, 10.8, 3.5);
        break;
    case ColorGlyph::PlayReverse:
        fillOn();
        p.drawPolygon(QPolygonF({{12.2, 3.4}, {12.2, 12.6}, {4, 8}}));
        p.restore();
        break;
    case ColorGlyph::MagicMask: {
        QPen dashed = p.pen();
        dashed.setStyle(Qt::DashLine);
        p.save();
        p.setPen(dashed);
        p.drawRoundedRect(QRectF(1.6, 1.6, 12.8, 12.8), 2.5, 2.5);
        p.restore();
        p.save();
        p.setPen(Qt::NoPen);
        p.setBrush(color);
        p.drawEllipse(QPointF(8, 6.3), 2.3, 2.3);
        QPainterPath body;
        body.moveTo(3.9, 13.4);
        body.cubicTo(4.3, 10.5, 5.9, 9.5, 8, 9.5);
        body.cubicTo(10.1, 9.5, 11.7, 10.5, 12.1, 13.4);
        body.closeSubpath();
        p.drawPath(body);
        p.restore();
        break;
    }
    case ColorGlyph::MotionEffects:
        p.drawRoundedRect(QRectF(7.2, 4.4, 6.8, 7.2), 1.4, 1.4);
        line(p, 1.6, 6, 5.2, 6);
        line(p, 1.6, 8, 5.2, 8);
        line(p, 1.6, 10, 5.2, 10);
        break;
    case ColorGlyph::ColorMatch:
        for (int row = 0; row < 2; ++row)
            for (int column = 0; column < 3; ++column)
                p.drawRoundedRect(QRectF(1.8 + column * 4.5, 4.0 + row * 4.5, 3.4, 3.4), 0.8, 0.8);
        break;
    }
}

} // namespace

QIcon colorGlyph(ColorGlyph glyph)
{
    constexpr qreal kNormalOpacity = 0.8;
    static QHash<int, QIcon> cache;
    if (const auto it = cache.constFind(int(glyph)); it != cache.cend())
        return *it;
    QIcon icon = paletteIcon(
        QStringLiteral("color-glyph-%1").arg(int(glyph)),
        [glyph](QPainter& p, const QSizeF& size, const QColor& color) {
            p.scale(size.width() / kGlyphSize, size.height() / kGlyphSize);
            p.setPen(QPen(color, 1.4, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            p.setBrush(Qt::NoBrush);
            if (style::resolveLook() && style::kinoklipActive()) // Resolve look only
                drawGlyphKinoklip(p, glyph, color);
            else
                drawGlyph(p, glyph, color);
        },
        kNormalOpacity);
    cache.insert(int(glyph), icon);
    return icon;
}

} // namespace kk
