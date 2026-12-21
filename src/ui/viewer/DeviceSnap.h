// SPDX-License-Identifier: GPL-3.0-or-later
// Device-pixel rounding for the GL viewer (GitHub issue 101: blurry picture at 75 % display scale).
// Truncating x, y, width and height separately (int(v * dpr)) at a fractional device pixel ratio
// gives a quad whose size and position are off by up to a pixel from the framebuffer, so the
// picture is resampled between pixel centres. Rounding the edges instead keeps the quad on whole
// device pixels and equal to the framebuffer size Qt allocates (size * dpr, rounded).
#pragma once

#include <QRect>
#include <QRectF>
#include <QSize>

#include <cmath>

namespace kk::devicesnap {

/// Framebuffer size of a widget: what QOpenGLWidget allocates (rounded, not truncated).
inline QSize framebufferSize(QSize widget, qreal dpr)
{
    return {int(std::lround(widget.width() * dpr)), int(std::lround(widget.height() * dpr))};
}

/// A logical rectangle in whole device pixels (top-left origin), edges rounded.
inline QRect toDevice(const QRectF& logical, qreal dpr)
{
    const int l = int(std::lround(logical.left() * dpr));
    const int t = int(std::lround(logical.top() * dpr));
    const int r = int(std::lround(logical.right() * dpr));
    const int b = int(std::lround(logical.bottom() * dpr));
    return QRect(QPoint(l, t), QSize(r - l, b - t));
}

} // namespace kk::devicesnap
