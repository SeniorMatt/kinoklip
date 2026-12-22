// SPDX-License-Identifier: GPL-3.0-or-later
// MaskPropagation — makes a mask follow a subject through a clip (spec 226). The user gives
// prompts on one frame; every following (or preceding) frame is segmented with prompts derived
// from the mask of its neighbour (its bounding box and the point deepest inside it) and that mask
// as a hint, as the video predictors of the SAM family chain frames. Pure logic: the model and the
// frames come in through interfaces, so tests need no model.
#pragma once

#include "magicmask/MaskSegmenter.h"

#include <QImage>
#include <QMap>

#include <algorithm>
#include <cstdint>
#include <functional>
#include <vector>

namespace kk::magicmask {

/// Prompts for the next frame from the mask of this one: a box around the mask (grown by
/// @p growPercent) and the point deepest inside it. Empty prompts if the mask is empty.
[[nodiscard]] PromptSet promptsFromMask(const QImage& mask, int growPercent = 8);

/// Fraction of mask pixels (>= 128) that are set; 0 for a null image.
[[nodiscard]] double coverage(const QImage& mask);

/// Intersection over union of two masks of equal size (threshold 128); 0 if either is null.
[[nodiscard]] double maskIou(const QImage& a, const QImage& b);

/// The mask with a soft edge: @p softness 0..100 (0 returns the mask as it is). Blurs by scaling
/// down and up (smooth), so it costs little on every frame.
[[nodiscard]] QImage softenedMask(const QImage& mask, double softness);

enum class Direction {
    Forward,
    Backward
};

/// Magic Mask's edge refinement (guided filter): about 8 px at the 1024 px the model sees, and a
/// small smoothness so the outline follows the picture's edges. On a disc whose outline was off
/// by 3 px and blocky the IoU went from 0.954 to 0.999 (tests/magicmask).
inline constexpr float kRefineEps = 0.0001f;
[[nodiscard]] inline int kRefineRadiusFor(int edge) { return std::clamp(edge / 128, 4, 12); }
inline constexpr int kRefineRadius = 8;

inline constexpr int kSamEdge = 1024; ///< long side of the picture the SAM encoder sees
inline constexpr int kSamHint = 256; ///< side of SAM's mask hint (the 1024 square, a quarter)
inline constexpr float kSamHintLogit = 8.0f; ///< hint strength: +-8 logits for set / unset pixels

/// The mask hint SAM's decoder takes (kSamHint squared logits) for the neighbour's mask @p prior
/// of a @p width x @p height picture. The model's input is the picture scaled to a long side of
/// kSamEdge and padded at the right and bottom to a square, so the prior goes into the top left
/// of the hint at the same scale (it is not stretched over the whole square); the padding is
/// "not the subject". @p hasHint tells whether @p prior was used (false: a null prior, all zeros).
[[nodiscard]] std::vector<float> samMaskHint(
    const QImage& prior, int width, int height, float* hasHint);

/// Keeps a refined mask inside what the model said: every pixel of @p refined is limited to the
/// lowest and highest value of @p original within @p radius pixels. The guided filter then can
/// only move the outline (a band of @p radius px around the model's edge); it cannot leave a
/// faint halo or streaks in the flat picture far from the subject, nor punch holes in it.
[[nodiscard]] QImage keepWithinBand(const QImage& refined, const QImage& original, int radius);

struct PropagateOptions
{
    int startFrame = 0; ///< the frame the prompts belong to
    int firstFrame = 0; ///< range, inclusive
    int lastFrame = 0;
    double minCoverage = 0.0005; ///< a mask smaller than this ends the track (subject left)
    /// Edge refinement after the model (guided filter, MatteMath.h); 0 = off.
    int refineRadius = 0;
    float refineEps = 0.001f; ///< smoothness of that filter
    /// Extra soft-edge step on each mask after the filter (Refine Edges, spec 353); optional.
    std::function<QImage(const QImage& picture, const QImage& mask)> refineEdges;
    /// A model with a memory goes on looking for a subject that is out of sight for this many
    /// frames before the track ends.
    int maxFramesGone = 48;
    /// Called with every finished mask (before the next frame is started); optional.
    std::function<void(int frame, const QImage& mask)> onMask;
};

/// The soft edge Refine Edges makes: @p matte (a matting model's answer for the same picture)
/// replaces @p mask within @p radius px of the mask's outline, nowhere else. Null if the matte
/// is about something else (it agrees with the mask on less than 70 % around it) or does not fit.
[[nodiscard]] QImage matteEdges(const QImage& mask, const QImage& matte, int radius);

/// Frame picture by frame number (Format_RGB888); null image = cannot decode.
using FrameSource = std::function<QImage(int frame)>;
/// Called after each frame; return false to cancel.
using ProgressFn = std::function<bool(int done, int total)>;

/// Masks of the frames of @p options' range reached from the start frame in @p direction (the
/// start frame included, made from @p prompts). Stops at the range end, when the subject is gone
/// (coverage below minCoverage; a model with a memory looks on for
/// maxFramesGone frames), on a decode failure or on cancel; what was made is returned.
[[nodiscard]] QMap<int, QImage> propagate(MaskSegmenter& segmenter, const FrameSource& frames,
    const PromptSet& prompts, Direction direction, const PropagateOptions& options,
    const ProgressFn& progress = {});

} // namespace kk::magicmask
