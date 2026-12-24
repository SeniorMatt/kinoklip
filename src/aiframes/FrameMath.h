// SPDX-License-Identifier: GPL-3.0-or-later
// FrameMath — the picture maths around the frame models (spec 383), free of the runtime: tiles with
// feathered overlaps (a large picture does not fit a model at once) and the last resize.
// Pictures are QImage::Format_RGBA64_Premultiplied.
#pragma once

#include <QImage>
#include <QRect>
#include <QVector>

#include <functional>

namespace kk::aiframes {

/// Tile rectangles covering @p size in raster order: at most @p tile on a side, neighbours share at
/// least @p overlap pixels; the last tile of a row ends at the picture's edge.
[[nodiscard]] QVector<QRect> tileRects(QSize size, int tile, int overlap);

/// Runs @p run for every tile (it returns the tile's picture, @p scale times as large) and joins
/// them, cross-fading the overlaps so no seam shows. @p step is told (done, total) before each
/// tile and may return false to stop. @return a null image if stopped or a tile failed.
[[nodiscard]] QImage runTiled(QSize size, int tile, int overlap, int scale,
    const std::function<QImage(const QRect&)>& run, const std::function<bool(int, int)>& step);

/// The times Super Scale enlarges a picture @p source wide that fills @p fitted of the timeline:
/// @p choice is ClipAttributes::superScale. 1 = leave it alone.
[[nodiscard]] int superScaleFactor(int choice, double source, double fitted);

/// Unsharp mask over the colour channels; @p amount 0 returns the picture unchanged.
[[nodiscard]] QImage sharpened(const QImage& image, float amount);

/// The alpha of @p from (resized if needed) put on @p to, colours kept at or below it. Models see
/// colour only, so clips with transparency keep theirs this way.
void applyAlpha(QImage& to, const QImage& from);

} // namespace kk::aiframes
