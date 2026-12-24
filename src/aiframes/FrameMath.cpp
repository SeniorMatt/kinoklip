// SPDX-License-Identifier: GPL-3.0-or-later
#include "aiframes/FrameMath.h"

#include <QRgba64>

#include <algorithm>
#include <cmath>
#include <vector>

namespace kk::aiframes {

namespace {

std::vector<int> starts(int length, int tile, int overlap)
{
    std::vector<int> out {0};
    while (out.back() + tile < length)
        out.push_back(std::min(out.back() + tile - overlap, length - tile));
    return out;
}

/// Weight of the new tile at pixel @p i of an overlap @p n pixels wide with what is already there.
float ramp(int i, int n)
{
    return i < n ? (float(i) + 0.5f) / float(n) : 1.0f;
}

} // namespace

QVector<QRect> tileRects(QSize size, int tile, int overlap)
{
    QVector<QRect> out;
    if (size.isEmpty() || tile <= overlap)
        return out;
    for (const int y : starts(size.height(), tile, overlap))
        for (const int x : starts(size.width(), tile, overlap))
            out.push_back(QRect(x, y, std::min(tile, size.width()), std::min(tile, size.height())));
    return out;
}

namespace {

/// @p src over @p dst at (@p atX, @p atY), fading in over the first @p left columns and @p top rows.
void fadeIn(QImage& dst, const QImage& src, int atX, int atY, int left, int top)
{
    for (int y = 0; y < src.height(); ++y) {
        const auto* s = reinterpret_cast<const quint16*>(src.constScanLine(y));
        auto* d = reinterpret_cast<quint16*>(dst.scanLine(atY + y)) + qsizetype(atX) * 4;
        const float wy = ramp(y, top);
        for (int x = 0; x < src.width(); ++x) {
            const float w = wy * ramp(x, left);
            for (int c = 0; c < 4; ++c) {
                const int k = x * 4 + c;
                d[k] = w >= 1.0f
                    ? s[k]
                    : quint16(std::lround(float(d[k]) + (float(s[k]) - float(d[k])) * w));
            }
        }
    }
}

} // namespace

QImage runTiled(QSize size, int tile, int overlap, int scale,
    const std::function<QImage(const QRect&)>& run, const std::function<bool(int, int)>& step)
{
    const QVector<QRect> tiles = tileRects(size, tile, overlap);
    QImage out(size * scale, QImage::Format_RGBA64_Premultiplied);
    if (tiles.isEmpty() || out.isNull())
        return {};
    // A row of tiles is joined sideways first and then faded over the rows above, so the corners
    // where four tiles meet have no step either.
    QImage row(size.width() * scale, tiles.first().height() * scale,
        QImage::Format_RGBA64_Premultiplied);
    int rowBottom = 0, prevRight = 0;
    for (int i = 0; i < tiles.size(); ++i) {
        if (step && !step(i, int(tiles.size())))
            return {};
        const QRect r = tiles.at(i);
        const QImage piece = run(r);
        if (piece.size() != r.size() * scale)
            return {};
        fadeIn(row, piece.convertToFormat(QImage::Format_RGBA64_Premultiplied), r.x() * scale, 0,
            std::max(0, prevRight - r.x()) * scale, 0);
        prevRight = r.x() + r.width();
        if (i + 1 == tiles.size() || tiles.at(i + 1).y() != r.y()) {
            fadeIn(out, row, 0, r.y() * scale, 0, std::max(0, rowBottom - r.y()) * scale);
            rowBottom = r.y() + r.height();
            prevRight = 0;
        }
    }
    return out;
}

int superScaleFactor(int choice, double source, double fitted)
{
    if (choice >= 2)
        return std::min(choice, 4);
    if (choice != 1 || source <= 0)
        return 1;
    return std::clamp(int(std::ceil(fitted / source - 0.01)), 1, 4);
}

QImage sharpened(const QImage& image, float amount)
{
    if (amount <= 0.0f || image.isNull())
        return image;
    const QImage src = image.convertToFormat(QImage::Format_RGBA64_Premultiplied);
    QImage out = src.copy();
    const int w = src.width(), h = src.height();
    for (int y = 0; y < h; ++y) {
        const quint16* rows[3];
        for (int i = 0; i < 3; ++i)
            rows[i] = reinterpret_cast<const quint16*>(
                src.constScanLine(std::clamp(y + i - 1, 0, h - 1)));
        auto* d = reinterpret_cast<quint16*>(out.scanLine(y));
        for (int x = 0; x < w; ++x) {
            const int xl = std::max(0, x - 1) * 4, xm = x * 4, xr = std::min(w - 1, x + 1) * 4;
            for (int c = 0; c < 3; ++c) {
                // 3x3 binomial blur
                const float blur = (float(rows[0][xl + c]) + 2.f * float(rows[0][xm + c])
                                       + float(rows[0][xr + c]) + 2.f * float(rows[1][xl + c])
                                       + 4.f * float(rows[1][xm + c]) + 2.f * float(rows[1][xr + c])
                                       + float(rows[2][xl + c]) + 2.f * float(rows[2][xm + c])
                                       + float(rows[2][xr + c]))
                    / 16.f;
                const float v = float(rows[1][xm + c]) + amount * (float(rows[1][xm + c]) - blur);
                d[xm + c] = quint16(std::clamp(v, 0.f, float(rows[1][xm + 3])) + 0.5f);
            }
        }
    }
    return out;
}

void applyAlpha(QImage& to, const QImage& from)
{
    QImage alpha = from.size() == to.size()
        ? from
        : from.scaled(to.size(), Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
    alpha = alpha.convertToFormat(QImage::Format_RGBA64_Premultiplied);
    for (int y = 0; y < to.height(); ++y) {
        const auto* a = reinterpret_cast<const quint16*>(alpha.constScanLine(y));
        auto* d = reinterpret_cast<quint16*>(to.scanLine(y));
        for (int x = 0; x < to.width(); ++x) {
            const quint16 v = a[x * 4 + 3];
            d[x * 4 + 3] = v;
            for (int c = 0; c < 3; ++c)
                d[x * 4 + c] = std::min(d[x * 4 + c], v);
        }
    }
}

} // namespace kk::aiframes
