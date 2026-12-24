// SPDX-License-Identifier: GPL-3.0-or-later
// MatteStrokes — the Keep / Remove brush of Background Removal (spec 375): strokes the user
// paints to correct the model's matte. They are saved as one text value of the effect
// (fxkeys::BgStrokes), so they travel with the project, copies and undo like any parameter.
// Positions are fractions of the source picture, times are source times, so the strokes stay on
// their footage when the clip is moved, trimmed or resized.
#pragma once

#include <QImage>
#include <QPointF>
#include <QString>
#include <QVector>

#include <cstdint>

namespace kk::matting {

struct BrushStroke
{
    enum class Tool : quint8 { Keep, Remove, Erase };
    /// On which source frames the stroke applies.
    enum class Range : quint8 { Frame, UntilNext, Clip };

    Tool tool = Tool::Keep;
    Range range = Range::UntilNext;
    double size = 0.05; ///< brush diameter, fraction of the picture width
    double softness = 0.4; ///< 0 hard edge .. 1 fades from the centre
    int64_t timeUs = 0; ///< source time of the frame it was painted on
    int64_t halfUs = 20000; ///< half a frame: times this close are the same frame
    QVector<QPointF> points; ///< x 0..1 from the left, y 0..1 from the top
    friend bool operator==(const BrushStroke&, const BrushStroke&) = default;
};

/// The strokes as text (compact JSON) and back. Unknown or broken text gives no strokes.
[[nodiscard]] QString strokesToText(const QVector<BrushStroke>& strokes);
[[nodiscard]] QVector<BrushStroke> strokesFromText(const QString& text);

/// Indices of the strokes that apply at source time @p timeUs, in painting order. "Until next"
/// lasts up to the next later frame that has a stroke of its own.
[[nodiscard]] QVector<int> activeStrokes(const QVector<BrushStroke>& strokes, int64_t timeUs);

/// @p matte (Grayscale8) with the strokes @p active applied in order: Keep blends towards white,
/// Remove towards black, Erase back towards the model's own matte. Computed here, not by the
/// graphics card, so every renderer gets the same pixels.
[[nodiscard]] QImage applyStrokes(
    const QImage& matte, const QVector<BrushStroke>& strokes, const QVector<int>& active);

/// The corrections in effect as a picture for the viewer (ARGB32 premultiplied, @p size):
/// green where kept, red where removed, transparent elsewhere.
[[nodiscard]] QImage strokeOverlay(
    const QVector<BrushStroke>& strokes, const QVector<int>& active, QSize size);

} // namespace kk::matting
