// SPDX-License-Identifier: GPL-3.0-or-later
// VideoEncoder — encoder setup per codec/backend (pixel format, rate control, speed preset,
// colour tags) and frame conversion.
#include "export/VideoEncoder.h"

#include "export/ExportLog.h"
#include "export/HdrConvert.h"
#include "export/RgbToYuv.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QRegularExpression>
#include <QThread>
#include <atomic>
#include <QThreadPool>

extern "C" {
#include <libavfilter/buffersink.h>
#include <libavfilter/buffersrc.h>
#include <libavutil/mastering_display_metadata.h>
#include <libavutil/opt.h>
#include <libavutil/pixdesc.h>
}

#include <algorithm>
#include <cmath>

namespace kk::exporter {

namespace {

/// Fixed prores_ks quantiser per profile (hq when empty).
int proresFixedQuantiser(const QString& profile)
{
    if (profile == QLatin1String("proxy"))
        return 8;
    if (profile == QLatin1String("lt"))
        return 6;
    if (profile == QLatin1String("standard"))
        return 5;
    if (profile == QLatin1String("4444"))
        return 4;
    if (profile == QLatin1String("4444xq"))
        return 2;
    return 5; // hq
}

/// GOP length in seconds for long-GOP codecs (seekable deliverables, typical platform advice).
constexpr double kGopSeconds = 2.0;
/// Longest GOP of a resumable render (spec 338).
constexpr double kMaxCutGopSeconds = 5.0;
/// Bitrate mode: peak rate and VBV buffer relative to the average (constrained VBR).
constexpr double kMaxRateFactor = 1.5;
constexpr double kBufferFactor = 2.0;
/// VAAPI surface pool size (encoder references + lookahead).
constexpr int kVaapiPoolSize = 16;

/// QImage::Format_ARGB32(_Premultiplied) in memory: 0xAARRGGBB native-endian words, which is
/// exactly FFmpeg's AV_PIX_FMT_RGB32 (BGRA bytes on little endian).
constexpr AVPixelFormat kImageFormat = AV_PIX_FMT_RGB32;

/// swscale slice threads: half the cores (the encoder and compositor use the rest), 1..8.
int swsThreads()
{
    return std::clamp(QThread::idealThreadCount() / 2, 1, 8);
}

bool isYuvCodec(const QString& codec)
{
    return codec != QLatin1String("png") && codec != QLatin1String("tiff")
        && codec != QLatin1String("exr") && codec != QLatin1String("gif");
}

/// The pixel format the chosen x264 / x265 profile is made for ("high10" = 10-bit, ...), or
/// none when the profile takes the usual 8-bit 4:2:0.
AVPixelFormat profileFormat(const QString& profile)
{
    if (profile == QLatin1String("high10") || profile == QLatin1String("main10"))
        return AV_PIX_FMT_YUV420P10LE;
    if (profile == QLatin1String("high422"))
        return AV_PIX_FMT_YUV422P10LE;
    if (profile == QLatin1String("main422-10"))
        return AV_PIX_FMT_YUV422P10LE;
    if (profile == QLatin1String("main444-8") || profile == QLatin1String("high444"))
        return AV_PIX_FMT_YUV444P;
    if (profile == QLatin1String("main444-10"))
        return AV_PIX_FMT_YUV444P10LE;
    return AV_PIX_FMT_NONE;
}

/// Preferred software-side pixel formats for a codec, best first.
/// PQ or HLG output of a colour managed project.
bool managedHdr(const VideoEncoderConfig& c)
{
    return c.space && cm::isDisplayReferred(c.space->transfer);
}

/// The CICP tags of @p space.
void tagSpace(AVCodecContext* ctx, const cm::ColorSpace& space)
{
    ctx->color_primaries = space.gamut == cm::Gamut::Rec2020 ? AVCOL_PRI_BT2020
        : space.gamut == cm::Gamut::P3D65                    ? AVCOL_PRI_SMPTE432
                                                             : AVCOL_PRI_BT709;
    switch (space.transfer) {
    case cm::Transfer::Gamma22:
        ctx->color_trc = AVCOL_TRC_GAMMA22;
        break;
    case cm::Transfer::Srgb:
        ctx->color_trc = AVCOL_TRC_IEC61966_2_1;
        break;
    case cm::Transfer::Pq:
        ctx->color_trc = AVCOL_TRC_SMPTE2084;
        break;
    case cm::Transfer::Hlg:
        ctx->color_trc = AVCOL_TRC_ARIB_STD_B67;
        break;
    default: // gamma 2.4 is what players show for BT.709
        ctx->color_trc
            = space.gamut == cm::Gamut::Rec2020 ? AVCOL_TRC_BT2020_10 : AVCOL_TRC_BT709;
        break;
    }
}

std::vector<AVPixelFormat> preferredFormats(const VideoEncoderConfig& c)
{
    const QString& codec = c.settings.codec;
    // TODO(1.13 HDR): NVENC / VAAPI / QSV 10-bit (P010) for HDR renders; today ExportJob only
    // offers software encoders when the file is Rec.2020 / PQ / HLG.
    if (c.backend == EncoderBackend::Vaapi || c.backend == EncoderBackend::Qsv
        || c.backend == EncoderBackend::Amf || c.backend == EncoderBackend::Mf
        || c.backend == EncoderBackend::VideoToolbox) {
        return {AV_PIX_FMT_NV12};
    }
    if (c.settings.usesTuning()) {
        const AVPixelFormat wanted = profileFormat(c.settings.tuning.profile);
        // HDR stays 10-bit: an 8-bit profile is then refused by the encoder, with a message.
        if (wanted != AV_PIX_FMT_NONE && !c.settings.wideGamut() && !managedHdr(c))
            return {wanted};
    }
    if ((c.settings.wideGamut() || managedHdr(c)) && codecCarriesHdr(codec) && codec != QLatin1String("prores")) {
        return {AV_PIX_FMT_YUV420P10LE}; // Main 10 / AV1 10-bit (ProRes is 10-bit below)
    }
    if (codec == QLatin1String("prores")) {
        if (c.settings.profile.startsWith(QLatin1String("4444"))) {
            return c.alpha ? std::vector {AV_PIX_FMT_YUVA444P10LE}
                           : std::vector {AV_PIX_FMT_YUV444P10LE};
        }
        return {AV_PIX_FMT_YUV422P10LE};
    }
    if (codec == QLatin1String("dnxhr")) {
        return c.settings.profile == QLatin1String("hqx") ? std::vector {AV_PIX_FMT_YUV422P10LE}
                                                          : std::vector {AV_PIX_FMT_YUV422P};
    }
    if (codec == QLatin1String("ffv1")) {
        // 10-bit 4:2:2 keeps the grade's precision; the codec is lossless from there on.
        return {AV_PIX_FMT_YUV422P10LE, AV_PIX_FMT_YUV420P};
    }
    if (codec == QLatin1String("png") || codec == QLatin1String("tiff")) {
        return c.alpha ? std::vector {AV_PIX_FMT_RGBA} : std::vector {AV_PIX_FMT_RGB24};
    }
    if (codec == QLatin1String("exr")) {
        return c.alpha ? std::vector {AV_PIX_FMT_GBRAPF32LE} : std::vector {AV_PIX_FMT_GBRPF32LE};
    }
    if (codec == QLatin1String("gif")) {
        return {AV_PIX_FMT_PAL8};
    }
    if (codec == QLatin1String("mjpeg")) {
        // Full-range 4:2:0; old FFmpeg versions only take the deprecated "J" formats.
        return {AV_PIX_FMT_YUV420P, AV_PIX_FMT_YUVJ420P};
    }
    return {AV_PIX_FMT_YUV420P, AV_PIX_FMT_NV12};
}

AVPixelFormat choosePixelFormat(const AVCodec* codec, const VideoEncoderConfig& c)
{
    return pickPixelFormat(preferredFormats(c), supportedPixelFormats(codec), c.backend);
}

/// Speed presets per encoder family ("fast" / "medium" / "slow").
int speedIndex(const QString& speed)
{
    if (speed == QLatin1String("fast")) {
        return 0;
    }
    if (speed == QLatin1String("slow")) {
        return 2;
    }
    return 1;
}

void setOpt(AVDictionary** dict, const char* key, const QByteArray& value)
{
    av_dict_set(dict, key, value.constData(), 0);
}

void setOpt(AVDictionary** dict, const char* key, long long value)
{
    av_dict_set_int(dict, key, value, 0);
}

/// HDR10 static metadata (ST 2086 mastering display, CTA-861.3 content light) as coded side
/// data of the context; MediaWriter carries it to the stream (mp4 mdcv + clli boxes, Matroska
/// Colour element). The encoder-side copies are in x265HdrParams() / svtAv1HdrParams(), as
/// libx265.c / libsvtav1.c need them at init time.
void addHdr10SideData(AVCodecContext* ctx, const HdrMetadata& hdr)
{
    if (auto* m = av_mastering_display_metadata_alloc()) {
        // P3-D65 or BT.2020, same as x265MasterDisplay(); order is R, G, B.
        const bool rec2020 = hdr.primaries == MasterPrimaries::Rec2020;
        const double xy[3][2] = {{rec2020 ? 0.708 : 0.680, rec2020 ? 0.292 : 0.320},
            {rec2020 ? 0.170 : 0.265, rec2020 ? 0.797 : 0.690},
            {rec2020 ? 0.131 : 0.150, rec2020 ? 0.046 : 0.060}};
        for (int i = 0; i < 3; ++i) {
            m->display_primaries[i][0] = av_d2q(xy[i][0], 50000);
            m->display_primaries[i][1] = av_d2q(xy[i][1], 50000);
        }
        m->white_point[0] = av_d2q(0.3127, 50000);
        m->white_point[1] = av_d2q(0.3290, 50000);
        m->max_luminance = av_d2q(hdr.masterMaxNits, 10000);
        m->min_luminance = av_d2q(hdr.masterMinNits, 10000);
        m->has_primaries = 1;
        m->has_luminance = 1;
        if (!av_packet_side_data_add(&ctx->coded_side_data, &ctx->nb_coded_side_data,
                AV_PKT_DATA_MASTERING_DISPLAY_METADATA, m, sizeof(*m), 0)) {
            av_free(m);
        }
    }
    size_t size = 0;
    if (AVContentLightMetadata* l = av_content_light_metadata_alloc(&size)) {
        l->MaxCLL = unsigned(hdr.maxCll);
        l->MaxFALL = unsigned(hdr.maxFall);
        if (!av_packet_side_data_add(&ctx->coded_side_data, &ctx->nb_coded_side_data,
                AV_PKT_DATA_CONTENT_LIGHT_LEVEL, l, size, 0)) {
            av_free(l);
        }
    }
}

/// Encoder-specific options: speed preset, rate control, profile. The generic fields
/// (bit_rate, gop, colour) are set on the context directly.
void configureEncoder(AVCodecContext* ctx, AVDictionary** opts, const VideoEncoderConfig& c)
{
    const QString& name = c.encoderName;
    const VideoExportSettings& s = c.settings;
    const int speed = speedIndex(s.speed);
    const bool quality = s.rateControl == RateControl::Quality;
    const int64_t bitrate = int64_t(s.bitrateKbps) * 1000;
    if (quality) {
        ctx->bit_rate = 0; // the AVCodecContext default (200 kb/s) would cap CQ modes
    } else {
        ctx->bit_rate = bitrate;
        ctx->rc_max_rate = int64_t(double(bitrate) * kMaxRateFactor);
        ctx->rc_buffer_size = int(std::min<double>(double(bitrate) * kBufferFactor, INT32_MAX));
    }

    if (name == QLatin1String("libx264") || name == QLatin1String("libx265")) {
        static const char* x264[] = {"veryfast", "medium", "slow"};
        static const char* x265[] = {"veryfast", "fast", "medium"}; // x265 is ~4x slower
        setOpt(opts, "preset", name == QLatin1String("libx264") ? x264[speed] : x265[speed]);
        if (quality) {
            setOpt(opts, "crf", QByteArray::number(s.quality));
        }
        if (s.fastDecode && name == QLatin1String("libx264")) {
            setOpt(opts, "tune", QByteArray("fastdecode"));
        }
        if (name == QLatin1String("libx265")) {
            QByteArray params = "log-level=error";
            if (c.closedGop)
                params += ":open-gop=0"; // x265 defaults to open GOPs
            if (const QByteArray hdr = x265HdrParams(s); !hdr.isEmpty())
                params += ":" + hdr; // hdr10, master-display, max-cll, VUI colour tags
            setOpt(opts, "x265-params", params);
            ctx->codec_tag = MKTAG('h', 'v', 'c', '1'); // what Apple players require in MP4/MOV
        }
    } else if (name.endsWith(QLatin1String("_nvenc"))) {
        static const char* presets[] = {"p2", "p5", "p7"};
        setOpt(opts, "preset", presets[speed]);
        setOpt(opts, "tune", QByteArray("hq"));
        setOpt(opts, "rc", QByteArray("vbr"));
        if (quality) {
            setOpt(opts, "cq", QByteArray::number(std::max(1, s.quality)));
        }
        if (name.startsWith(QLatin1String("hevc"))) {
            ctx->codec_tag = MKTAG('h', 'v', 'c', '1');
        }
    } else if (name.endsWith(QLatin1String("_vaapi"))) {
        // rc_mode "auto": with a bitrate VBR; without, ICQ (Intel) or CQP using
        // global_quality as the quality/QP value (see vaapi_encode_init_rate_control()).
        if (quality) {
            ctx->global_quality = std::max(1, s.quality);
        }
        if (c.lowPower) {
            setOpt(opts, "low_power", 1);
        }
        if (s.fastDecode && name.startsWith(QLatin1String("h264"))) {
            setOpt(opts, "coder", QByteArray("cavlc"));
        }
        if (name.startsWith(QLatin1String("hevc"))) {
            ctx->codec_tag = MKTAG('h', 'v', 'c', '1');
        }
    } else if (name.endsWith(QLatin1String("_amf"))) {
        static const char* amfQuality[] = {"speed", "balanced", "quality"};
        setOpt(opts, "quality", amfQuality[speed]);
        if (name.startsWith(QLatin1String("hevc"))) {
            ctx->codec_tag = MKTAG('h', 'v', 'c', '1');
        }
    } else if (name.endsWith(QLatin1String("_mf"))) {
        setOpt(opts, "hw_encoding", 1); // fail the probe instead of using Microsoft's software encoder
        if (name.startsWith(QLatin1String("hevc"))) {
            ctx->codec_tag = MKTAG('h', 'v', 'c', '1');
        }
    } else if (name.endsWith(QLatin1String("_videotoolbox"))) {
        // allow_sw stays off, so a probe fails instead of using Apple's software encoder.
        // Constant quality exists on Apple silicon only; VideoToolbox counts 1..100, higher is
        // better, the render settings count like CRF. Intel Macs get a bit rate instead.
        if (quality) {
#ifdef Q_PROCESSOR_ARM
            ctx->flags |= AV_CODEC_FLAG_QSCALE;
            ctx->global_quality = FF_QP2LAMBDA * std::clamp(100 - s.quality * 9 / 5, 1, 100);
#else
            const double fps = ctx->framerate.den ? av_q2d(ctx->framerate) : 30.0;
            const double bitsPerPixel = 0.12 * std::pow(2.0, (23 - s.quality) / 6.0);
            ctx->bit_rate = int64_t(ctx->width * ctx->height * std::max(fps, 1.0) * bitsPerPixel);
#endif
        }
        if (name.startsWith(QLatin1String("hevc"))) {
            ctx->codec_tag = MKTAG('h', 'v', 'c', '1');
        }
    } else if (name.endsWith(QLatin1String("_qsv"))) {
        static const char* presets[] = {"veryfast", "medium", "veryslow"};
        setOpt(opts, "preset", presets[speed]);
        if (quality) {
            ctx->global_quality = std::max(1, s.quality);
        }
        if (name.startsWith(QLatin1String("hevc"))) {
            ctx->codec_tag = MKTAG('h', 'v', 'c', '1');
        }
    } else if (name == QLatin1String("libsvtav1")) {
        static const int presets[] = {10, 8, 6};
        setOpt(opts, "preset", presets[speed]);
        if (quality) {
            setOpt(opts, "crf", s.quality);
        }
        if (const QByteArray hdr = svtAv1HdrParams(s); !hdr.isEmpty())
            setOpt(opts, "svtav1-params", hdr); // CICP tags, mastering display, content light
        // SVT-AV1 prints its banner straight to stderr unless SVT_LOG says otherwise.
        if (qEnvironmentVariableIsEmpty("SVT_LOG")) {
            qputenv("SVT_LOG", "1");
        }
    } else if (name == QLatin1String("libaom-av1")) {
        static const int cpu[] = {8, 6, 4};
        setOpt(opts, "cpu-used", cpu[speed]);
        setOpt(opts, "row-mt", 1);
        if (quality) {
            setOpt(opts, "crf", s.quality);
        }
    } else if (name == QLatin1String("libvpx-vp9")) {
        static const int cpu[] = {6, 4, 2};
        setOpt(opts, "deadline", QByteArray("good"));
        setOpt(opts, "cpu-used", cpu[speed]);
        setOpt(opts, "row-mt", 1);
        if (quality) {
            setOpt(opts, "crf", s.quality);
        }
    } else if (name == QLatin1String("prores_ks")) {
        setOpt(opts, "profile", s.profile.isEmpty() ? QByteArray("hq") : s.profile.toLatin1());
        setOpt(opts, "vendor", QByteArray("apl0")); // what QuickTime/FCP expect
        ctx->bit_rate = 0;
        // prores_ks's default per-slice rate search is 6-8x slower than a fixed quantiser and
        // measured 4-5 dB worse at the same file size; qscale per profile keeps the size close
        // to the default. KINOKLIP_PRORES_RATE_CONTROL=1 brings the old search back.
        if (!qEnvironmentVariableIsSet("KINOKLIP_PRORES_RATE_CONTROL")) {
            ctx->flags |= AV_CODEC_FLAG_QSCALE;
            ctx->global_quality = proresFixedQuantiser(s.profile) * FF_QP2LAMBDA;
        }
    } else if (name == QLatin1String("dnxhd")) {
        setOpt(opts, "profile",
            QByteArray("dnxhr_") + (s.profile.isEmpty() ? QByteArray("hq") : s.profile.toLatin1()));
        ctx->bit_rate = 0;
    } else if (name == QLatin1String("ffv1")) {
        setOpt(opts, "level", 3); // multithreaded slices, per-slice CRC
        setOpt(opts, "coder", 1); // range coder
        setOpt(opts, "context", 1);
        setOpt(opts, "slicecrc", 1);
        setOpt(opts, "slices", 16);
        ctx->bit_rate = 0;
    } else if (name == QLatin1String("mjpeg")) {
        ctx->flags |= AV_CODEC_FLAG_QSCALE;
        ctx->global_quality = std::clamp(s.quality, 2, 31) * FF_QP2LAMBDA;
        ctx->bit_rate = 0;
    } else if (name == QLatin1String("tiff")) {
        setOpt(opts, "compression_algo", QByteArray("deflate"));
    } else if (name == QLatin1String("exr")) {
        setOpt(opts, "compression", QByteArray("zip16"));
        setOpt(opts, "format", QByteArray("half"));
    } else if (name == QLatin1String("png")) {
        // Default zlib level 9 is ~3x slower than 3 for a few % size; renders are big.
        ctx->compression_level = 3;
    }
}

/// One value of an "a=b:c=d" parameter string (av_get_token() takes backslash escapes).
QByteArray escapedParam(const QString& value)
{
    QByteArray out = value.toUtf8();
    out.replace('\\', "\\\\").replace(':', "\\:").replace('\'', "\\'");
    return out;
}

/// The advanced x264 / x265 settings on top of configureEncoder(). Same option names as
/// FFmpeg's libx264.c / libx265.c (and HandBrake's encavcodec / encx264, which pass the user's
/// "extra options" string to the encoder the same way).
void applyTuning(AVCodecContext* ctx, AVDictionary** opts, const VideoEncoderConfig& c)
{
    const bool x264 = c.encoderName == QLatin1String("libx264");
    if (!x264 && c.encoderName != QLatin1String("libx265"))
        return;
    const EncoderTuning& t = c.settings.tuning;
    QList<QByteArray> params;
    if (!t.preset.isEmpty())
        setOpt(opts, "preset", t.preset.toLatin1());
    if (!t.tune.isEmpty())
        setOpt(opts, "tune", t.tune.toLatin1());
    if (!t.profile.isEmpty())
        setOpt(opts, "profile", t.profile.toLatin1());
    if (!t.level.isEmpty()) {
        if (x264)
            setOpt(opts, "level", t.level.toLatin1());
        else
            params << "level-idc=" + escapedParam(t.level);
    }
    if (t.bFrames >= 0) {
        ctx->max_b_frames = t.bFrames;
        if (!x264)
            params << "bframes=" + QByteArray::number(t.bFrames);
    }
    if (t.refFrames > 0) {
        ctx->refs = t.refFrames;
        if (!x264)
            params << "ref=" + QByteArray::number(t.refFrames);
    }
    if (t.maxRateKbps > 0) {
        ctx->rc_max_rate = int64_t(t.maxRateKbps) * 1000;
        if (ctx->rc_buffer_size <= 0 || t.bufferKbits <= 0)
            ctx->rc_buffer_size = int(std::min<int64_t>(ctx->rc_max_rate * 2, INT32_MAX));
    }
    if (t.bufferKbits > 0)
        ctx->rc_buffer_size = int(std::min<int64_t>(int64_t(t.bufferKbits) * 1000, INT32_MAX));
    if (c.pass > 0) {
        params << "pass=" + QByteArray::number(c.pass);
        params << "stats=" + escapedParam(c.statsFile);
    }
    if (!t.extra.isEmpty() && encoderFileOption(t.extra).isEmpty())
        params << t.extra.toUtf8();
    if (params.isEmpty())
        return;
    const char* key = x264 ? "x264-params" : "x265-params";
    if (const AVDictionaryEntry* have = av_dict_get(*opts, key, nullptr, 0))
        params.prepend(QByteArray(have->value));
    setOpt(opts, key, params.join(':'));
}

/// The first thing the encoder objected to while opening, or empty. libx264.c / libx265.c only
/// warn about an unknown key or a bad value and render without it; here that stops the render.
QString tuningComplaint(const QStringList& messages)
{
    static const QRegularExpression rejected(
        QStringLiteral("Error parsing option|Unknown option|Invalid value|bad value|bad option|"
                       "x26[45] \\[error\\]|Error setting|Possible (tunes|presets|profiles)|"
                       "invalid (preset|tune|profile|level)|doesn't support|does not support"),
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression context(QStringLiteral(R"(^\[[^\]]*@ [^\]]*\] )"));
    for (QString line : messages) {
        if (line.contains(rejected))
            return line.remove(context);
    }
    return {};
}

} // namespace

QString checkEncoderTuning(const VideoExportSettings& video, QSize size, Rational fps)
{
    if (!video.usesTuning())
        return {};
    if (const QString file = encoderFileOption(video.tuning.extra); !file.isEmpty())
        return encoderFileOptionText(file);
    VideoEncoderConfig config;
    config.encoderName = video.codec == QLatin1String("h264") ? QStringLiteral("libx264")
                                                              : QStringLiteral("libx265");
    config.backend = EncoderBackend::Software;
    config.settings = video;
    config.size = size;
    config.fps = fps;
    VideoEncoder encoder;
    QString error;
    return encoder.open(config, &error) ? QString() : error;
}

VideoEncoder::VideoEncoder() = default;
VideoEncoder::~VideoEncoder() = default;

bool VideoEncoder::open(const VideoEncoderConfig& config, QString* error)
{
    initExportFfmpeg();
    m_config = config;
    auto fail = [&](const QString& message) {
        if (error) {
            *error = message;
        }
        m_ctx.reset();
        return false;
    };
    const AVCodec* codec = avcodec_find_encoder_by_name(config.encoderName.toLatin1().constData());
    if (!codec) {
        return fail(QStringLiteral("encoder %1 is not available in this FFmpeg build")
                        .arg(config.encoderName));
    }
    m_ctx.reset(avcodec_alloc_context3(codec));
    AVCodecContext* ctx = m_ctx.get();
    ctx->width = config.size.width();
    ctx->height = config.size.height();
    ctx->time_base = AVRational {config.fps.den, config.fps.num};
    ctx->framerate = AVRational {config.fps.num, config.fps.den};
    ctx->sample_aspect_ratio = AVRational {1, 1};
    ctx->gop_size = config.settings.keyframeInterval > 0
        ? config.settings.keyframeInterval
        : std::max(1, int(std::lround(config.fps.toDouble() * kGopSeconds)));
    if (config.closedGop) {
        ctx->gop_size = std::min(ctx->gop_size,
            std::max(1, int(std::lround(config.fps.toDouble() * kMaxCutGopSeconds))));
        ctx->flags |= AV_CODEC_FLAG_CLOSED_GOP;
    }
    if (!config.settings.frameReordering)
        ctx->max_b_frames = 0; // honoured by x264/x265/SVT-AV1/libvpx and the hw encoders
    ctx->thread_count = 0; // automatic (software encoders)

    m_swFormat = choosePixelFormat(codec, config);
    if (m_swFormat == AV_PIX_FMT_NONE) {
        return fail(QStringLiteral("encoder %1 supports none of the pixel formats Kinoklip uses")
                        .arg(config.encoderName));
    }
    ctx->pix_fmt = m_swFormat;

    // Colour tags: HD and UHD deliverables are BT.709 (the compositor's output is sRGB-ish
    // gamma-encoded RGB, which is what BT.709 players show); JPEG is full-range BT.601 by
    // convention; RGB codecs carry no matrix.
    const QString& codecId = config.settings.codec;
    const bool jpeg = codecId == QLatin1String("mjpeg");
    const bool hdrOut = config.settings.wideGamut() && codecCarriesHdr(codecId)
        && config.backend == EncoderBackend::Software;
    if (config.settings.wideGamut() && !hdrOut) {
        return fail(QStringLiteral("%1 cannot write Rec.2020 / PQ / HLG (needs a software "
                                   "H.265 or AV1 encoder)")
                        .arg(config.encoderName));
    }
    if (hdrOut) {
        // What FFmpeg's -color_primaries bt2020 -color_trc smpte2084|arib-std-b67 -colorspace
        // bt2020nc sets; the muxer copies them into the stream (mp4 colr box, mkv Colour).
        ctx->color_range = AVCOL_RANGE_MPEG;
        ctx->colorspace = AVCOL_SPC_BT2020_NCL;
        ctx->color_primaries = AVCOL_PRI_BT2020;
        HdrTransfer transfer = HdrTransfer::Sdr;
        switch (config.settings.gamma) {
        case GammaTag::Pq:
            ctx->color_trc = AVCOL_TRC_SMPTE2084;
            transfer = HdrTransfer::Pq;
            break;
        case GammaTag::Hlg:
            ctx->color_trc = AVCOL_TRC_ARIB_STD_B67;
            transfer = HdrTransfer::Hlg;
            break;
        case GammaTag::Rec709:
            ctx->color_trc = AVCOL_TRC_BT2020_10;
            break;
        }
        if (config.settings.gamma == GammaTag::Pq)
            addHdr10SideData(ctx, config.settings.hdr);
        m_hdr = std::make_unique<SdrToHdr>(transfer, true);
        m_rgb48.resize(size_t(ctx->width) * size_t(ctx->height) * 3);
    } else if (isYuvCodec(codecId)) {
        ctx->color_range = jpeg ? AVCOL_RANGE_JPEG : AVCOL_RANGE_MPEG;
        ctx->colorspace = jpeg ? AVCOL_SPC_BT470BG : AVCOL_SPC_BT709;
        ctx->color_primaries = AVCOL_PRI_BT709;
        ctx->color_trc = jpeg ? AVCOL_TRC_IEC61966_2_1 : AVCOL_TRC_BT709;
    } else {
        ctx->color_range = AVCOL_RANGE_JPEG;
        ctx->colorspace = AVCOL_SPC_RGB;
        ctx->color_primaries = AVCOL_PRI_BT709;
        ctx->color_trc
            = codecId == QLatin1String("exr") ? AVCOL_TRC_LINEAR : AVCOL_TRC_IEC61966_2_1;
    }

    // Colour managed: the tags of the output color space; the YUV matrix follows the
    // primaries (BT.2020 non-constant luminance), JPEG keeps BT.601.
    const bool matrix2020
        = config.space && config.space->gamut == cm::Gamut::Rec2020 && !jpeg;
    if (config.space) {
        tagSpace(ctx, *config.space);
        if (matrix2020 && isYuvCodec(codecId))
            ctx->colorspace = AVCOL_SPC_BT2020_NCL;
    }

    if (config.backend == EncoderBackend::Vaapi) {
        if (!config.hwDevice) {
            return fail(QStringLiteral("no VAAPI device"));
        }
        m_hwFrames.reset(av_hwframe_ctx_alloc(config.hwDevice));
        if (!m_hwFrames) {
            return fail(QStringLiteral("cannot create VAAPI frames context"));
        }
        auto* frames = reinterpret_cast<AVHWFramesContext*>(m_hwFrames->data);
        frames->format = AV_PIX_FMT_VAAPI;
        frames->sw_format = m_swFormat; // NV12, or P010 for 10-bit (pickPixelFormat)
        frames->width = ctx->width;
        frames->height = ctx->height;
        frames->initial_pool_size = kVaapiPoolSize;
        if (int err = av_hwframe_ctx_init(m_hwFrames.get()); err < 0) {
            return fail(QStringLiteral("VAAPI surfaces %1x%2: %3")
                            .arg(ctx->width)
                            .arg(ctx->height)
                            .arg(avError(err)));
        }
        ctx->pix_fmt = AV_PIX_FMT_VAAPI;
        ctx->hw_frames_ctx = av_buffer_ref(m_hwFrames.get());
    }

    AVDictionary* opts = nullptr;
    configureEncoder(ctx, &opts, config);
    const bool tuned = config.settings.usesTuning();
    std::unique_ptr<FfmpegQuiet> log;
    if (tuned) {
        applyTuning(ctx, &opts, config);
        log = std::make_unique<FfmpegQuiet>();
    }
    if (config.globalHeader) {
        ctx->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
    }
    const int err = avcodec_open2(ctx, codec, &opts);
    av_dict_free(&opts);
    if (tuned) {
        QString complaint = tuningComplaint(log->messages());
        if (complaint.isEmpty() && err < 0)
            complaint = log->firstError().isEmpty() ? avError(err) : log->firstError();
        log.reset();
        if (!complaint.isEmpty()) {
            return fail(QCoreApplication::translate("kk::exporter::VideoEncoder",
                "The encoder does not accept the advanced settings: %1")
                            .arg(complaint));
        }
    }
    if (err < 0) {
        return fail(QStringLiteral("cannot open %1 at %2x%3: %4")
                        .arg(config.encoderName)
                        .arg(ctx->width)
                        .arg(ctx->height)
                        .arg(avError(err)));
    }

    m_packet.reset(av_packet_alloc());
    if (codecId == QLatin1String("gif")) {
        m_filtered.reset(av_frame_alloc());
        return openGifGraph(error) || fail(error ? *error : QString());
    }

    m_frame.reset(av_frame_alloc());
    m_frame->format = m_swFormat;
    m_frame->width = ctx->width;
    m_frame->height = ctx->height;
    if (av_frame_get_buffer(m_frame.get(), 0) < 0) {
        return fail(QStringLiteral("out of memory"));
    }
    if (config.backend == EncoderBackend::Vaapi) {
        m_hwFrame.reset(av_frame_alloc());
    }

    if (codecId == QLatin1String("exr")) {
        // sRGB decoding curve (IEC 61966-2-1): EXR stores linear light.
        m_srgbToLinear.resize(256);
        for (int i = 0; i < 256; ++i) {
            const double v = i / 255.0;
            m_srgbToLinear[size_t(i)]
                = float(v <= 0.04045 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4));
            // Colour managed: the output space's curve, 1.0 = its white.
            if (config.space) {
                const float white = cm::isDisplayReferred(config.space->transfer) ? 2.03f : 1.f;
                m_srgbToLinear[size_t(i)]
                    = cm::decode(config.space->transfer, float(v)) / white;
            }
        }
        return true;
    }

    m_fastYuv = !hdrOut && !matrix2020 && (m_swFormat == AV_PIX_FMT_YUV420P || m_swFormat == AV_PIX_FMT_NV12) && !jpeg
        && !config.alpha && ctx->width % 2 == 0 && ctx->height % 2 == 0;
    if (m_fastYuv) {
        m_pool = std::make_unique<QThreadPool>();
        m_pool->setMaxThreadCount(swsThreads());
        return true;
    }

    if (!hdrOut && !matrix2020 && openBands(ctx, jpeg)) {
        return true;
    }

    SwsContext* sws = sws_alloc_context();
    av_opt_set_int(sws, "srcw", ctx->width, 0);
    av_opt_set_int(sws, "srch", ctx->height, 0);
    av_opt_set_int(sws, "src_format", hdrOut ? AV_PIX_FMT_RGB48LE : kImageFormat, 0);
    av_opt_set_int(sws, "dstw", ctx->width, 0);
    av_opt_set_int(sws, "dsth", ctx->height, 0);
    av_opt_set_int(sws, "dst_format", m_swFormat, 0);
    // Same size: the filter only matters for chroma subsampling; bilinear averages the 2x2
    // chroma block (point sampling would alias). ACCURATE_RND avoids a +-1 bias in YUV.
    av_opt_set_int(sws, "sws_flags", SWS_BILINEAR | SWS_ACCURATE_RND, 0);
    av_opt_set_int(sws, "threads", swsThreads(), 0);
    if (sws_init_context(sws, nullptr, nullptr) < 0) {
        sws_freeContext(sws);
        return fail(QStringLiteral("swscale cannot convert to %1")
                        .arg(QString::fromLatin1(av_get_pix_fmt_name(m_swFormat))));
    }
    m_sws.reset(sws);
    if (isYuvCodec(codecId)) {
        const int* srcMatrix = sws_getCoefficients(SWS_CS_DEFAULT);
        const int* dstMatrix = sws_getCoefficients(
            hdrOut || matrix2020 ? SWS_CS_BT2020 : jpeg ? SWS_CS_ITU601 : SWS_CS_ITU709);
        // brightness 0, contrast 1.0, saturation 1.0 in 16.16 fixed point
        sws_setColorspaceDetails(sws, srcMatrix, 1, dstMatrix, jpeg ? 1 : 0, 0, 1 << 16, 1 << 16);
    }
    return true;
}

bool VideoEncoder::openGifGraph(QString* error)
{
    // buffer (RGB32) → split → palettegen (one palette for the whole clip, from every frame)
    //                       └→ paletteuse (waits for the palette, then dithers each frame)
    // palettegen only emits at EOF, so split buffers all frames: keep GIFs short and small.
    AVCodecContext* ctx = m_ctx.get();
    m_graph.reset(avfilter_graph_alloc());
    const QByteArray args
        = QStringLiteral("video_size=%1x%2:pix_fmt=%3:time_base=%4/%5:pixel_aspect=1/1")
              .arg(ctx->width)
              .arg(ctx->height)
              .arg(QString::fromLatin1(av_get_pix_fmt_name(kImageFormat)))
              .arg(ctx->time_base.num)
              .arg(ctx->time_base.den)
              .toLatin1();
    int err = avfilter_graph_create_filter(&m_bufferSrc, avfilter_get_by_name("buffer"), "in",
        args.constData(), nullptr, m_graph.get());
    if (err >= 0) {
        err = avfilter_graph_create_filter(&m_bufferSink, avfilter_get_by_name("buffersink"), "out",
            nullptr, nullptr, m_graph.get());
    }
    if (err < 0) {
        if (error) {
            *error = QStringLiteral("GIF filter graph: %1").arg(avError(err));
        }
        return false;
    }
    AVFilterInOut* outputs = avfilter_inout_alloc();
    AVFilterInOut* inputs = avfilter_inout_alloc();
    outputs->name = av_strdup("in");
    outputs->filter_ctx = m_bufferSrc;
    inputs->name = av_strdup("out");
    inputs->filter_ctx = m_bufferSink;
    const char* chain = "split[a][b];[a]palettegen=stats_mode=full[p];"
                        "[b][p]paletteuse=dither=sierra2_4a";
    err = avfilter_graph_parse_ptr(m_graph.get(), chain, &inputs, &outputs, nullptr);
    avfilter_inout_free(&inputs);
    avfilter_inout_free(&outputs);
    if (err >= 0) {
        err = avfilter_graph_config(m_graph.get(), nullptr);
    }
    if (err < 0) {
        if (error) {
            *error = QStringLiteral("GIF filter graph: %1").arg(avError(err));
        }
        return false;
    }
    return true;
}

bool VideoEncoder::convert(const QImage& input)
{
    // Alpha outputs need straight alpha (the compositor delivers premultiplied); opaque
    // outputs drop alpha, and premultiplied-over-black is exactly the RGB channels.
    const QImage* source = &input;
    if (m_config.alpha) {
        m_straight = input.convertToFormat(QImage::Format_ARGB32);
        source = &m_straight;
    }
    if (!prepareFrame()) {
        return false;
    }
    if (!m_srgbToLinear.empty()) {
        convertExr(*source);
        return true;
    }
    if (m_fastYuv) {
        // Bands of an even number of rows; band 0 runs here, the rest on the pool.
        AVFrame* f = m_frame.get();
        Yuv420Planes planes {f->data[0], f->linesize[0], f->data[1], f->linesize[1], f->data[2],
            f->linesize[2], m_swFormat == AV_PIX_FMT_NV12};
        const uint8_t* bits = source->constBits();
        const int stride = int(source->bytesPerLine());
        const int width = f->width;
        const int height = f->height;
        const int bands = m_pool->maxThreadCount() + 1;
        const int bandRows = ((height / bands) + 1) & ~1;
        for (int b = 1; b < bands; ++b) {
            const int begin = std::min(height, b * bandRows);
            const int end = b + 1 == bands ? height : std::min(height, (b + 1) * bandRows);
            if (begin < end) {
                m_pool->start([=] { rgb32ToYuv420(bits, stride, width, begin, end, planes); });
            }
        }
        rgb32ToYuv420(bits, stride, width, 0, std::min(height, bandRows), planes);
        m_pool->waitForDone();
        return true;
    }
    if (m_hdr) {
        // SDR picture into the PQ / HLG container: 8-bit sRGB-ish RGB -> 16-bit RGB in the
        // output primaries and transfer; swscale then makes BT.2020 10-bit YUV of it.
        // TODO(1.13 HDR): with the half-float render path feed linear scene-referred pixels
        // here (HDR footage stays HDR instead of being squeezed to 203 nits white); the
        // conversion below becomes "linear float -> output transfer" only.
        const int w = source->width();
        for (int y = 0; y < source->height(); ++y) {
            m_hdr->convertRow(reinterpret_cast<const QRgb*>(source->constScanLine(y)),
                m_rgb48.data() + size_t(y) * size_t(w) * 3, w);
        }
        AVFrame rgb {};
        rgb.format = AV_PIX_FMT_RGB48LE;
        rgb.width = w;
        rgb.height = source->height();
        rgb.data[0] = reinterpret_cast<uint8_t*>(m_rgb48.data());
        rgb.linesize[0] = w * 6;
        return sws_scale_frame(m_sws.get(), m_frame.get(), &rgb) >= 0;
    }
    if (m_bandsOn) {
        return convertBands(source->constBits(), int(source->bytesPerLine()));
    }
    // Wrap the QImage memory in an AVFrame without copying.
    AVFrame src {};
    src.format = kImageFormat;
    src.width = source->width();
    src.height = source->height();
    src.data[0] = const_cast<uint8_t*>(source->constBits());
    src.linesize[0] = int(source->bytesPerLine());
    return sws_scale_frame(m_sws.get(), m_frame.get(), &src) >= 0;
}

bool VideoEncoder::prepareFrame()
{
    // The encoder may still hold the previous frame (frame threads, lookahead). Writing into it
    // would need av_frame_make_writable(), which allocates a new buffer and copies the old
    // picture (about 3 ms per 1080p frame) although every pixel is overwritten anyway: use a
    // recycled frame that the encoder has let go, or allocate one.
    if (av_frame_is_writable(m_frame.get())) {
        return true;
    }
    for (FramePtr& spare : m_spares) {
        if (av_frame_is_writable(spare.get())) {
            std::swap(spare, m_frame);
            return true;
        }
    }
    FramePtr fresh(av_frame_alloc());
    fresh->format = m_frame->format;
    fresh->width = m_frame->width;
    fresh->height = m_frame->height;
    if (av_frame_get_buffer(fresh.get(), 0) < 0) {
        return false;
    }
    m_spares.push_back(std::move(m_frame));
    m_frame = std::move(fresh);
    return true;
}

bool VideoEncoder::openBands(const AVCodecContext* ctx, bool jpeg)
{
    // Planar 4:2:2 from the sRGB-ish compositor output (BT.709, limited range): the dedicated
    // converter replaces swscale, whose C-only RGB32 -> YUV path is ~5x slower; it runs in
    // bands on a thread pool like the 4:2:0 fast path.
    const bool bandable = m_swFormat == AV_PIX_FMT_YUV422P || m_swFormat == AV_PIX_FMT_YUV422P10LE;
    if (!bandable || jpeg || ctx->width % 2 != 0 || ctx->height < 64) {
        return false;
    }
    m_pool = std::make_unique<QThreadPool>();
    m_pool->setMaxThreadCount(swsThreads());
    m_bandsOn = true;
    return true;
}

bool VideoEncoder::convertBands(const uint8_t* bits, int stride)
{
    AVFrame* f = m_frame.get();
    Yuv422Planes planes {f->data[0], f->linesize[0], f->data[1], f->linesize[1], f->data[2],
        f->linesize[2], m_swFormat == AV_PIX_FMT_YUV422P10LE ? 10 : 8};
    const int width = f->width;
    const int height = f->height;
    const int bands = m_pool->maxThreadCount() + 1;
    const int bandRows = (height + bands - 1) / bands;
    for (int b = 1; b < bands; ++b) {
        const int begin = std::min(height, b * bandRows);
        const int end = std::min(height, (b + 1) * bandRows);
        if (begin < end)
            m_pool->start([=] { rgb32ToYuv422(bits, stride, width, begin, end, planes); });
    }
    rgb32ToYuv422(bits, stride, width, 0, std::min(height, bandRows), planes);
    m_pool->waitForDone();
    return true;
}

void VideoEncoder::convertExr(const QImage& image)
{
    // GBR(A) planar float, linear light; EXR convention is premultiplied alpha, so linearise
    // the straight colour and multiply by alpha again. Opaque pixels skip the division.
    const float* lut = m_srgbToLinear.data();
    const bool alpha = m_config.alpha;
    AVFrame* f = m_frame.get();
    for (int y = 0; y < image.height(); ++y) {
        const auto* in = reinterpret_cast<const QRgb*>(image.constScanLine(y));
        auto* g = reinterpret_cast<float*>(f->data[0] + y * f->linesize[0]);
        auto* b = reinterpret_cast<float*>(f->data[1] + y * f->linesize[1]);
        auto* r = reinterpret_cast<float*>(f->data[2] + y * f->linesize[2]);
        float* a = alpha ? reinterpret_cast<float*>(f->data[3] + y * f->linesize[3]) : nullptr;
        for (int x = 0; x < image.width(); ++x) {
            const QRgb px = in[x];
            if (alpha) {
                const float av = float(qAlpha(px)) * (1.0f / 255.0f);
                r[x] = lut[qRed(px)] * av;
                g[x] = lut[qGreen(px)] * av;
                b[x] = lut[qBlue(px)] * av;
                a[x] = av;
            } else {
                r[x] = lut[qRed(px)];
                g[x] = lut[qGreen(px)];
                b[x] = lut[qBlue(px)];
            }
        }
    }
}

bool VideoEncoder::encode(const QImage& image, int64_t pts, const PacketSink& sink, QString* error)
{
    if (!m_ctx) {
        return false;
    }
    if (image.size() != QSize(m_ctx->width, m_ctx->height)) {
        if (error) {
            *error = QStringLiteral("frame size %1x%2 does not match the encoder")
                         .arg(image.width())
                         .arg(image.height());
        }
        return false;
    }
    if (m_graph) {
        const QImage straight = image.format() == QImage::Format_ARGB32_Premultiplied
            ? image.convertToFormat(QImage::Format_ARGB32)
            : image;
        AVFrame src {};
        src.format = kImageFormat;
        src.width = straight.width();
        src.height = straight.height();
        src.data[0] = const_cast<uint8_t*>(straight.constBits());
        src.linesize[0] = int(straight.bytesPerLine());
        src.pts = pts;
        // Not refcounted → buffersrc copies the pixels, so `straight` may go away.
        if (int err = av_buffersrc_write_frame(m_bufferSrc, &src); err < 0) {
            if (error) {
                *error = QStringLiteral("GIF filter: %1").arg(avError(err));
            }
            return false;
        }
        return drainGif(sink, error);
    }

    QElapsedTimer timer;
    timer.start();
    if (!convert(image)) {
        if (error) {
            *error = QStringLiteral("pixel conversion failed");
        }
        return false;
    }
    m_convertMs += double(timer.nsecsElapsed()) / 1e6;
    return submit(m_frame.get(), pts, sink, error);
}

YuvFormat VideoEncoder::gpuYuvFormat() const
{
    if (!m_ctx || m_config.alpha || m_graph || !m_srgbToLinear.empty() || m_hdr)
        return YuvFormat::None;
    if (m_fastYuv)
        return m_swFormat == AV_PIX_FMT_NV12 ? YuvFormat::Nv12 : YuvFormat::Yuv420P8;
    if (m_bandsOn)
        return m_swFormat == AV_PIX_FMT_YUV422P10LE ? YuvFormat::Yuv422P10 : YuvFormat::Yuv422P8;
    return YuvFormat::None;
}

bool VideoEncoder::encodeYuv(
    const YuvPicture& picture, int64_t pts, const PacketSink& sink, QString* error)
{
    if (!m_ctx || picture.format != gpuYuvFormat() || picture.width != m_ctx->width
        || picture.height != m_ctx->height || !picture.data) {
        if (error)
            *error = QStringLiteral("the converted picture does not match the encoder");
        return false;
    }
    // Wrap the readback buffer: no copy; the AVBufferRef holds the shared_ptr that recycles it.
    FramePtr frame(av_frame_alloc());
    frame->format = m_swFormat;
    frame->width = picture.width;
    frame->height = picture.height;
    const uint8_t* base = picture.data.get();
    const bool nv12 = picture.format == YuvFormat::Nv12;
    for (int i = 0; i < (nv12 ? 2 : 3); ++i) {
        frame->data[i] = const_cast<uint8_t*>(base + picture.offset[i]);
        frame->linesize[i] = picture.stride[i];
    }
    auto* keep = new std::shared_ptr<const uint8_t>(picture.data);
    // The buffer ends after the last chroma row (4:2:0 has half as many rows as 4:2:2).
    const bool fullChromaRows
        = picture.format == YuvFormat::Yuv422P8 || picture.format == YuvFormat::Yuv422P10;
    const qsizetype size = picture.offset[1]
        + qsizetype(picture.stride[1]) * (fullChromaRows ? picture.height : picture.height / 2);
    frame->buf[0] = av_buffer_create(
        const_cast<uint8_t*>(base), size_t(size),
        [](void* opaque, uint8_t*) { delete static_cast<std::shared_ptr<const uint8_t>*>(opaque); },
        keep, AV_BUFFER_FLAG_READONLY);
    if (!frame->buf[0]) {
        delete keep;
        return false;
    }
    m_yuvFrame = std::move(frame);
    return submit(m_yuvFrame.get(), pts, sink, error);
}

bool VideoEncoder::submit(AVFrame* frame, int64_t pts, const PacketSink& sink, QString* error)
{
    frame->pts = pts;
    // ProRes writes the frame's tags into its own header.
    if (m_config.space) {
        frame->color_primaries = m_ctx->color_primaries;
        frame->color_trc = m_ctx->color_trc;
        frame->colorspace = m_ctx->colorspace;
        frame->color_range = m_ctx->color_range;
    }
    AVFrame* toSend = frame;
    if (m_hwFrame) {
        av_frame_unref(m_hwFrame.get());
        int err = av_hwframe_get_buffer(m_hwFrames.get(), m_hwFrame.get(), 0);
        if (err >= 0) {
            err = av_hwframe_transfer_data(m_hwFrame.get(), frame, 0);
        }
        if (err < 0) {
            if (error) {
                *error = QStringLiteral("upload to VAAPI surface: %1").arg(avError(err));
            }
            return false;
        }
        m_hwFrame->pts = pts;
        toSend = m_hwFrame.get();
        if (m_config.space) {
            toSend->color_primaries = frame->color_primaries;
            toSend->color_trc = frame->color_trc;
            toSend->colorspace = frame->colorspace;
            toSend->color_range = frame->color_range;
        }
    }
    return sendFrame(toSend, sink, error);
}

bool VideoEncoder::sendFrame(AVFrame* frame, const PacketSink& sink, QString* error)
{
    QElapsedTimer timer;
    timer.start();
    int err = avcodec_send_frame(m_ctx.get(), frame);
    if (err < 0 && err != AVERROR_EOF) {
        if (error) {
            *error = QStringLiteral("%1: %2").arg(m_config.encoderName, avError(err));
        }
        return false;
    }
    while (true) {
        err = avcodec_receive_packet(m_ctx.get(), m_packet.get());
        if (err == AVERROR(EAGAIN) || err == AVERROR_EOF) {
            break;
        }
        if (err < 0) {
            if (error) {
                *error = QStringLiteral("%1: %2").arg(m_config.encoderName, avError(err));
            }
            return false;
        }
        m_encodeMs += double(timer.nsecsElapsed()) / 1e6;
        const bool ok = sink(m_packet.get());
        av_packet_unref(m_packet.get());
        if (!ok) {
            if (error && error->isEmpty()) {
                *error = QStringLiteral("writing a video packet failed");
            }
            return false;
        }
        timer.restart();
    }
    m_encodeMs += double(timer.nsecsElapsed()) / 1e6;
    return true;
}

bool VideoEncoder::drainGif(const PacketSink& sink, QString* error)
{
    while (true) {
        const int err = av_buffersink_get_frame(m_bufferSink, m_filtered.get());
        if (err == AVERROR(EAGAIN) || err == AVERROR_EOF) {
            return true;
        }
        if (err < 0) {
            if (error) {
                *error = QStringLiteral("GIF filter: %1").arg(avError(err));
            }
            return false;
        }
        const bool ok = sendFrame(m_filtered.get(), sink, error);
        av_frame_unref(m_filtered.get());
        if (!ok) {
            return false;
        }
    }
}

bool VideoEncoder::flush(const PacketSink& sink, QString* error)
{
    if (!m_ctx) {
        return false;
    }
    if (m_graph) {
        if (int err = av_buffersrc_write_frame(m_bufferSrc, nullptr); err < 0) { // EOF
            if (error) {
                *error = QStringLiteral("GIF filter: %1").arg(avError(err));
            }
            return false;
        }
        if (!drainGif(sink, error)) {
            return false;
        }
    }
    return sendFrame(nullptr, sink, error);
}

} // namespace kk::exporter
