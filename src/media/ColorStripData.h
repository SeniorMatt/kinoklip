// SPDX-License-Identifier: GPL-3.0-or-later
// ColorStripData — the most prominent colour of a video file over time (the colour strip of
// timeline clips): colour choice, computing from keyframes and the cache file.
#pragma once

#include <QImage>
#include <QRgb>
#include <QString>

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

namespace kk::media {

/// Samples of the prominent colour, in media time. A still has one sample.
struct ColorStripData
{
    std::vector<int64_t> timesUs; ///< increasing
    std::vector<QRgb> colors; ///< opaque, one per time

    int size() const { return int(timesUs.size()); }
    /// The colour at @p us, interpolated between the samples; the first / last one outside.
    /// Black when there is no sample.
    QRgb colorAt(int64_t us) const;
};

/// The most prominent colour of @p image, weighted by saturation: a small saturated thing wins
/// over a large grey wall. It is the mean of the winning hue (or grey level), not of the whole
/// picture, so different colours never mix into mud.
QRgb prominentColor(const QImage& image);

/// Most extra pictures' worth of decoding for files with very few keyframes (decoded frames).
inline constexpr int kColorStripExtraFrames = 15000;

/// Samples the video of @p path: one keyframe per step of at least 1 s (at most about 300), and
/// extra frames on a coarse grid (at least 5 s) where the file has no keyframes, up to
/// kColorStripExtraFrames decoded frames. Slow; call it from a worker thread.
/// @p keepGoing is asked between samples (it may sleep); false = give up.
/// @p progress gets the part done so far about every second.
/// @return nullptr if the file has no decodable video or the work was given up.
std::shared_ptr<ColorStripData> computeColorStrip(const QString& path,
    const std::function<bool()>& keepGoing = {},
    const std::function<void(std::shared_ptr<const ColorStripData>)>& progress = {});

bool saveColorStrip(const ColorStripData& data, const QString& filePath);
/// @return nullptr if missing, corrupt or of another format version.
std::shared_ptr<ColorStripData> loadColorStrip(const QString& filePath);

} // namespace kk::media
