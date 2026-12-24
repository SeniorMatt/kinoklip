// SPDX-License-Identifier: GPL-3.0-or-later
// ExportSettings — everything one render job needs to know besides the timeline: container,
// video/audio codec settings, output size, render range and output file. Plain value type with
// a JSON form (presets, render queue persistence).
#pragma once

#include "core/Surround.h"
#include "export/ExportFormats.h"
#include "export/SubtitleExport.h"
#include "render/LoudnessStandards.h"

#include <QDateTime>
#include <QJsonObject>
#include <QSize>
#include <QString>
#include <QVector>

#include <cstdint>

namespace kk {

struct TimelineData;

/// Which encoder implementation to prefer for codecs that have hardware encoders.
enum class EncoderBackend {
    Auto, ///< best available: NVENC → VAAPI → QSV → software (see EncoderCatalog)
    Software, ///< libx264 / libx265 / libsvtav1 / libvpx-vp9
    Nvenc, ///< NVIDIA NVENC
    Vaapi, ///< VAAPI on an Intel/AMD render node
    Qsv, ///< Intel Quick Sync (oneVPL / libmfx)
    Amf, ///< AMD AMF (Windows)
    Mf, ///< Windows Media Foundation hardware transforms (h264_mf, hevc_mf)
    VideoToolbox ///< macOS (h264_videotoolbox, hevc_videotoolbox)
};

/// Stable id of a backend ("auto", "software", "nvenc", "vaapi", "qsv", "amf", "mf",
/// "videotoolbox").
[[nodiscard]] QString encoderBackendId(EncoderBackend backend);
/// Parses encoderBackendId(); unknown → Auto.
[[nodiscard]] EncoderBackend encoderBackendFromId(const QString& id);
/// UI name ("Auto", "Software", "NVIDIA NVENC", ...).
[[nodiscard]] QString encoderBackendName(EncoderBackend backend);

/// Constant quality (CRF / CQ / QP / qscale) or target average bitrate.
enum class RateControl {
    Quality,
    Bitrate
};

/// Which frames to render.
enum class RangeMode {
    Entire, ///< frame 0 to the end of the last clip
    InOut, ///< the timeline's mark in / mark out (falls back to Entire edges if unset)
    Custom ///< ExportSettings::rangeIn / rangeOut
};

/// Deliver > Advanced Settings > Color space tag: the primaries and matrix of the file.
enum class ColorSpaceTag {
    Rec709, ///< BT.709 (the default; sRGB for RGB image formats)
    Rec2020 ///< BT.2020 wide gamut (10-bit H.265 / AV1 only)
};

/// Deliver > Advanced Settings > Gamma tag: the transfer function of the file.
enum class GammaTag {
    Rec709, ///< BT.709 / sRGB-ish SDR (the default)
    Pq, ///< SMPTE ST 2084 (HDR10); needs Rec.2020
    Hlg ///< ARIB STD-B67 hybrid log-gamma; needs Rec.2020
};

/// Stable ids ("rec709", "rec2020" / "rec709", "pq", "hlg"); parsers fall back to @p fallback.
[[nodiscard]] QString colorSpaceTagId(ColorSpaceTag tag);
[[nodiscard]] ColorSpaceTag colorSpaceTagFromId(const QString& id, ColorSpaceTag fallback);
[[nodiscard]] QString gammaTagId(GammaTag tag);
[[nodiscard]] GammaTag gammaTagFromId(const QString& id, GammaTag fallback);

/// True for the codecs that can carry Rec.2020 / PQ / HLG in Kinoklip (10-bit H.265, AV1 and
/// ProRes 422 / 4444, which the QuickTime / mov muxer tags like the others).
[[nodiscard]] bool codecCarriesHdr(const QString& codecId);

/// Primaries of the mastering display written into the HDR10 metadata (SMPTE ST 2086).
enum class MasterPrimaries {
    P3D65, ///< DCI-P3 with the D65 white point: the usual grading monitor (the default)
    Rec2020 ///< BT.2020 primaries (a laser / quantum dot reference display)
};
[[nodiscard]] QString masterPrimariesId(MasterPrimaries p);
[[nodiscard]] MasterPrimaries masterPrimariesFromId(const QString& id, MasterPrimaries fallback);

/// HDR10 static metadata written with PQ renders (SMPTE ST 2086 and CTA-861.3).
struct HdrMetadata
{
    MasterPrimaries primaries = MasterPrimaries::P3D65; ///< mastering display primaries
    double masterMaxNits = 1000.0; ///< mastering display peak luminance
    double masterMinNits = 0.0001; ///< mastering display black level
    int maxCll = 1000; ///< MaxCLL: brightest pixel of the programme, nits
    int maxFall = 400; ///< MaxFALL: highest frame-average light level, nits

    friend bool operator==(const HdrMetadata&, const HdrMetadata&) = default;
};

/// The first option in an "a=b:c=d" string for x264 / x265 that makes the encoder read or write a
/// file or start a program ("dump-yuv", "stats", "csv", ...), or empty. A project or a preset can
/// come from somebody else, so such options never reach the encoder.
[[nodiscard]] QString encoderFileOption(const QString& extra);
/// What the user is told about such an @p option.
[[nodiscard]] QString encoderFileOptionText(const QString& option);

/// Deliver > Advanced Settings: the x264 / x265 encoder controls (spec 345). The defaults
/// leave the encoder exactly as the simple settings configure it.
struct EncoderTuning
{
    QString preset; ///< "ultrafast" .. "placebo"; empty = from VideoExportSettings::speed
    QString tune; ///< empty = none
    QString profile; ///< empty = chosen by the encoder
    QString level; ///< "4.1", "5.1", ...; empty = automatic
    int maxRateKbps = 0; ///< peak rate (constrained quality / bitrate); 0 = automatic
    int bufferKbits = 0; ///< VBV buffer; 0 = automatic
    bool twoPass = false; ///< average bitrate only
    int bFrames = -1; ///< consecutive B-frames; -1 = the preset's choice
    int refFrames = 0; ///< reference frames; 0 = the preset's choice
    QString extra; ///< "key=value:key=value", handed to the encoder

    friend bool operator==(const EncoderTuning&, const EncoderTuning&) = default;
};

/// Video stream settings.
struct VideoExportSettings
{
    QString codec = QStringLiteral("h264"); ///< VideoCodecInfo id
    EncoderBackend encoder = EncoderBackend::Auto;
    QString profile; ///< VideoCodecInfo::profiles entry (ProRes/DNxHR); empty = default
    RateControl rateControl = RateControl::Quality;
    int quality = 20; ///< in the codec's scale (VideoCodecInfo::qualityMin..Max)
    int bitrateKbps = 16000; ///< average target in kbit/s (RateControl::Bitrate)
    /// Encoder speed/efficiency trade-off: "fast", "medium" or "slow" (mapped per encoder).
    QString speed = QStringLiteral("medium");
    /// Output width in pixels; 0 = timeline width, or proportional when only height is set.
    int width = 0;
    /// Output height in pixels; 0 = timeline height, or proportional when only width is set.
    int height = 0;
    bool alpha = false; ///< keep transparency (only for alpha-capable codecs/profiles)
    /// Distance between key frames in frames; 0 = automatic (one every 2 seconds).
    int keyframeInterval = 0;
    /// Allow B-frames (frame reordering) in inter-frame codecs. Off: every frame only refers
    /// to earlier ones (some editing and streaming tools want that).
    bool frameReordering = true;
    /// Favour decoding speed over compression (H.264: libx264 "tune fastdecode" = CAVLC, no
    /// deblocking / weighted prediction; VAAPI: CAVLC). Proxy media; not in the JSON form.
    bool fastDecode = false;
    ColorSpaceTag colorSpace = ColorSpaceTag::Rec709;
    GammaTag gamma = GammaTag::Rec709;
    HdrMetadata hdr; ///< written when gamma is PQ
    EncoderTuning tuning; ///< H.264 / H.265 software encoders only

    /// True when the advanced encoder settings change anything (they need x264 / x265).
    [[nodiscard]] bool usesTuning() const
    {
        return (codec == QLatin1String("h264") || codec == QLatin1String("hevc"))
            && tuning != EncoderTuning {};
    }
    /// True when the render makes an analysis pass before the final one.
    [[nodiscard]] bool usesTwoPasses() const
    {
        return usesTuning() && tuning.twoPass && rateControl == RateControl::Bitrate;
    }

    /// True if the file is Rec.2020 and/or PQ / HLG, which the encoder writes as 10-bit.
    [[nodiscard]] bool wideGamut() const
    {
        return colorSpace == ColorSpaceTag::Rec2020 || gamma != GammaTag::Rec709;
    }
    /// True for PQ and HLG (high dynamic range output).
    [[nodiscard]] bool isHdr() const { return gamma != GammaTag::Rec709; }

    friend bool operator==(const VideoExportSettings&, const VideoExportSettings&) = default;
};

/// Audio stream settings.
struct AudioExportSettings
{
    bool enabled = true; ///< false = no audio stream
    QString codec = QStringLiteral("aac"); ///< AudioCodecInfo id
    int bitrateKbps = 320; ///< lossy codecs only
    int sampleRate = 48000; ///< Hz (the mixer runs at 48 kHz; other rates are resampled)
    int bitDepth = 16; ///< FLAC only: 16 or 24
    /// Deliver > Audio > "Normalize audio to" (spec 134): the render measures the integrated
    /// loudness of the whole mix first and sets one gain so the file reaches the target; if the
    /// true peak would pass the target's ceiling the output is limited. Off by default.
    bool normalize = false;
    loudness::Target normalizeTarget; ///< the standard (or custom numbers) to reach
    /// Deliver > Audio > Channels: 0 = follow the timeline's main bus (mono = one channel, 5.1 =
    /// six, 7.1 = eight), 2 = always stereo (the downmix of 5.1 / 7.1, mono on both sides).
    int channels = 0;

    friend bool operator==(const AudioExportSettings&, const AudioExportSettings&) = default;

    /// The channel count of the file: 6 / 8 only for a 5.1 / 7.1 main bus, a codec that can carry
    /// that many and no stereo override; 1 for a mono main bus without one; otherwise 2.
    [[nodiscard]] int effectiveChannels(BusFormat format) const;
};

/// How the files of "Individual clips" are named (Deliver > Render: Individual clips).
enum class ClipNaming {
    ClipName, ///< the timeline clip's name
    SourceName, ///< the name of the clip's media file
    NumberedClipName ///< "001_" + the clip's name, in timeline order
};

/// Complete settings of one render job.
struct ExportSettings
{
    QString container = QStringLiteral("mp4"); ///< ContainerInfo id
    bool videoEnabled = true; ///< ignored by audio-only containers
    VideoExportSettings video;
    AudioExportSettings audio;
    SubtitleExportSettings subtitles; ///< Deliver > File: Export Subtitle
    RangeMode range = RangeMode::Entire;
    int64_t rangeIn = 0; ///< RangeMode::Custom: first frame
    int64_t rangeOut = 0; ///< RangeMode::Custom: exclusive end frame
    /// Output file. Image sequences: a "%0Nd" in the name is the frame number; without one,
    /// "_%05d" is inserted before the extension (see sequencePattern()).
    QString outputPath;
    /// Render every clip of the range to its own file in the folder of outputPath (see
    /// export/IndividualClips.h). Off by default and then not written to JSON.
    bool individualClips = false;
    /// Colour managed timelines: tag the file with the output color space. Off for render
    /// cache and proxy files, which are read back as they are. Not written to JSON.
    bool colorTags = true;
    ClipNaming clipNaming = ClipNaming::ClipName;
    /// Individual clips: extra frames rendered before and after each clip (0..1000).
    int clipHandles = 0;
    /// MP4, QuickTime, Matroska and WebM: the timeline markers of the rendered range become
    /// chapters of the file (spec 380.14). Off by default and then not written to JSON.
    bool chapters = false;
    /// The project's data burn-in is drawn into the video (core/BurnIn.h). Off = never for this
    /// job; on is the default and then not written to JSON.
    bool burnIn = true;

    /// The container descriptor (never null for a validated settings object).
    [[nodiscard]] const ContainerInfo* containerInfo() const { return findContainer(container); }
    /// Output kind of the container (Movie when the container is unknown).
    [[nodiscard]] OutputKind kind() const;
    /// True if a video stream / image output is produced.
    [[nodiscard]] bool hasVideo() const;
    /// True if an audio stream is produced.
    [[nodiscard]] bool hasAudio() const;
    /// True if captions are drawn into the picture (subtitle export on, mode BurnIn).
    [[nodiscard]] bool burnsInSubtitles() const;
    /// Embedded subtitle codec this job uses ("" = no embedded stream: export off, another
    /// mode, or a container without subtitle streams).
    [[nodiscard]] QString embeddedSubtitleCodec() const;
    /// True if the output keeps transparency (alpha requested and supported by codec/profile).
    [[nodiscard]] bool keepsAlpha() const;

    /// Output size for @p timeline (custom size or timeline size; rounded down to even for
    /// chroma-subsampled codecs; at least 2x2).
    [[nodiscard]] QSize outputSize(const TimelineData& timeline) const;
    /// Size of the timeline's picture inside outputSize(): smaller in one direction when the shapes
    /// differ (black bars fill the rest; the picture is never stretched).
    [[nodiscard]] QSize pictureSize(const TimelineData& timeline) const;
    /// Frame range [first, end) for @p timeline. An empty timeline yields an empty range.
    [[nodiscard]] std::pair<int64_t, int64_t> frameRange(const TimelineData& timeline) const;

    /// Checks codec/container combinations and values. @return false with a message.
    [[nodiscard]] bool validate(QString* error) const;
    /// Fixes up a combination after the container changed: picks the container's default
    /// codecs if the current ones are not allowed there, clamps the quality range.
    void normalize();

    /// JSON form (only settings that matter for the container are meaningful).
    [[nodiscard]] QJsonObject toJson() const;
    /// Reads toJson() output; missing keys keep the values of @p base.
    [[nodiscard]] static ExportSettings fromJson(
        const QJsonObject& json, const ExportSettings& base);

    friend bool operator==(const ExportSettings&, const ExportSettings&) = default;
};

/// One chapter of a rendered file, in milliseconds from its start.
struct ExportChapter
{
    int64_t startMs = 0;
    int64_t endMs = 0;
    QString title;
};

/// The chapters that the markers of @p timeline give the frames [@p first, @p end): one from each
/// marker to the next, and one named "Start" before the first marker if it is not at the start
/// (video sites ask for a chapter at 0:00). Empty without a marker in the range.
[[nodiscard]] QVector<ExportChapter> markerChapters(
    const TimelineData& timeline, int64_t first, int64_t end);

/// The render file name with %{Project}, %{Timeline}, %{Date} (yyyy-MM-dd) and %{Time}
/// (HH-mm) filled in; characters no file name can have become "-" (spec 380.13).
[[nodiscard]] QString expandFileNameTokens(const QString& name, const QString& project,
    const QString& timeline, const QDateTime& when);

/// "/out/shot.png" → "/out/shot_%05d.png"; a path already containing "%" is returned as is.
[[nodiscard]] QString sequencePattern(const QString& path);

/// Replaces (or appends) the extension of @p path with the container's extension.
[[nodiscard]] QString withContainerExtension(const QString& path, const QString& containerId);

} // namespace kk
