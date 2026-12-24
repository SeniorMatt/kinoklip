// SPDX-License-Identifier: GPL-3.0-or-later
// ReferenceMatch — the maths of Match Reference: a 3D table that brings a clip's colours close
// to those of a reference picture (spec 381).
//
// The transfer works in Oklab (Björn Ottosson's perceptual space). Lightness is mapped by
// matching the two pictures' distributions (quantiles, with a limited and smoothed slope);
// colour by the Monge-Kantorovich linear transfer of Pitié and Kokaram ("The linear
// Monge-Kantorovitch linear colour mapping for example-based colour transfer", 2007), which
// matches mean and covariance of the two chroma clouds. Both are smooth by construction, so
// the table does not band or break a picture up; how far they may stretch is limited.
#pragma once

#include "render/ColorMatch.h"

#include <QByteArray>
#include <QString>
#include <QVector>

#include <vector>

namespace kk::refmatch {

/// Points per axis of the table.
inline constexpr int kSize = 33;
/// Fewer usable pixels than this cannot be judged.
inline constexpr size_t kMinSamples = 64;

/// The table (kSize³ rows of r, g, b over 0..1, red changing fastest) that moves the colours of
/// @p source towards those of @p reference (encoded RGB, see colormatch::addFrame()). Empty
/// when either picture has too little to judge.
[[nodiscard]] QVector<float> build(const std::vector<colormatch::Rgb>& source,
    const std::vector<colormatch::Rgb>& reference);

/// The Oklab colour of an encoded sRGB colour.
[[nodiscard]] colormatch::Rgb oklab(const colormatch::Rgb& rgb);

/// The .cube text of @p table (kSize points), mixed with the unchanged colours by @p strength
/// (0: the identity, 1: the table).
[[nodiscard]] QByteArray toCube(
    const QVector<float>& table, double strength, const QString& title);

} // namespace kk::refmatch
