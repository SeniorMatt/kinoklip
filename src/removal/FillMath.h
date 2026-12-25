// SPDX-License-Identifier: GPL-3.0-or-later
// FillMath — the picture maths of Object Removal's AI fill (spec 354), no model and no runtime:
// how the camera moved between two frames, and the fill of a whole clip. Background that any
// frame shows is taken from there and carried along with the camera's motion; only what no frame
// ever shows is painted by the model, once, and then carried along the same way, so it does not
// flicker.
#pragma once

#include <QImage>
#include <QString>
#include <QTransform>

#include <functional>

namespace kk::removal {

class Inpainter;

/// @p mask (Grayscale8) with every pixel within @p radius px of a set one (>= 128) set to 255,
/// everything else 0.
[[nodiscard]] QImage grownMask(const QImage& mask, int radius);

/// The camera's motion (shift, rotation, zoom) from picture @p from to picture @p to: maps pixel
/// coordinates of @p from onto @p to. Pixels set in @p excluded (the holes of both, Grayscale8,
/// same size; may be null) are not looked at. Identity when the pictures give no clue.
[[nodiscard]] QTransform estimateMotion(
    const QImage& from, const QImage& to, const QImage& excluded);

struct FillJobInput
{
    int count = 0; ///< frames, all of the same size
    /// >= 0: the clean plate is this frame, laid over every frame following the camera (no
    /// model, nothing taken from other frames).
    int plate = -1;
    /// Frame @p i (any RGB format); null = cannot be decoded (the job stops).
    std::function<QImage(int i)> frame;
    /// What to remove on frame @p i: Grayscale8 of @p size, 128 and above = remove.
    std::function<QImage(int i, QSize size)> hole;
    Inpainter* inpainter = nullptr; ///< may be null: only real background is used
    /// The fill of frame @p i: ARGB32, the colours to put in the hole, alpha 0 outside it (and
    /// where nothing is known). False stops the job.
    std::function<bool(int i, const QImage& fill)> output;
    std::function<bool(int done, int total)> progress; ///< false cancels
    QString workDirectory; ///< for what the first pass found (a temporary folder)
    int chunk = 16; ///< frames held in memory while going backwards
};

/// Runs the fill over the clip. False with @p why if it could not finish (cancel: @p why empty).
[[nodiscard]] bool fillSequence(const FillJobInput& input, QString* why);

} // namespace kk::removal
