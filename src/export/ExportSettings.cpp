// SPDX-License-Identifier: GPL-3.0-or-later
// ExportSettings — derived values, validation, normalisation and the JSON form.
#include "export/ExportSettings.h"

#include "core/TimelineData.h"

#include <QDateTime>
#include <QCoreApplication>
#include <QFileInfo>
#include <QRegularExpression>
#include <QSet>
#include <QJsonValue>

#include <algorithm>
#include <cmath>

namespace kk {

namespace {

QString tr(const char* text)
{
    return QCoreApplication::translate("kk::ExportSettings", text);
}

constexpr int kMaxDimension = 16384; ///< sanity limit for custom output sizes (pixels)

QString rateControlId(RateControl rc)
{
    return rc == RateControl::Bitrate ? QStringLiteral("bitrate") : QStringLiteral("quality");
}

QString rangeId(RangeMode mode)
{
    switch (mode) {
    case RangeMode::InOut:
        return QStringLiteral("inout");
    case RangeMode::Custom:
        return QStringLiteral("custom");
    case RangeMode::Entire:
        break;
    }
    return QStringLiteral("entire");
}

RangeMode rangeFromId(const QString& id, RangeMode fallback)
{
    if (id == QLatin1String("entire")) {
        return RangeMode::Entire;
    }
    if (id == QLatin1String("inout")) {
        return RangeMode::InOut;
    }
    if (id == QLatin1String("custom")) {
        return RangeMode::Custom;
    }
    return fallback;
}

} // namespace

QString encoderBackendId(EncoderBackend backend)
{
    switch (backend) {
    case EncoderBackend::Software:
        return QStringLiteral("software");
    case EncoderBackend::Nvenc:
        return QStringLiteral("nvenc");
    case EncoderBackend::Vaapi:
        return QStringLiteral("vaapi");
    case EncoderBackend::Qsv:
        return QStringLiteral("qsv");
    case EncoderBackend::Amf:
        return QStringLiteral("amf");
    case EncoderBackend::Mf:
        return QStringLiteral("mf");
    case EncoderBackend::VideoToolbox:
        return QStringLiteral("videotoolbox");
    case EncoderBackend::Auto:
        break;
    }
    return QStringLiteral("auto");
}

EncoderBackend encoderBackendFromId(const QString& id)
{
    for (EncoderBackend b : {EncoderBackend::Software, EncoderBackend::Nvenc, EncoderBackend::Vaapi,
             EncoderBackend::Qsv, EncoderBackend::Amf, EncoderBackend::Mf,
             EncoderBackend::VideoToolbox}) {
        if (encoderBackendId(b) == id) {
            return b;
        }
    }
    return EncoderBackend::Auto;
}

QString encoderBackendName(EncoderBackend backend)
{
    switch (backend) {
    case EncoderBackend::Software:
        return tr("Software");
    case EncoderBackend::Nvenc:
        return tr("NVIDIA NVENC");
    case EncoderBackend::Vaapi:
        return tr("VAAPI (Intel/AMD)");
    case EncoderBackend::Qsv:
        return tr("Intel Quick Sync");
    case EncoderBackend::Amf:
        return tr("AMD AMF");
    case EncoderBackend::Mf:
        return tr("Windows Media Foundation");
    case EncoderBackend::VideoToolbox:
        return tr("Apple VideoToolbox");
    case EncoderBackend::Auto:
        break;
    }
    return tr("Auto (hardware if available)");
}

OutputKind ExportSettings::kind() const
{
    const ContainerInfo* info = containerInfo();
    return info ? info->kind : OutputKind::Movie;
}

QString encoderFileOption(const QString& extra)
{
    // The option names of x264_param_parse() and x265_param_parse() that take a file or a program.
    static const QSet<QString> files {QStringLiteral("stats"), QStringLiteral("qpfile"),
        QStringLiteral("dump-yuv"), QStringLiteral("cqmfile"), QStringLiteral("opencl-clbin"),
        QStringLiteral("log-file"), QStringLiteral("csv"), QStringLiteral("recon"),
        QStringLiteral("recon-y4m-exec"), QStringLiteral("analysis-save"),
        QStringLiteral("analysis-load"), QStringLiteral("analysis-reuse-file"),
        QStringLiteral("zonefile"), QStringLiteral("scaling-list"), QStringLiteral("lambda-file"),
        QStringLiteral("dolby-vision-rpu"), QStringLiteral("dhdr10-info"),
        QStringLiteral("nalu-file"), QStringLiteral("film-grain"),
        QStringLiteral("aom-film-grain"), QStringLiteral("abr-ladder"), QStringLiteral("input"),
        QStringLiteral("output")};
    // FFmpeg takes quotes and backslashes off the names, x264 reads '_' as '-'.
    QString plain = extra.toLower();
    plain.remove(QLatin1Char('\\')).remove(QLatin1Char('\''));
    plain.replace(QLatin1Char('_'), QLatin1Char('-'));
    const auto parts = plain.split(QLatin1Char(':'), Qt::SkipEmptyParts);
    for (const QString& part : parts) {
        const QString key = part.section(QLatin1Char('='), 0, 0).trimmed();
        if (files.contains(key))
            return key;
    }
    return {};
}

QString encoderFileOptionText(const QString& option)
{
    return tr("The extra parameter \"%1\" is not allowed: it reads or writes a file.").arg(option);
}

bool ExportSettings::hasVideo() const
{
    const OutputKind k = kind();
    return k != OutputKind::Audio && (k != OutputKind::Movie || videoEnabled);
}

bool ExportSettings::hasAudio() const
{
    const OutputKind k = kind();
    return k == OutputKind::Audio || (k == OutputKind::Movie && audio.enabled);
}

bool ExportSettings::burnsInSubtitles() const
{
    return subtitles.enabled && subtitles.mode == SubtitleExportMode::BurnIn && hasVideo();
}

QString ExportSettings::embeddedSubtitleCodec() const
{
    if (!subtitles.enabled || subtitles.mode != SubtitleExportMode::Embedded)
        return {};
    const QStringList codecs = subtitleCodecs(container);
    if (codecs.isEmpty())
        return {};
    return codecs.contains(subtitles.embeddedCodec) ? subtitles.embeddedCodec : codecs.front();
}

bool ExportSettings::keepsAlpha() const
{
    if (!video.alpha || !hasVideo()) {
        return false;
    }
    const VideoCodecInfo* codec = findVideoCodec(video.codec);
    if (!codec || !codec->alphaCapable) {
        return false;
    }
    if (codec->id == QLatin1String("prores")) {
        return video.profile.startsWith(QLatin1String("4444"));
    }
    return true;
}

QSize ExportSettings::outputSize(const TimelineData& timeline) const
{
    int w = video.width > 0 ? video.width : timeline.width;
    int h = video.height > 0 ? video.height : timeline.height;
    // One dimension given: the other follows the timeline's aspect ratio (GIF "480 wide").
    if (video.width > 0 && video.height <= 0 && timeline.width > 0) {
        h = int(std::lround(double(video.width) * timeline.height / timeline.width));
    } else if (video.height > 0 && video.width <= 0 && timeline.height > 0) {
        w = int(std::lround(double(video.height) * timeline.width / timeline.height));
    }
    const VideoCodecInfo* codec = findVideoCodec(video.codec);
    if (!codec || codec->needsEvenSize) {
        w &= ~1;
        h &= ~1;
    }
    return {std::clamp(w, 2, kMaxDimension), std::clamp(h, 2, kMaxDimension)};
}

QSize ExportSettings::pictureSize(const TimelineData& timeline) const
{
    const QSize out = outputSize(timeline);
    if (timeline.width <= 0 || timeline.height <= 0)
        return out;
    const QSize fit = QSize(timeline.width, timeline.height).scaled(out, Qt::KeepAspectRatio);
    // Rounding to whole (even) pixels is not another shape: no hairline bars.
    if (out.width() - fit.width() <= 2 && out.height() - fit.height() <= 2)
        return out;
    return fit.expandedTo(QSize(2, 2));
}

std::pair<int64_t, int64_t> ExportSettings::frameRange(const TimelineData& timeline) const
{
    const int64_t end = timeline.duration();
    int64_t first = 0;
    int64_t last = end;
    switch (range) {
    case RangeMode::InOut:
        // Same convention as the timeline: markOut is exclusive; an unset mark keeps the edge.
        if (timeline.markIn >= 0) {
            first = timeline.markIn;
        }
        if (timeline.markOut >= 0) {
            last = timeline.markOut;
        }
        break;
    case RangeMode::Custom:
        first = rangeIn;
        last = rangeOut;
        break;
    case RangeMode::Entire:
        break;
    }
    first = std::max<int64_t>(0, first);
    if (kind() == OutputKind::Still) {
        last = first + 1; // a still is the first frame of the range (the playhead for "grab")
    }
    return {first, std::max(first, last)};
}

bool ExportSettings::validate(QString* error) const
{
    auto fail = [&](const QString& message) {
        if (error) {
            *error = message;
        }
        return false;
    };
    const ContainerInfo* info = containerInfo();
    if (!info) {
        return fail(tr("Unknown output format \"%1\".").arg(container));
    }
    if (outputPath.isEmpty()) {
        return fail(tr("No output file name was given."));
    }
    if (hasVideo() && !info->videoCodecs.contains(video.codec)) {
        return fail(tr("%1 cannot contain %2 video.").arg(info->name, video.codec));
    }
    if (hasAudio() && !info->audioCodecs.contains(audio.codec)) {
        return fail(tr("%1 cannot contain %2 audio.").arg(info->name, audio.codec));
    }
    if (!hasVideo() && !hasAudio()) {
        return fail(tr("Neither video nor audio is enabled."));
    }
    if (hasVideo()) {
        const VideoCodecInfo* codec = findVideoCodec(video.codec);
        if (!codec) {
            return fail(tr("Unknown video codec \"%1\".").arg(video.codec));
        }
        if (!video.profile.isEmpty() && !codec->profiles.isEmpty()
            && !codec->profiles.contains(video.profile)) {
            return fail(tr("Unknown %1 profile \"%2\".").arg(codec->name, video.profile));
        }
        if (video.width < 0 || video.height < 0 || video.width > kMaxDimension
            || video.height > kMaxDimension) {
            return fail(tr("Invalid output resolution %1x%2.").arg(video.width).arg(video.height));
        }
        if (video.wideGamut() && !codecCarriesHdr(video.codec)) {
            return fail(tr("%1 cannot carry Rec.2020, PQ or HLG; use H.265, AV1 or ProRes.")
                            .arg(codec->name));
        }
        if (video.isHdr() && video.colorSpace != ColorSpaceTag::Rec2020) {
            return fail(tr("PQ and HLG need the Rec.2020 color space."));
        }
        if (video.usesTuning() && !video.tuning.extra.isEmpty()) {
            static const QRegularExpression pair(QStringLiteral("^[A-Za-z0-9_-]+=.+$"));
            const auto parts = video.tuning.extra.split(QLatin1Char(':'), Qt::SkipEmptyParts);
            for (const QString& part : parts) {
                if (!pair.match(part.trimmed()).hasMatch())
                    return fail(tr("Extra parameters are written as key=value, separated by "
                                   "colons; \"%1\" is not.")
                                    .arg(part));
            }
            if (const QString file = encoderFileOption(video.tuning.extra); !file.isEmpty())
                return fail(encoderFileOptionText(file));
        }
        if (video.rateControl == RateControl::Bitrate && codec->hasBitrate
            && video.bitrateKbps <= 0) {
            return fail(tr("The video bitrate must be positive."));
        }
    }
    if (hasAudio()) {
        const AudioCodecInfo* codec = findAudioCodec(audio.codec);
        if (!codec) {
            return fail(tr("Unknown audio codec \"%1\".").arg(audio.codec));
        }
        if (!codec->sampleRates.contains(audio.sampleRate)) {
            return fail(tr("%1 does not support %2 Hz.").arg(codec->name).arg(audio.sampleRate));
        }
        if (!codec->lossless && audio.bitrateKbps <= 0) {
            return fail(tr("The audio bitrate must be positive."));
        }
    }
    if (range == RangeMode::Custom && rangeOut <= rangeIn && kind() != OutputKind::Still) {
        return fail(tr("The render range is empty."));
    }
    return true;
}

void ExportSettings::normalize()
{
    const ContainerInfo* info = containerInfo();
    if (!info) {
        return;
    }
    if (!info->videoCodecs.isEmpty() && !info->videoCodecs.contains(video.codec)) {
        video.codec = info->videoCodecs.first();
        video.profile.clear();
    }
    if (!info->audioCodecs.isEmpty() && !info->audioCodecs.contains(audio.codec)) {
        audio.codec = info->audioCodecs.first();
    }
    // Rec.2020 / PQ / HLG only exist for codecs that can be 10-bit (the Deliver page greys the
    // choices out); PQ and HLG imply the Rec.2020 primaries.
    if (!codecCarriesHdr(video.codec)) {
        video.colorSpace = ColorSpaceTag::Rec709;
        video.gamma = GammaTag::Rec709;
    } else if (video.isHdr()) {
        video.colorSpace = ColorSpaceTag::Rec2020;
    }
    // Hardware encoders write 8-bit NV12, so Rec.2020 / PQ / HLG renders use the software
    // encoder; the Deliver page shows that (the hardware choices are disabled), never a silent
    // switch at render time.
    if (video.wideGamut() && video.encoder != EncoderBackend::Auto
        && video.encoder != EncoderBackend::Software) {
        video.encoder = EncoderBackend::Software;
    }
    if (const VideoCodecInfo* codec = findVideoCodec(video.codec)) {
        if (!codec->profiles.isEmpty() && !codec->profiles.contains(video.profile)) {
            video.profile = codec->profiles.first();
        }
        if (codec->profiles.isEmpty()) {
            video.profile.clear();
        }
        if (codec->hasQuality
            && (video.quality < codec->qualityMin || video.quality > codec->qualityMax)) {
            video.quality = codec->qualityDefault;
        }
    }
    if (const AudioCodecInfo* codec = findAudioCodec(audio.codec)) {
        if (!codec->sampleRates.contains(audio.sampleRate)) {
            audio.sampleRate = codec->sampleRates.first();
        }
    }
    audio.normalizeTarget = loudness::clamped(audio.normalizeTarget);
    audio.channels = audio.channels == 2 ? 2 : 0;
    if (!outputPath.isEmpty()) {
        outputPath = withContainerExtension(outputPath, container);
    }
}

QString colorSpaceTagId(ColorSpaceTag tag)
{
    return tag == ColorSpaceTag::Rec2020 ? QStringLiteral("rec2020") : QStringLiteral("rec709");
}

ColorSpaceTag colorSpaceTagFromId(const QString& id, ColorSpaceTag fallback)
{
    if (id == QLatin1String("rec2020"))
        return ColorSpaceTag::Rec2020;
    if (id == QLatin1String("rec709"))
        return ColorSpaceTag::Rec709;
    return fallback;
}

QString gammaTagId(GammaTag tag)
{
    switch (tag) {
    case GammaTag::Pq:
        return QStringLiteral("pq");
    case GammaTag::Hlg:
        return QStringLiteral("hlg");
    case GammaTag::Rec709:
        break;
    }
    return QStringLiteral("rec709");
}

GammaTag gammaTagFromId(const QString& id, GammaTag fallback)
{
    if (id == QLatin1String("pq"))
        return GammaTag::Pq;
    if (id == QLatin1String("hlg"))
        return GammaTag::Hlg;
    if (id == QLatin1String("rec709"))
        return GammaTag::Rec709;
    return fallback;
}

bool codecCarriesHdr(const QString& codecId)
{
    return codecId == QLatin1String("hevc") || codecId == QLatin1String("av1")
        || codecId == QLatin1String("prores");
}

QString masterPrimariesId(MasterPrimaries p)
{
    return p == MasterPrimaries::Rec2020 ? QStringLiteral("rec2020") : QStringLiteral("p3d65");
}

MasterPrimaries masterPrimariesFromId(const QString& id, MasterPrimaries fallback)
{
    if (id == QLatin1String("rec2020"))
        return MasterPrimaries::Rec2020;
    if (id == QLatin1String("p3d65"))
        return MasterPrimaries::P3D65;
    return fallback;
}

QJsonObject ExportSettings::toJson() const
{
    QJsonObject v;
    v[QStringLiteral("codec")] = video.codec;
    v[QStringLiteral("encoder")] = encoderBackendId(video.encoder);
    if (!video.profile.isEmpty()) {
        v[QStringLiteral("profile")] = video.profile;
    }
    v[QStringLiteral("rateControl")] = rateControlId(video.rateControl);
    v[QStringLiteral("quality")] = video.quality;
    v[QStringLiteral("bitrateKbps")] = video.bitrateKbps;
    v[QStringLiteral("speed")] = video.speed;
    v[QStringLiteral("width")] = video.width;
    v[QStringLiteral("height")] = video.height;
    v[QStringLiteral("alpha")] = video.alpha;
    v[QStringLiteral("keyframeInterval")] = video.keyframeInterval;
    v[QStringLiteral("frameReordering")] = video.frameReordering;
    // Colour tags only when they differ from the default: files written before 1.13 (and
    // older versions reading new ones) never see the keys.
    if (video.colorSpace != ColorSpaceTag::Rec709)
        v[QStringLiteral("colorSpace")] = colorSpaceTagId(video.colorSpace);
    if (video.gamma != GammaTag::Rec709) {
        v[QStringLiteral("gamma")] = gammaTagId(video.gamma);
        QJsonObject h;
        h[QStringLiteral("masterPrimaries")] = masterPrimariesId(video.hdr.primaries);
        h[QStringLiteral("masterMaxNits")] = video.hdr.masterMaxNits;
        h[QStringLiteral("masterMinNits")] = video.hdr.masterMinNits;
        h[QStringLiteral("maxCll")] = video.hdr.maxCll;
        h[QStringLiteral("maxFall")] = video.hdr.maxFall;
        v[QStringLiteral("hdr")] = h;
    }
    if (video.tuning != EncoderTuning {}) {
        const EncoderTuning& t = video.tuning;
        QJsonObject j;
        auto text = [&j](const char* key, const QString& value) {
            if (!value.isEmpty())
                j[QLatin1String(key)] = value;
        };
        text("preset", t.preset);
        text("tune", t.tune);
        text("profile", t.profile);
        text("level", t.level);
        text("extra", t.extra);
        j[QStringLiteral("maxRateKbps")] = t.maxRateKbps;
        j[QStringLiteral("bufferKbits")] = t.bufferKbits;
        j[QStringLiteral("twoPass")] = t.twoPass;
        j[QStringLiteral("bFrames")] = t.bFrames;
        j[QStringLiteral("refFrames")] = t.refFrames;
        v[QStringLiteral("tuning")] = j;
    }
    QJsonObject a;
    a[QStringLiteral("enabled")] = audio.enabled;
    a[QStringLiteral("codec")] = audio.codec;
    a[QStringLiteral("bitrateKbps")] = audio.bitrateKbps;
    a[QStringLiteral("sampleRate")] = audio.sampleRate;
    a[QStringLiteral("bitDepth")] = audio.bitDepth;
    if (audio.channels != 0)
        a[QStringLiteral("channels")] = audio.channels;
    if (audio.normalize) {
        a[QStringLiteral("normalize")] = true;
        a[QStringLiteral("normalizeTarget")] = loudness::targetToString(audio.normalizeTarget);
    }
    QJsonObject o;
    o[QStringLiteral("container")] = container;
    o[QStringLiteral("videoEnabled")] = videoEnabled;
    o[QStringLiteral("video")] = v;
    o[QStringLiteral("audio")] = a;
    o[QStringLiteral("range")] = rangeId(range);
    o[QStringLiteral("rangeIn")] = double(rangeIn);
    o[QStringLiteral("rangeOut")] = double(rangeOut);
    if (!outputPath.isEmpty()) {
        o[QStringLiteral("outputPath")] = outputPath;
    }
    o[QStringLiteral("subtitles")] = subtitles.toJson();
    if (individualClips) {
        o[QStringLiteral("individualClips")] = true;
        o[QStringLiteral("clipNaming")] = clipNaming == ClipNaming::SourceName
            ? QStringLiteral("source")
            : clipNaming == ClipNaming::NumberedClipName ? QStringLiteral("numbered")
                                                         : QStringLiteral("clip");
        if (clipHandles > 0) {
            o[QStringLiteral("clipHandles")] = clipHandles;
        }
    }
    if (!burnIn) {
        o[QStringLiteral("burnIn")] = false;
    }
    if (chapters) {
        o[QStringLiteral("chapters")] = true;
    }
    return o;
}

ExportSettings ExportSettings::fromJson(const QJsonObject& o, const ExportSettings& base)
{
    ExportSettings s = base;
    auto str = [](const QJsonObject& obj, const char* key, const QString& fallback) {
        const QJsonValue value = obj.value(QLatin1String(key));
        return value.isString() ? value.toString() : fallback;
    };
    auto num = [](const QJsonObject& obj, const char* key, double fallback) {
        const QJsonValue value = obj.value(QLatin1String(key));
        return value.isDouble() ? value.toDouble() : fallback;
    };
    auto boolean = [](const QJsonObject& obj, const char* key, bool fallback) {
        const QJsonValue value = obj.value(QLatin1String(key));
        return value.isBool() ? value.toBool() : fallback;
    };
    s.container = str(o, "container", s.container);
    s.videoEnabled = boolean(o, "videoEnabled", s.videoEnabled);
    const QJsonObject v = o.value(QLatin1String("video")).toObject();
    s.video.codec = str(v, "codec", s.video.codec);
    if (v.contains(QLatin1String("encoder"))) {
        s.video.encoder = encoderBackendFromId(str(v, "encoder", {}));
    }
    s.video.profile = str(v, "profile", s.video.profile);
    if (v.contains(QLatin1String("rateControl"))) {
        s.video.rateControl = str(v, "rateControl", {}) == QLatin1String("bitrate")
            ? RateControl::Bitrate
            : RateControl::Quality;
    }
    s.video.quality = int(num(v, "quality", s.video.quality));
    s.video.bitrateKbps = int(num(v, "bitrateKbps", s.video.bitrateKbps));
    s.video.speed = str(v, "speed", s.video.speed);
    s.video.width = int(num(v, "width", s.video.width));
    s.video.height = int(num(v, "height", s.video.height));
    s.video.alpha = boolean(v, "alpha", s.video.alpha);
    s.video.keyframeInterval
        = std::max(0, int(num(v, "keyframeInterval", s.video.keyframeInterval)));
    s.video.frameReordering = boolean(v, "frameReordering", s.video.frameReordering);
    s.video.colorSpace
        = colorSpaceTagFromId(str(v, "colorSpace", {}), s.video.colorSpace);
    s.video.gamma = gammaTagFromId(str(v, "gamma", {}), s.video.gamma);
    if (v.contains(QLatin1String("hdr"))) {
        const QJsonObject h = v.value(QLatin1String("hdr")).toObject();
        s.video.hdr.primaries = masterPrimariesFromId(
            h.value(QLatin1String("masterPrimaries")).toString(), s.video.hdr.primaries);
        s.video.hdr.masterMaxNits
            = std::clamp(num(h, "masterMaxNits", s.video.hdr.masterMaxNits), 1.0, 10000.0);
        s.video.hdr.masterMinNits
            = std::clamp(num(h, "masterMinNits", s.video.hdr.masterMinNits), 0.0, 10.0);
        s.video.hdr.maxCll = std::clamp(int(num(h, "maxCll", s.video.hdr.maxCll)), 0, 10000);
        s.video.hdr.maxFall = std::clamp(int(num(h, "maxFall", s.video.hdr.maxFall)), 0, 10000);
    }
    // A video object without the key is a job or preset with the default tuning.
    if (o.contains(QLatin1String("video"))) {
        const QJsonObject j = v.value(QLatin1String("tuning")).toObject();
        EncoderTuning t;
        t.preset = str(j, "preset", {});
        t.tune = str(j, "tune", {});
        t.profile = str(j, "profile", {});
        t.level = str(j, "level", {});
        t.extra = str(j, "extra", {});
        t.maxRateKbps = std::clamp(int(num(j, "maxRateKbps", 0)), 0, 2000000);
        t.bufferKbits = std::clamp(int(num(j, "bufferKbits", 0)), 0, 2000000);
        t.twoPass = boolean(j, "twoPass", false);
        t.bFrames = std::clamp(int(num(j, "bFrames", -1)), -1, 16);
        t.refFrames = std::clamp(int(num(j, "refFrames", 0)), 0, 16);
        s.video.tuning = t;
    }
    const QJsonObject a = o.value(QLatin1String("audio")).toObject();
    s.audio.enabled = boolean(a, "enabled", s.audio.enabled);
    s.audio.codec = str(a, "codec", s.audio.codec);
    s.audio.bitrateKbps = int(num(a, "bitrateKbps", s.audio.bitrateKbps));
    s.audio.sampleRate = int(num(a, "sampleRate", s.audio.sampleRate));
    s.audio.bitDepth = int(num(a, "bitDepth", s.audio.bitDepth));
    s.audio.channels = int(num(a, "channels", s.audio.channels)) == 2 ? 2 : 0;
    s.audio.normalize = boolean(a, "normalize", s.audio.normalize);
    s.audio.normalizeTarget
        = loudness::targetFromString(str(a, "normalizeTarget", {}), s.audio.normalizeTarget);
    s.range = rangeFromId(str(o, "range", {}), s.range);
    s.rangeIn = int64_t(num(o, "rangeIn", double(s.rangeIn)));
    s.rangeOut = int64_t(num(o, "rangeOut", double(s.rangeOut)));
    s.outputPath = str(o, "outputPath", s.outputPath);
    s.subtitles = SubtitleExportSettings::fromJson(
        o.value(QStringLiteral("subtitles")).toObject(), base.subtitles);
    s.individualClips = boolean(o, "individualClips", s.individualClips);
    if (o.contains(QLatin1String("clipNaming"))) {
        const QString id = str(o, "clipNaming", {});
        s.clipNaming = id == QLatin1String("source") ? ClipNaming::SourceName
            : id == QLatin1String("numbered")        ? ClipNaming::NumberedClipName
                                                     : ClipNaming::ClipName;
    }
    s.clipHandles = std::clamp(int(num(o, "clipHandles", s.clipHandles)), 0, 1000);
    s.chapters = o.value(QLatin1String("chapters")).toBool(false);
    s.burnIn = o.value(QLatin1String("burnIn")).toBool(true);
    return s;
}

QVector<ExportChapter> markerChapters(const TimelineData& timeline, int64_t first, int64_t end)
{
    QVector<ExportChapter> chapters;
    const double msPerFrame = 1000.0 / timeline.fps.toDouble();
    auto ms = [&](int64_t frame) { return int64_t(std::llround(double(frame - first) * msPerFrame)); };
    for (const Marker& marker : timeline.markers) { // sorted by frame
        if (marker.frame < first || marker.frame >= end)
            continue;
        if (chapters.isEmpty() && marker.frame > first)
            chapters.append({0, 0, QCoreApplication::translate("kk::exporter", "Start")});
        const QString title = marker.name.isEmpty()
            ? QCoreApplication::translate("kk::exporter", "Chapter %1").arg(chapters.size() + 1)
            : marker.name;
        chapters.append({ms(marker.frame), 0, title});
    }
    for (qsizetype i = 0; i < chapters.size(); ++i)
        chapters[i].endMs = i + 1 < chapters.size() ? chapters[i + 1].startMs : ms(end);
    return chapters;
}

QString expandFileNameTokens(const QString& name, const QString& project,
    const QString& timeline, const QDateTime& when)
{
    auto safe = [](QString value) {
        static const QString kForbidden = QStringLiteral("/\\:*?\"<>|");
        for (QChar& c : value) {
            if (kForbidden.contains(c) || c < QLatin1Char(' '))
                c = QLatin1Char('-');
        }
        return value.trimmed();
    };
    QString out = name;
    out.replace(QLatin1String("%{Project}"), safe(project), Qt::CaseInsensitive);
    out.replace(QLatin1String("%{Timeline}"), safe(timeline), Qt::CaseInsensitive);
    out.replace(QLatin1String("%{Date}"), when.toString(QStringLiteral("yyyy-MM-dd")),
        Qt::CaseInsensitive);
    out.replace(
        QLatin1String("%{Time}"), when.toString(QStringLiteral("HH-mm")), Qt::CaseInsensitive);
    return out;
}

QString sequencePattern(const QString& path)
{
    if (path.contains(QLatin1Char('%'))) {
        return path;
    }
    const QFileInfo info(path);
    const QString suffix = info.suffix();
    QString base = suffix.isEmpty() ? path : path.left(path.size() - suffix.size() - 1);
    return base + QStringLiteral("_%05d")
        + (suffix.isEmpty() ? QString() : QLatin1Char('.') + suffix);
}

QString withContainerExtension(const QString& path, const QString& containerId)
{
    const ContainerInfo* info = findContainer(containerId);
    if (!info || path.isEmpty()) {
        return path;
    }
    const QFileInfo fi(path);
    const QString suffix = fi.suffix();
    if (suffix.compare(info->extension, Qt::CaseInsensitive) == 0) {
        return path;
    }
    // Only replace something that looks like an extension (no separators, short).
    const bool hasExtension
        = !suffix.isEmpty() && suffix.size() <= 5 && !fi.fileName().startsWith(QLatin1Char('.'));
    const QString base = hasExtension ? path.left(path.size() - suffix.size() - 1) : path;
    return base + QLatin1Char('.') + info->extension;
}

int AudioExportSettings::effectiveChannels(BusFormat format) const
{
    const AudioCodecInfo* info = findAudioCodec(codec);
    if (format == BusFormat::Mono)
        return channels == 2 ? 2 : 1; // Stereo on a mono timeline: the same signal twice
    const int n = busChannels(format);
    return channels == 0 && info && info->maxChannels >= n ? n : 2;
}

} // namespace kk
