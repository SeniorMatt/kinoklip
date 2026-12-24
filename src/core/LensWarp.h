// SPDX-License-Identifier: GPL-3.0-or-later
// LensWarp — the geometry of lens correction. Every model here is radial around the optical
// centre, so a frame's correction is one table over the radius: for the radius of an output
// pixel, the factor to the radius where red, green and blue are read, and the brightness.
// The table is computed here (once for GPU and CPU); both renderers only look it up.
// The models and their units are those of lensfun (see core/LensDb.h).
#pragma once

#include "core/LensDb.h"

#include <QImage>
#include <QPointF>
#include <QRectF>
#include <QSizeF>

#include <vector>

namespace kk {
struct ParamSet;
}

namespace kk::lens {

/// What to do to a picture. A default Settings does nothing.
struct Settings
{
    const Camera* camera = nullptr;
    const Lens* lens = nullptr;
    double focal = 0; ///< mm; 0 = the lens's shortest
    double aperture = 0; ///< f-number; 0 = the widest measured
    double distance = 0; ///< m; 0 = far (1000)
    double distortion = 1, chroma = 1, vignetting = 1; ///< strengths, 0 = off
    bool addDistortion = false; ///< the other way round, for compositing
    bool rectilinear = true; ///< straighten a fisheye picture
    bool autoScale = true; ///< zoom so that no empty borders show
    double scale = 1; ///< on top of that
    /// Manual distortion without a lens (the Inspector's Lens Correction): positive corrects
    /// barrel distortion, negative pincushion; -1..1.
    double manual = 0;
};

/// The settings of a lens_correction effect (or the clip's Lens Correction) at a frame.
Settings settingsFrom(const ParamSet& params, int64_t localFrame, const Database& db);
/// The clip's Lens Correction > Distortion only.
Settings manualSettings(const ParamSet& transform, int64_t localFrame);

inline constexpr int kTableSize = 2048;

struct Warp
{
    bool identity = true;
    double centreX = 0, centreY = 0; ///< optical centre, pixels from the middle of the content
    double halfDiagonal = 1; ///< pixels
    double maxRadius = 1; ///< radius (in half diagonals) of the table's last entry
    double zoom = 1;
    std::vector<float> table; ///< kTableSize × (red factor, green factor, blue factor, gain)
    /// Where the output point @p p (pixels from the content middle) reads channel @p channel.
    [[nodiscard]] QPointF source(const QPointF& p, int channel = 1) const;
    /// The factor on encoded values at @p p.
    [[nodiscard]] double gain(const QPointF& p) const;
};

/// True if @p s leaves every picture as it is (cheaper than makeWarp()).
bool isNeutral(const Settings& s);

/// The warp of @p s for content of @p size pixels (any scale: the result does not depend on
/// the resolution).
Warp makeWarp(const Settings& s, QSizeF size);

/// The CPU twin of the GPU pass, on a premultiplied ARGB32 picture that covers @p pictureRect
/// inside content of @p content (both centred on 0, 0).
void warpImage(const Warp& warp, QImage& picture, const QRectF& pictureRect, QSizeF content);

} // namespace kk::lens
