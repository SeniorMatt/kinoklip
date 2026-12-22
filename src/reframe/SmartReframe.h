// SPDX-License-Identifier: GPL-3.0-or-later
// SmartReframe — turns a wide picture into an upright, square or other shape that follows the
// subject (spec section 300): the geometry that keeps the frame filled, the camera path and the
// keyframes written to the clip's Transform. Pure maths on project types.
//
// The camera path planning follows the ideas of MediaPipe AutoFlip (Google, Apache-2.0,
// mediapipe/examples/desktop/autoflip: scene_cropping_calculator, kinematic_path_solver and
// polynomial_regression_path_solver): plan each shot on its own, hold the camera still when the
// subject stays in a small area, else move it smoothly after a dead zone. No code was copied;
// the smoothing here is a second-difference least-squares fit and the keys are cubic Beziers.
#pragma once

#include "core/Rational.h"
#include "core/TimelineData.h"

#include <QPointF>
#include <QRectF>
#include <QSizeF>

#include <cstdint>
#include <optional>
#include <vector>

namespace kk::reframe {

/// Where the subject is in a picture: fractions of the width and height (y down).
struct Subject
{
    double x = 0.5;
    double y = 0.5;
    double weight = 0.0; ///< 0 = nothing was found (the middle)
};

/// What the analysis knows about one frame of a clip.
struct FrameAnalysis
{
    Subject saliency;
    std::optional<Subject> detection; ///< set on the frames the detector (or tracker) saw it
    bool cut = false; ///< this frame starts a new shot
};

/// How a clip's picture sits in the frame it is reframed for.
struct Geometry
{
    QSizeF frame; ///< the new frame, timeline px
    QRectF visible; ///< what the crop leaves of the content, px from its middle at zoom 1
    double ratioY = 1.0; ///< |zoom Y / zoom X|
    double signX = 1.0; ///< -1 when flipped
    double signY = 1.0;
    double rotation = 0.0; ///< degrees clockwise
    QPointF anchor;
};

/// The smallest zoom X at which the picture covers the whole frame.
[[nodiscard]] double fillZoom(const Geometry& g);

/// The range of the camera centre q (the point of the zoomed, unrotated picture shown in the
/// middle of the frame) that keeps the frame filled.
[[nodiscard]] QRectF centreRange(const Geometry& g, double zoomX);

/// Position X / Y that show camera centre @p q in the middle of the frame.
[[nodiscard]] QPointF positionFor(const Geometry& g, double zoomX, QPointF q);

/// One key of the camera path: value and slope (per frame) of both axes.
struct PathKey
{
    int64_t frame = 0;
    QPointF value;
    QPointF slope;
    bool hold = false; ///< the last key of a shot: the value jumps at the next key
};

/// A few keys that follow @p target (one point per frame, inside @p range, one rectangle per
/// frame), each shot between @p cuts (first frame of a shot) on its own. @p window is the size
/// of the new frame, @p calm 0 (follows closely) ... 1 (moves as little as it can).
[[nodiscard]] std::vector<PathKey> planPath(const std::vector<QPointF>& target,
    const std::vector<QRectF>& range, const std::vector<int64_t>& cuts, QSizeF window, double fps,
    double calm);

/// The subject of every frame: detections (interpolated over short gaps) where there are any,
/// else the saliency.
[[nodiscard]] std::vector<Subject> subjectsOf(
    const std::vector<FrameAnalysis>& frames, double fps);

/// The sizes a clip is reframed between.
struct ClipSizes
{
    QSizeF frame; ///< the new frame
    QSizeF content; ///< the picture at zoom 1 in the new frame
    QSizeF oldFrame; ///< the frame the clip is in now
    QSizeF oldContent;
    QSizeF sourcePx; ///< the source picture (crop is in these pixels)
};

/// True if the clip has keys (or Dynamic Zoom) that reframing would replace.
[[nodiscard]] bool hasUserAnimation(const ClipData& clip);

/// Writes the reframing of @p clip: Zoom (kept if the clip is zoomed in further), Position keys
/// that follow the subject, Dynamic Zoom off. @p frames holds one entry per frame of the clip.
/// False when there is nothing to work with.
bool applyReframe(ClipData& clip, const std::vector<FrameAnalysis>& frames, const ClipSizes& sizes,
    double fps, double calm);

/// Scales a title or picture-in-picture by @p factor about the middle of the frame, so what was
/// inside the old frame is inside the new one.
void scaleOverlay(ClipData& clip, double factor);

/// The size of a frame of shape @p w : @p h made from @p source: the shorter side of the source
/// stays (1920 x 1080 gives 1080 x 1920 for 9:16), even numbers.
[[nodiscard]] QSize shapedSize(QSize source, double w, double h);

} // namespace kk::reframe
