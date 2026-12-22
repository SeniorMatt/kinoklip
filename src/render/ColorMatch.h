// SPDX-License-Identifier: GPL-3.0-or-later
// ColorMatch — the maths of Shot Match and of the Color Match palette's colour chart (spec 315).
//
// Shot Match compares statistics of two sets of pictures (luma percentiles, the colour of the
// near-neutral pixels, the chroma) and writes the difference as ordinary node values: per
// channel Lift / Gamma / Gain and Saturation. The near-neutral estimate follows the idea of
// RawTherapee's and darktable's illuminant detection (only pixels close to grey vote for the
// white balance), so another subject (a forest) does not tint the picture.
//
// The chart solve follows darktable's colour calibration module (channelmixerrgb.c) and
// Argyll's matrix profiles: a least squares 3 x 3 matrix in linear light between the measured
// patches and the chart's published values, the exposure read from the neutral row.
#pragma once

#include "core/Grade.h"
#include "core/GradeMath.h"

#include <QImage>
#include <QPointF>

#include <array>
#include <vector>

namespace kk::colormatch {

using Rgb = std::array<float, 3>;

// ---- Shot Match ----

/// Most samples taken from one frame.
inline constexpr int kSamplesPerFrame = 6000;
/// Frames judged per clip.
inline constexpr int kFramesPerClip = 5;

/// Adds the usable pixels of @p frame to @p samples: black bars at the edges, black and white
/// clipped pixels and very saturated spots are left out.
void addFrame(const QImage& frame, std::vector<Rgb>& samples);

/// What Shot Match compares.
struct Stats
{
    float shadow = 0, mid = 0, high = 0; ///< luma percentiles 10, 50 and 90
    Rgb cast {1, 1, 1}; ///< colour of the near-neutral pixels as channel / luma
    float neutralShare = 0; ///< how much of the picture is near-neutral (0..1)
    float chroma = 0; ///< mean of max - min
    size_t count = 0;
};
[[nodiscard]] Stats measure(const std::vector<Rgb>& samples);

/// A correction in node values (the wheels' R, G, B and Saturation).
struct Correction
{
    Rgb lift {0, 0, 0};
    Rgb gamma {0, 0, 0};
    Rgb gain {1, 1, 1};
    float saturation = 1;
    bool valid = false; ///< false: too few usable pixels, or nothing to improve
};
/// The correction that brings @p target towards @p reference, with limited strength.
[[nodiscard]] Correction solve(const std::vector<Rgb>& target, const std::vector<Rgb>& reference);
/// Applies @p c to straight RGB (the maths the node does).
void apply(const Correction& c, float rgb[3]);
/// Writes @p c into corrector @p node.
void write(const Correction& c, GradeNode& node);

// ---- Colour chart (ColorChecker Classic, 24 patches) ----

inline constexpr int kPatches = 24;
inline constexpr int kColumns = 6;
inline constexpr int kRows = 4;

/// CIE L*a*b* (D50, 2 degree) of patch @p i (row by row from dark skin to black): X-Rite's
/// published values for charts made after November 2014, as listed in darktable's
/// src/common/colorchecker.h (GPL-3.0-or-later).
[[nodiscard]] std::array<double, 3> referenceLab(int patch);
/// The same as linear Rec. 709 / sRGB light (Bradford adapted to D65; not clamped).
[[nodiscard]] Rgb referenceLinear(int patch);
/// CIE L*a*b* (D50) of a linear Rec. 709 colour.
[[nodiscard]] std::array<double, 3> labOfLinear(const Rgb& rgb);
/// CIEDE2000 colour difference.
[[nodiscard]] double deltaE(const std::array<double, 3>& a, const std::array<double, 3>& b);

/// The chart's corners in fractions of the picture: top left (dark skin), top right, bottom
/// right, bottom left.
using Quad = std::array<QPointF, 4>;
/// The centre of patch @p i inside @p quad (perspective mapping), and any grid position.
[[nodiscard]] QPointF gridPoint(const Quad& quad, double u, double v);
/// The mean encoded colour of every patch of the chart at @p quad in @p picture (a trimmed
/// mean of the inner part of each cell).
[[nodiscard]] std::array<Rgb, kPatches> samplePatches(const QImage& picture, const Quad& quad);

struct ChartSolve
{
    bool valid = false;
    /// Row-major; applied in linear light, exposure included.
    std::array<float, 9> matrix {1, 0, 0, 0, 1, 0, 0, 0, 1};
    double exposure = 0; ///< stops, already part of the matrix
    std::array<Rgb, kPatches> after {}; ///< the patches corrected, encoded with the target gamma
    std::array<double, kPatches> errorBefore {}; ///< CIEDE2000
    std::array<double, kPatches> errorAfter {};
    int used = 0; ///< patches the fit used (clipped ones are left out)
};
[[nodiscard]] ChartSolve solveChart(const std::array<Rgb, kPatches>& measured,
    grademath::ChartGamma source, grademath::ChartGamma target);
/// Writes the solve into corrector @p node (its RGB Mixer and the two gammas).
void write(const ChartSolve& s, grademath::ChartGamma source, grademath::ChartGamma target,
    GradeNode& node);

} // namespace kk::colormatch
