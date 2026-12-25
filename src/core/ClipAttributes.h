// SPDX-License-Identifier: GPL-3.0-or-later
// ClipAttributes — how a media file is interpreted (Clip Attributes dialog): pixel aspect,
// data levels, field order / deinterlacing, extra rotation, audio channel mapping and a start
// timecode override. Plus the clip fade helpers shared by the renderers and the mixer.
#pragma once

#include "core/Rational.h"

#include <QString>

#include <cstdint>

namespace kk {

/// Value range of the decoded YUV samples (Resolve's "Data Levels").
enum class DataLevels : quint8 {
    Auto, ///< what the file says (limited unless it is flagged full range)
    Video, ///< limited range: 16 - 235 (8-bit) is black - white
    Full ///< full range: 0 - 255 is black - white
};

/// Field order of interlaced material. Auto = upper field first (the common HD case; the
/// decoder does not report the field order of every format reliably).
enum class FieldOrder : quint8 {
    Auto,
    Progressive, ///< not interlaced: deinterlacing does nothing
    UpperFirst, ///< top field first (TFF)
    LowerFirst ///< bottom field first (BFF, DV / SD)
};

/// How the alpha channel of a clip is read (Resolve's "Alpha Mode"). The decoders premultiply a
/// file's alpha when they load it, so Auto and Straight both take the file as straight alpha.
enum class AlphaMode : quint8 {
    Auto,
    Premultiplied, ///< the file's colour already includes the alpha: divided out once
    Straight, ///< the colour is independent of the alpha
    None ///< alpha is ignored: the picture is opaque
};

/// How the source channels become the clip's stereo pair (the mixer's internal format).
enum class ChannelFormat : quint8 {
    Auto, ///< the decoder's standard layout (mono to both sides, stereo as is, downmix above)
    Stereo, ///< left output = source channel `left`, right output = source channel `right`
    Mono ///< one source channel (`left`, or kMixAllChannels) on both outputs, centred
};

/// Camera Raw "Decode Using": what the camera wrote, or the clip's own settings.
enum class RawDecode : quint8 { Metadata, Clip };
/// Camera Raw white balance: as shot, a preset, or temperature and tint by hand.
enum class RawWhiteBalance : quint8 {
    AsShot,
    Daylight,
    Cloudy,
    Shade,
    Tungsten,
    Fluorescent,
    Flash,
    Custom
};
/// Camera Raw decode quality. Auto: a frame sequence plays at half size and is otherwise full
/// size, a single photo is half size (as always). Half: half size in the viewers, full on export.
enum class RawQuality : quint8 { Auto, Full, Half };

/// The Camera Raw settings of one media item (Color page and Clip Attributes). Everything but
/// `decode` and `quality` counts only with RawDecode::Clip.
struct CameraRaw
{
    RawDecode decode = RawDecode::Metadata;
    RawWhiteBalance whiteBalance = RawWhiteBalance::AsShot;
    int temperature = 6500; ///< kelvin (Custom)
    int tint = 0; ///< -150 (green) ... 150 (magenta) (Custom)
    double exposure = 0.0; ///< stops
    int highlights = 0; ///< -100 ... 100
    int shadows = 0; ///< -100 ... 100
    bool highlightRecovery = false;
    int sharpness = 0; ///< 0 (off) ... 100
    RawQuality quality = RawQuality::Auto;

    friend bool operator==(const CameraRaw&, const CameraRaw&) = default;
};

/// Source channel index meaning "no channel": the output is silent.
inline constexpr int kMutedChannel = -1;
/// Source channel index meaning "all channels mixed" (Mono format only).
inline constexpr int kMixAllChannels = -2;

/// Interpretation of one media pool item. Stored on MediaItem::attributes (the single source
/// of truth, edited by Clip > Clip Attributes) and mirrored into ClipData::attributes of every
/// clip of that item by Project::syncDerived(), so render snapshots carry it without a media
/// pool lookup. The audio channel routing may be overridden per timeline clip
/// (ClipData::audioMapping); the mirror then carries the clip's own routing. Plain value type.
inline constexpr int kSuperScaleAuto = 1;

struct ClipAttributes
{
    // ---- Video ----
    /// Pixel aspect ratio (width / height of one pixel). {0, 1} (invalid) = the file's own
    /// sample aspect ratio.
    Rational pixelAspect {0, 1};
    DataLevels levels = DataLevels::Auto;
    FieldOrder fieldOrder = FieldOrder::Auto;
    /// Deinterlace (keep the first field, interpolate the other): Resolve's "Enable
    /// Deinterlacing". Ignored for progressive material.
    bool deinterlace = false;
    /// Extra clockwise rotation applied on top of the file's own (0, 90, 180, 270 degrees).
    int rotation = 0;
    /// Video frame rate override: the file's frames are played at this rate (a 60 fps file at
    /// 24 fps runs 2.5 times slower). {0, 1} (invalid) = the file's own rate. It acts as a
    /// speed of frameRateScale() on the clips added from the item (spec 89.17).
    Rational frameRate {0, 1};
    AlphaMode alphaMode = AlphaMode::Auto;
    /// Input LUT (Media Pool > 3D LUT): a .cube file applied to the file's picture before the
    /// clip's node graph, on every viewer, thumbnail, render and export. Absolute path;
    /// empty = none. Saved as an optional key, so an older build simply ignores it.
    QString inputLut;
    /// Camera RAW files (DNG and others): how they are developed.
    CameraRaw cameraRaw;
    /// Super Scale (spec 383): a local AI model enlarges the picture. 0 = off (the default),
    /// kSuperScaleAuto = as much as the timeline needs, 2 to 4 = that many times.
    int superScale = 0;
    int superScaleSharpness = 1; ///< 0 low, 1 medium, 2 high
    /// Input Color Space in a colour managed project (core/ColorManagement.h id). Empty =
    /// automatic, from the file's metadata. Saved as an optional key; unmanaged ignores it.
    QString inputColorSpace;

    // ---- Audio ----
    ChannelFormat channelFormat = ChannelFormat::Auto;
    int left = 0; ///< source channel of the left output (Mono: the channel), or kMuted...
    int right = 1; ///< source channel of the right output (Stereo), or kMutedChannel
    /// Which audio tracks (streams) of the file new edits bring in: bit n = track n (0-based).
    /// 0 = all of them (the default). Does not change clips that are already on the timeline.
    quint64 audioTracks = 0;

    // ---- Timecode ----
    bool overrideTimecode = false;
    /// Start timecode of the media in frames at the item's own frame rate (timeline rate for
    /// audio-only media); used when overrideTimecode is on.
    int64_t startTimecodeFrames = 0;

    /// True when every attribute has its default (the file is used as is).
    [[nodiscard]] bool isDefault() const { return *this == ClipAttributes {}; }
    /// True when the video geometry or decoding differs from the file (PAR, rotation, levels,
    /// deinterlacing).
    [[nodiscard]] bool affectsVideo() const
    {
        return pixelAspect.isValid() || levels != DataLevels::Auto || rotation != 0
            || frameRate.isValid() || alphaMode != AlphaMode::Auto || (deinterlace && fieldOrder != FieldOrder::Progressive) || superScale != 0;
    }
    /// True when an input LUT is set.
    [[nodiscard]] bool hasInputLut() const { return !inputLut.isEmpty(); }
    /// True when the audio channel routing differs from the decoder's default.
    [[nodiscard]] bool affectsAudio() const { return channelFormat != ChannelFormat::Auto; }

    friend bool operator==(const ClipAttributes&, const ClipAttributes&) = default;
};

/// The channel routing part of ClipAttributes ("---- Audio ----"): what a timeline clip can
/// override for itself (ClipData::audioMapping, spec 31.16).
struct AudioMapping
{
    ChannelFormat channelFormat = ChannelFormat::Auto;
    int left = 0;
    int right = 1;

    friend bool operator==(const AudioMapping&, const AudioMapping&) = default;
};

/// The channel routing of @p attributes.
[[nodiscard]] inline AudioMapping audioMappingOf(const ClipAttributes& attributes)
{
    return {attributes.channelFormat, attributes.left, attributes.right};
}

/// @p attributes with its channel routing replaced by @p mapping.
[[nodiscard]] inline ClipAttributes withAudioMapping(
    ClipAttributes attributes, const AudioMapping& mapping)
{
    attributes.channelFormat = mapping.channelFormat;
    attributes.left = mapping.left;
    attributes.right = mapping.right;
    return attributes;
}

/// True when audio track @p track (0-based) is used by new edits under @p attributes.
[[nodiscard]] inline bool audioTrackUsed(const ClipAttributes& attributes, int track)
{
    return track >= 0 && track < 64
        && (attributes.audioTracks == 0 || (attributes.audioTracks >> track) & 1u);
}

/// Normalises a rotation in degrees to 0, 90, 180 or 270 (nearest quarter turn).
[[nodiscard]] int normalizedRotation(int degrees);

/// Speed factor of the frame rate override for a file of rate @p fileRate: override / file
/// (60 fps file played as 24: 0.4). 1 when there is no override or a rate is unknown.
[[nodiscard]] double frameRateScale(const ClipAttributes& attributes, Rational fileRate);

/// Pixel aspect ratio of a picture: @p attributes' override, else @p fileSar (invalid / 0 →
/// square).
[[nodiscard]] Rational effectivePixelAspect(const ClipAttributes& attributes, Rational fileSar);

/// Linear gain matrix of the audio mapping for a source with @p channels channels: fills
/// @p matrix (2 rows of @p channels, row 0 = left output) and returns true, or returns false
/// when the decoder's default layout applies (Auto, or no channels). Mono with
/// kMixAllChannels sums all channels at 1 / channels each (cannot clip).
bool channelMatrix(const ClipAttributes& attributes, int channels, double* matrix);

/// Short identifiers used by project files and the dialog ("auto", "video", "full", ...).
[[nodiscard]] QString dataLevelsToString(DataLevels levels);
[[nodiscard]] DataLevels dataLevelsFromString(const QString& s);
[[nodiscard]] QString fieldOrderToString(FieldOrder order);
[[nodiscard]] FieldOrder fieldOrderFromString(const QString& s);
[[nodiscard]] QString alphaModeToString(AlphaMode mode);
[[nodiscard]] AlphaMode alphaModeFromString(const QString& s);
[[nodiscard]] QString channelFormatToString(ChannelFormat format);
[[nodiscard]] ChannelFormat channelFormatFromString(const QString& s);

// ---- Clip fades (fade handles at the top corners of a clip, spec section 31) ----

/// Shape of a fade (spec section 59): maps the fade's progress @p t (0 at the outer end, the
/// clip edge, to 1 at the inner end, where the fade reaches full level) through the power
/// curve t^(4^curve). @p curve is clamped to -1 ... +1: 0 is exactly @p t (linear, bit-identical
/// to fades without a curve), positive = slow start, negative = fast start. 0 maps to 0 and 1
/// to 1 for every curve. The audio gain is sin(shape * pi / 2), the video factor the shape.
[[nodiscard]] double fadeShape(double t, double curve);

/// Video fade factor (0..1, multiplies the clip's opacity) at clip-local frame @p local of a
/// clip @p duration frames long with fade-in @p fadeIn and fade-out @p fadeOut frames:
/// linear, 0 on the clip's first frame and reaching 1 after `fadeIn` frames; mirrored at the
/// end (the last frame is 0). Fades longer than the clip are clamped to it.
[[nodiscard]] double videoFadeFactor(int64_t local, int64_t duration, int64_t fadeIn,
    int64_t fadeOut, double fadeInCurve = 0.0, double fadeOutCurve = 0.0);

/// Audio fade gain (0..1) at the fractional clip-local frame @p local: the equal-power curve
/// sin(t * pi / 2) over the fade-in (t from 0 at the clip start to 1 after `fadeIn` frames) and
/// cos(...) over the fade-out (1 at its start, 0 at the clip end), like the mixer's
/// crossfades. Fades longer than the clip are clamped to it.
/// The progress of each fade goes through fadeShape() with its curve first.
[[nodiscard]] double audioFadeGain(double local, int64_t duration, int64_t fadeIn, int64_t fadeOut,
    double fadeInCurve = 0.0, double fadeOutCurve = 0.0);

} // namespace kk
