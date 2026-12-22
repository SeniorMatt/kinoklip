// SPDX-License-Identifier: GPL-3.0-or-later
// HdrToSdr — shows HDR (HLG / PQ) and wide-gamut BT.2020 video on the SDR BT.709 timeline:
// the conversion used by the CPU frame converter and (as GLSL) by the GPU video shader.
#pragma once

#include "media/VideoFrame.h"

#include <QImage>

#include <array>

struct AVFrame;

namespace kk::media {

/// How a frame's colours are mapped to the SDR BT.709 working space.
enum class HdrMapping {
    None, ///< SDR BT.709 / BT.601 (or untagged): shown as is
    Hlg, ///< BT.2100 HLG, BT.2020 primaries (phones: iPhone "HDR video", Android HDR10+ HLG)
    Pq, ///< BT.2100 PQ (HDR10), BT.2020 primaries
    WideGamut, ///< SDR transfer with BT.2020 primaries: gamut conversion only
};

/// The mapping a frame needs: HLG / PQ by its transfer tag, WideGamut for SDR frames tagged
/// with BT.2020 primaries. HLG / PQ frames are assumed to use BT.2020 primaries (as every
/// HDR camera writes them).
[[nodiscard]] HdrMapping hdrMappingOf(const AVFrame* frame);
/// Same for a decoded VideoFrame (its transfer, and the primaries of its AVFrame if any).
[[nodiscard]] HdrMapping hdrMappingOf(const VideoFrame& frame);

/// Maps one non-linear R'G'B' value (0..1, BT.2020 signal) to display-referred BT.709 R'G'B'
/// (0..1). The reference implementation of the GLSL below:
///  1. linearise: HLG inverse OETF + the BT.2100 OOTF (system gamma 1.2, 1000 cd/m2);
///     PQ EOTF; WideGamut: gamma 2.4;
///  2. scale so that HDR reference white (203 cd/m2, BT.2408) is 1.0;
///  3. BT.2020 → BT.709 primaries (linear light, negative values clipped);
///  4. tone map (HLG / PQ): linear below 0.8, highlights rolled off smoothly towards 1.0;
///  5. encode with the BT.1886 display gamma (1 / 2.4), as SDR video is shown.
[[nodiscard]] std::array<float, 3> mapToSdr(std::array<float, 3> rgb, HdrMapping mapping);

/// Applies mapToSdr() to every pixel of an opaque ARGB32 / ARGB32_Premultiplied @p image in
/// place (lookup tables; no-op for HdrMapping::None).
void mapImageToSdr(QImage* image, HdrMapping mapping);

/// GLSL source of `vec3 hdrToSdr(vec3 rgb, int mapping)` (mapping = int(HdrMapping)), the same
/// maths as mapToSdr(), for the video shader.
[[nodiscard]] const char* hdrToSdrGlsl();

// ---- HDR timelines (spec 325) ----
//
// The working picture of an HDR timeline is extended sRGB with BT.709 primaries: the sRGB curve
// of IEC 61966-2-1 mirrored for negative values and continued above 1.0 (CSS Color 4
// "extended-srgb", the same idea as scRGB / mpv's and libplacebo's linear scRGB working space,
// but with the curve applied so SDR pictures, effects and blends are unchanged in [0, 1]).
// 1.0 is HDR reference white, 203 cd/m2 (ITU-R BT.2408); values above are highlights, negative
// values are BT.2020 colours outside BT.709. Half floats hold it (step 0.001 around 1.0..2.0,
// about 0.1 % of luminance, finer than a 10-bit PQ code of about 1 %).

/// Extended sRGB encoding / decoding (sign preserving, unbounded).
[[nodiscard]] float extendedSrgbEncode(float linear);
[[nodiscard]] float extendedSrgbDecode(float value);

/// Like mapToSdr(), but into the HDR working space: no clipping and no tone mapping.
[[nodiscard]] std::array<float, 3> mapToWorking(std::array<float, 3> rgb, HdrMapping mapping);

/// The SDR view of a working value (0..1): unchanged below linear 0.8, the highlights of each
/// channel rolled off towards 1.0 above it (the curve of mapToSdr(), step 4, so HDR footage
/// looks the same on an SDR and on an HDR timeline; a soft knee like ITU-R BT.2390's EETF).
[[nodiscard]] std::array<float, 3> workingToSdr(std::array<float, 3> rgb);

/// The SDR view of a half-float premultiplied working image, as ARGB32_Premultiplied.
[[nodiscard]] QImage workingToSdrImage(const QImage& working);

/// The working image of an opaque RGBA64 image holding the signal of an HDR / BT.2020 frame
/// (Format_RGBA16FPx4_Premultiplied).
[[nodiscard]] QImage signalToWorkingImage(const QImage& signal, HdrMapping mapping);

} // namespace kk::media
