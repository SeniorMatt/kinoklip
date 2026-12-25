// SPDX-License-Identifier: GPL-3.0-or-later
// DepthMap — the depth of a source frame for the Depth Map, Rack Focus and Relight effects and the
// Color page's Depth Range (spec 382). The maps are made and cached per source frame by the
// MatteService (MatteModel::Depth); this adds the smoothing over time, which is worked out from
// the cached maps of the neighbouring frames, so a frame looks the same however it is reached.
// A map is a Format_Grayscale8 image: 255 = nearest. Distance, as the controls count it, is
// 0 % (nearest) to 100 % (farthest). Thread-safe.
#pragma once

#include <QImage>
#include <QString>

#include <memory>

namespace kk::matting {

/// The map of the source frame at @p sourceSeconds, or null (not ready, or no model). @p fps is
/// the step to the neighbouring frames, @p steadiness 0..1 how much they count (0 = this frame
/// only). With @p wait the call blocks until the frame and its neighbours are done.
[[nodiscard]] std::shared_ptr<const QImage> depthMap(const QString& mediaPath,
    double sourceSeconds, double fps, double steadiness, bool full, bool wait);

/// Distance in percent of a map value.
[[nodiscard]] inline double depthDistance(int value)
{
    return 100.0 * (255 - value) / 255.0;
}

/// A mask of the distances from @p nearPercent to @p farPercent (255 = inside), its edges soft
/// over @p softness percent.
[[nodiscard]] QImage depthRangeMask(
    const QImage& map, double nearPercent, double farPercent, double softness, bool invert);

/// Raw model output (inverse depth, larger = nearer) as a map, scaled between the 0.5 % and
/// 99.5 % values of the picture.
[[nodiscard]] QImage depthFromValues(const float* values, int width, int height);

} // namespace kk::matting
