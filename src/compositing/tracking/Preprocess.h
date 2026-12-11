// SPDX-License-Identifier: GPL-3.0-or-later
// Preprocess — what the trackers see (spec 269). The matcher works on a grey picture made from the
// frame by these steps, in this order: channel (Luma, Red, Green or Blue), blur (Gaussian, to calm
// noise), Normalize (local contrast normalisation: every pixel has the local mean taken off and is
// divided by the local standard deviation, so a lighting ramp or a shadow does not move the
// match), Levels (black point, white point, gamma), Threshold (black and white at a level) and
// Invert. The defaults change nothing: the grey picture is then exactly grayFromImage().
//
// Ideas: Blender's libmv tracker tracks one colour channel at a time and matches zero-mean,
// unit-variance patches ("Normalize"); Fusion's Tracker has a channel choice and an adaptive
// mode; Natron's Tracker has a pre-blur and a per-channel match. The code here is written for
// Kinoklip (standard box / Gaussian filters), nothing was copied from those projects.
// Pure maths on grey images: no Qt widgets, no threads.
#pragma once

#include "compositing/tracking/PointTracker.h"

#include <QImage>

namespace kk {
struct ParamSet;
}

namespace kk::tracking {

enum class TrackChannel { Luma, Red, Green, Blue };

struct Preprocess
{
    TrackChannel channel = TrackChannel::Luma;
    bool normalize = false; ///< local contrast normalisation (lighting changes)
    double blackPoint = 0; ///< levels: this value becomes black (0 .. 1)
    double whitePoint = 1; ///< levels: this value becomes white (0 .. 1)
    double gamma = 1; ///< levels: > 1 brightens the mid tones
    bool threshold = false; ///< black and white
    double thresholdLevel = 0.5; ///< values at or above it become white
    bool invert = false;
    double blur = 0; ///< Gaussian sigma in pixels of the tracked picture (0 = none)

    /// True when the pre-processing leaves the picture alone (the tracker's old behaviour).
    [[nodiscard]] bool isDefault() const { return *this == Preprocess {}; }
    friend bool operator==(const Preprocess&, const Preprocess&) = default;
};

/// One channel of @p image as a GrayImage (Luma = grayFromImage()). A null image gives an empty one.
[[nodiscard]] GrayImage channelImage(const QImage& image, TrackChannel channel);
/// Applies blur, Normalize, Levels, Threshold and Invert of @p pre to @p gray (the channel is
/// chosen earlier, by channelImage()). Default settings return @p gray unchanged.
[[nodiscard]] GrayImage preprocessGray(const GrayImage& gray, const Preprocess& pre);
/// What the tracker matches on: channelImage() then preprocessGray().
[[nodiscard]] GrayImage preprocessedImage(const QImage& image, const Preprocess& pre);
/// A grey picture as an opaque RGB image (the "Show pre-processed" view).
[[nodiscard]] QImage grayToImage(const GrayImage& gray);
/// The viewer's picture: @p image as the tracker sees it. Alpha is kept.
[[nodiscard]] QImage showPreprocessed(const QImage& image, const Preprocess& pre);

/// The Pre-process parameters of a Tracker or Planar Tracker node (missing keys = defaults).
[[nodiscard]] Preprocess preprocessFromParams(const ParamSet& params);
/// Value (nodekeys::PpChannel) of a channel and back.
[[nodiscard]] QString channelId(TrackChannel channel);
[[nodiscard]] TrackChannel channelFromId(const QString& id);

} // namespace kk::tracking
