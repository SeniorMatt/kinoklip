// SPDX-License-Identifier: GPL-3.0-or-later
// RawDevelop — camera RAW video and settings: the "#raw=" suffix that carries a clip's Camera Raw
// settings to the decoders, the CinemaDNG tags (frame rate, timecode, baseline exposure), the
// .wav recorded beside a DNG sequence and the development math after LibRaw's demosaicing.
#pragma once

#include "core/ClipAttributes.h"
#include "core/Rational.h"

#include <QImage>
#include <QString>

#include <array>
#include <functional>
#include <vector>

namespace kk::media {

/// How one raw picture is developed.
struct RawOptions
{
    CameraRaw settings; ///< values count only with RawDecode::Clip
    bool halfSize = false; ///< one pixel per 2x2 Bayer block
    bool frame = false; ///< a frame of a sequence: no automatic brightening (it would flicker)
    /// A photo exported in full keeps the half size it has on the timeline (crop units).
    bool halfGeometry = false;
};

/// True for camera RAW files and sequences of them (.dng, .cr2, ...), with or without the
/// "#fps=" and "#raw=" suffixes.
[[nodiscard]] bool isRawPath(const QString& path);

/// @p path without its "#raw=" suffix; @p options (may be null) gets the suffix's settings.
/// @p found (may be null) tells whether there was one.
[[nodiscard]] QString splitRawPath(
    const QString& path, RawOptions* options = nullptr, bool* found = nullptr);

/// @p path with @p options appended.
[[nodiscard]] QString makeRawPath(const QString& path, const RawOptions& options);

/// The path a renderer decodes for a clip of @p path: with the clip's settings appended when
/// they change the picture. @p playing: playback against the clock; @p exporting: an export.
[[nodiscard]] QString rawRenderPath(
    const QString& path, const CameraRaw& settings, bool playing, bool exporting);

/// True if @p path (with or without its "#raw=" suffix) is developed by Camera Raw: a sequence,
/// or a photo decoded with the clip's settings. Its picture is exactly sRGB over linear light; a
/// photo "as the camera has it" is an ordinary picture.
[[nodiscard]] bool isDevelopedRaw(const QString& path);

/// The path for a thumbnail of @p path: always decoded at half size.
[[nodiscard]] QString rawThumbnailPath(const QString& path, const CameraRaw& settings);

/// What CinemaDNG files say about themselves (TIFF tags of the DNG specification).
struct DngTags
{
    Rational frameRate {0, 1}; ///< FrameRate (51044), invalid when absent
    QString timecode; ///< TimeCodes (51043) as "HH:MM:SS:FF" (';' = drop frame), or empty
    double baselineExposure = 0.0; ///< BaselineExposure (50730), stops
};

[[nodiscard]] DngTags readDngTags(const QString& file);

/// The sound recorded with the DNG sequence @p sequencePath: a .wav in the same folder named
/// like the frames or like the folder. Empty when there is none or the path is something else.
[[nodiscard]] QString sidecarAudio(const QString& sequencePath);

/// The name a copy of @p wav (sidecarAudio() of @p sequencePath) needs in the folder
/// @p folderName so that it is found again: one named like the old folder follows the new one.
[[nodiscard]] QString sidecarAudioName(
    const QString& wav, const QString& sequencePath, const QString& folderName);

/// Camera-neutral multipliers (green = 1) for a light of @p kelvin and @p tint, for a camera
/// whose XYZ to camera matrix is @p xyzToCamera (row major).
[[nodiscard]] std::array<float, 3> rawWhiteMultipliers(
    const std::array<double, 9>& xyzToCamera, double kelvin, double tint);

/// Temperature and tint of the preset @p wb (Custom and As Shot: @p settings' own values).
[[nodiscard]] std::array<int, 2> rawPresetWhite(const CameraRaw& settings);

/// Runs @p work over [0, rows) in bands on several threads (the caller's one of them).
void rawInBands(int rows, const std::function<void(int first, int end)>& work);

/// Develops a demosaiced linear picture (@p rgb: width * height * 3 values, 1.0 = white, sRGB
/// primaries): exposure, highlights, shadows, sRGB curve, sharpening. @p picture gets the 8-bit
/// picture; @p extended a half-float copy when a value is above 1.0, else null.
void developRaw(std::vector<float>& rgb, int width, int height, const CameraRaw& settings,
    double baselineExposure, QImage* picture, QImage* extended);

} // namespace kk::media
