// SPDX-License-Identifier: GPL-3.0-or-later
// VideoDecoder — opening files (software or hardware decoding, with fall-back), turning the
// current frame into a VideoFrame/QImage, and the public API. Seeking: VideoDecoderSeek.cpp.
#include "media/HdrToSdr.h"
#include "media/VideoDecoder.h"

#include "media/RawDevelop.h"

#include "core/SessionLog.h"
#include "media/MediaLog.h"
#include "media/VideoDecoderImpl.h"

#include <QFileInfo>
#include <QSet>
#include <QThread>
#include <QTransform>

#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>
#include <utility>
#include <vector>

namespace kk::media {

using namespace detail;

int autoSoftwareThreads(int width, int height, int cores)
{
    // KINOKLIP_SW_THREADS=<n>: exact number (diagnostics, e.g. when a report says the CPU is
    // half idle during playback).
    if (const int forced = qEnvironmentVariableIntValue("KINOKLIP_SW_THREADS"); forced > 0) {
        return forced;
    }
    cores = std::max(1, cores);
    // Up to 1080p: 4 threads leave the rest of a 4-core/8-thread laptop to compositing, audio
    // and the UI. Above that a 4K frame costs four times as much and 4 threads cap the decoder
    // at about half of a 8-core machine (4K60 HEVC played at 25 fps); it may use 3/4 of the
    // cores, 8 at most.
    constexpr int64_t kFullHdPixels = int64_t(1920) * 1088;
    if (int64_t(width) * height <= kFullHdPixels) {
        return std::min(4, cores);
    }
    return std::clamp(cores * 3 / 4, std::min(4, cores), 8);
}

namespace {

/// Hardware decoders do the work on the GPU; extra CPU threads only add latency.
constexpr int kHardwareDecodeThreads = 1;

/// Used to synthesise timestamps when a file has none.
constexpr AVRational kFallbackFrameRate {25, 1};

void setError(QString* error, const QString& message)
{
    if (error) {
        *error = message;
    }
}

/// True the first time `key` is seen in this process: decoders are opened many times per file
/// (render pool, thumbnails, export), the log should say things once per file.
bool firstTime(const QString& key)
{
    static std::mutex mutex;
    static QSet<QString> seen;
    const std::lock_guard lock(mutex);
    if (seen.contains(key)) {
        return false;
    }
    seen.insert(key);
    return true;
}

} // namespace

VideoDecoder::Impl::~Impl()
{
    stopAhead(); // the helper thread uses its own decoder only, but it must not outlive this one
    freeCodec();
    sws_freeContext(checkpointScaler);
}

void VideoDecoder::Impl::freeCodec()
{
    // Frames first (they return surfaces to the pool), then the codec (which destroys the VA
    // context and, with the last reference, the surface pool) - all under the device lock.
    const auto lock = lockHw();
    releaseAll();
    spareFrames.clear();
    if (scratch) {
        av_frame_unref(scratch.get());
    }
    codec.reset();
}

// ---- Opening --------------------------------------------------------------------------------

bool VideoDecoder::Impl::openStill(const QString& path, const ImageHeader& header, QString* error)
{
    // Shared process-wide cache: re-opening the same still (every clip of a slideshow, every
    // render worker) costs a hash lookup instead of a decode.
    const LoadedImage loaded = ImageLoader::loadCached(path);
    if (loaded.image.isNull()) {
        setError(error, loaded.error);
        return false;
    }
    info = stillInfo(path, header);
    if (!isRawPath(path)) { // camera RAW: the header's size, however large it was decoded
        info.width = info.displayWidth = loaded.image.width();
        info.height = info.displayHeight = loaded.image.height();
    }
    info.hasAlpha = loaded.hasAlpha;
    pictureMapping = isDevelopedRaw(path) ? int(HdrMapping::CameraRaw) : 0;
    still = loaded.image;
    stillExtended = loaded.extended;
    isStill = true;
    return true;
}

bool VideoDecoder::Impl::openFrameList(
    const QString& path, MediaRoute route, const ImageHeader& header, QString* error)
{
    auto list = std::make_unique<ImageFrameList>();
    const bool ok = route == MediaRoute::Sequence ? list->openSequence(path, error)
                                                  : list->openAnimation(path, header, error);
    if (!ok) {
        return false;
    }
    info = list->info();
    frameList = std::move(list);
    pictureMapping = isDevelopedRaw(path) ? int(HdrMapping::CameraRaw) : 0;
    // Decode frame 0 now, like openVideo(): validates the source and fixes the real size.
    if (!frameListPosition(0)) {
        setError(error, QStringLiteral("Cannot decode the first frame"));
        frameList.reset();
        return false;
    }
    // A camera RAW sequence played at half size keeps its full size: the renderer scales.
    if (!isRawPath(path)) {
        info.width = info.displayWidth = frameListImage.width();
        info.height = info.displayHeight = frameListImage.height();
    }
    return true;
}

bool VideoDecoder::Impl::frameListPosition(int64_t timeUs)
{
    const int index = frameList->indexAt(timeUs);
    if (index == frameListIndex) {
        return true;
    }
    QImage image = frameList->frame(index);
    if (image.isNull()) {
        return false;
    }
    if (image.cacheKey() != frameListImage.cacheKey()) {
        // A new picture (not a held frame in a sequence gap): the scaled copy is stale.
        frameListScaled = QImage();
    }
    frameListVideo.reset(); // re-wrapped on demand (no pixel copy) with this frame's pts
    frameListImage = std::move(image);
    frameListIndex = index;
    return true;
}

QImage VideoDecoder::Impl::scaledCopy(
    const QImage& image, QSize maxSize, QImage& scaled, QSize& scaledFor)
{
    const QSize out = fitSize(image.size(), maxSize);
    if (out == image.size()) {
        return image;
    }
    if (scaled.isNull() || scaledFor != maxSize) {
        scaled = image.scaled(out, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
        scaledFor = maxSize;
    }
    return scaled;
}

bool VideoDecoder::Impl::openCodec(HwAccelMode requested, QString* error)
{
    freeCodec();
    activeHw = HwAccelMode::Off;
    hwLock = nullptr;
    hwState = {};
    hwFailed = false;
    hwFailReason.clear();
    hwPacketErrors = 0;
    hwUnavailable.clear();
    softSeekAllowed = softSeekPending = false;
    const AVCodec* decoder = avcodec_find_decoder(stream->codecpar->codec_id);
    for (const HwAccelMode mode : hwCandidates(requested, exportDecode)) {
        const AVPixelFormat hwFormat = hwPixelFormat(decoder, mode);
        if (hwFormat == AV_PIX_FMT_NONE) {
            continue; // FFmpeg has no hwaccel for this codec on this backend (ProRes, PNG...)
        }
        AVBufferRef* device = HwDeviceManager::instance().acquire(mode);
        if (!device) {
            const HwDeviceInfo unavailable = HwDeviceManager::instance().info(mode);
            hwUnavailable += (hwUnavailable.isEmpty() ? QString() : QStringLiteral("; "))
                + unavailable.name + QStringLiteral(" unavailable: ")
                + (unavailable.available ? QStringLiteral("disabled for this session after "
                                                          "repeated failures")
                                         : unavailable.error);
            continue;
        }
        hwState.hwFormat = hwFormat;
        hwState.rejected = false;
        // Zero-copy frames stay referenced by the compositor (the frame on screen) and by the
        // cut look-ahead (3 frames) while the decoder moves on: 6 more surfaces (4K NV12:
        // 12 MB each, shared memory).
        constexpr int kZeroCopyExtraFrames = 10;
        hwState.extraFrames = zeroCopy && mode == HwAccelMode::Vaapi ? kZeroCopyExtraFrames : 4;
        hwLock = HwDeviceManager::instance().callLock(mode);
        {
            const auto lock = lockHw();
            codec = openDecoder(stream, kHardwareDecodeThreads, nullptr, device, &hwState);
        }
        av_buffer_unref(&device);
        if (codec) {
            if (skipNonReference)
                codec->skip_frame = AVDISCARD_NONREF;
            activeHw = mode;
            factory.setZeroCopy(zeroCopy && mode == HwAccelMode::Vaapi);
            // FFmpeg's H.264 flush forces a full hwaccel re-init on the next slice. That costs
            // ~250 ms per seek with NVDEC (decoder re-creation) and Vulkan (video session), but
            // only ~5 ms with VAAPI and nothing for HEVC/VP9/AV1, whose flush keeps state.
            softSeekAllowed = stream->codecpar->codec_id == AV_CODEC_ID_H264
                && (mode == HwAccelMode::Cuda || mode == HwAccelMode::Vulkan);
            return true;
        }
        hwLock = nullptr;
    }
    factory.setZeroCopy(false);
    // An export has no UI or audio thread to leave cores for: every core decodes.
    const int threads = threadCount > 0 ? threadCount
        : exportDecode                  ? std::max(1, QThread::idealThreadCount())
                                        : autoSoftwareThreads(
                                            info.width, info.height, QThread::idealThreadCount());
    codec = openDecoder(stream, threads, error);
    if (codec && skipNonReference)
        codec->skip_frame = AVDISCARD_NONREF;
    return codec != nullptr;
}

bool VideoDecoder::Impl::switchToSoftware(bool duringOpen)
{
    const HwAccelMode failed = activeHw;
    const QString name = hwAccelName(failed);
    const bool rejected = hwState.rejected; // openCodec() below resets it
    QString why;
    if (rejected) {
        why = QStringLiteral("the GPU cannot decode this stream");
    } else {
        why = hwFailReason.isEmpty() ? QStringLiteral("decoding error") : hwFailReason;
        // A rejected profile is not the device's fault; real failures count towards
        // disabling the backend for the session.
        HwDeviceManager::instance().reportFailure(failed, why);
    }
    const int64_t atTs = cur ? cur.pts : lastDecodedTs;
    const int64_t atUs = atTs != AV_NOPTS_VALUE ? std::max<int64_t>(0, tsToUs(atTs)) : 0;
    // The demuxer position is left as is; with no current frame the next request seeks.
    const bool ok = openCodec(HwAccelMode::Off, nullptr);
    if (duringOpen) {
        hwOpenFailure = QStringLiteral("%1 failed: %2").arg(name, why);
        if (!hwOpenDetail.isEmpty()) {
            hwOpenFailure += QStringLiteral(" (%1)").arg(hwOpenDetail);
        }
        hwOpenFailed = true; // the session log must say why the GPU is not used
    } else {
        const QString line = QStringLiteral("%1 decoding failed for %2 at %3 s (%4); continuing "
                                            "in software (%5 threads)")
                                 .arg(name, QFileInfo(info.path).fileName())
                                 .arg(double(atUs) / 1e6, 0, 'f', 3)
                                 .arg(why)
                                 .arg(codec ? codec->thread_count : 0);
        if (firstTime(QStringLiteral("fallback|") + name + QLatin1Char('|') + info.path)) {
            qCWarning(lcMedia).noquote() << line;
        } else {
            qCDebug(lcMedia).noquote() << line;
        }
    }
    return ok;
}

void VideoDecoder::Impl::logOpened()
{
    QString profile;
    if (const char* p
        = avcodec_profile_name(stream->codecpar->codec_id, stream->codecpar->profile)) {
        profile = QLatin1Char(' ') + QString::fromUtf8(p).toLower();
    }
    const QString with = activeHw != HwAccelMode::Off
        ? HwDeviceManager::instance().describe(activeHw)
        : QStringLiteral("software (%1 threads)").arg(codec ? codec->thread_count : 0);
    // Pixel format (bit depth) and frame rate: a "choppy 4K" report needs them, and the 10-bit
    // 4:2:0 / 4:2:2 and 50/60 fps cases are the ones that tip a laptop over.
    QString format = info.pixelFormat;
    const int fpsDen = std::max(1, int(info.frameRate.den));
    if (info.frameRate.num > 0) {
        format += QStringLiteral(" %1 fps").arg(double(info.frameRate.num) / fpsDen, 0, 'f',
            info.frameRate.num % fpsDen ? 2 : 0);
    }
    QString line = QStringLiteral("decoding %1 (%2%3 %4x%5, %6) with %7")
                       .arg(QFileInfo(info.path).fileName(),
                           QString::fromUtf8(avcodec_get_name(stream->codecpar->codec_id)), profile)
                       .arg(info.width)
                       .arg(info.height)
                       .arg(format.trimmed())
                       .arg(with);
    if (!hwOpenFailure.isEmpty()) {
        line += QStringLiteral("; ") + hwOpenFailure;
    } else if (activeHw == HwAccelMode::Off && !hwUnavailable.isEmpty()) {
        line += QStringLiteral("; ")
            + hwUnavailable; // info: machines without a GPU decoder are common
    }
    if (activeHw != HwAccelMode::Off) {
        line += zeroCopy && factory.zeroCopy()
            ? QStringLiteral(", output: DMA-BUF (zero-copy, no download)")
            : QStringLiteral(", output: downloaded to system memory%1")
                  .arg(zeroCopy ? QStringLiteral(" (zero-copy export unavailable)") : QString());
    }
    // Thumbnail/preview decoders (one codec thread, see MediaCache) never export DMA-BUFs; their
    // line must not stand in for the playback decoder's (same file, same backend) in the log.
    const bool preview = threadCount == 1;
    if (preview) {
        line += QStringLiteral(" [thumbnail decoder]");
    }
    if (!firstTime(QStringLiteral("open|%1|%2|%3|%4|%5")
                       .arg(info.path, with, hwOpenFailure, hwUnavailable)
                       .arg(preview ? 1 : 0))
        || (preview && !hwOpenFailed)) {
        qCDebug(lcMedia).noquote() << line;
    } else if (hwOpenFailed) {
        qCWarning(lcMedia).noquote() << line;
    } else if (lcMedia().isInfoEnabled()) {
        qCInfo(lcMedia).noquote() << line;
    } else {
        // Logging rules of the system or the user (QT_LOGGING_RULES, qtlogging.ini) switch info
        // off: the session log (Help > Export Log File) must still say which decoder is used.
        sessionlog::record(QtInfoMsg, "kk.media", line);
    }
}

bool VideoDecoder::Impl::openVideo(const QString& path, QString* error)
{
    fmt = openInput(path, error);
    if (!fmt) {
        return false;
    }
    info = infoFromFormatContext(fmt.get(), path);
    streamIndex = findVideoStream(fmt.get());
    if (streamIndex < 0) {
        setError(error, QStringLiteral("No video stream"));
        return false;
    }
    stream = fmt->streams[streamIndex];
    // Let the demuxer drop packets of streams we do not decode.
    for (unsigned i = 0; i < fmt->nb_streams; ++i) {
        if (int(i) != streamIndex) {
            fmt->streams[i]->discard = AVDISCARD_ALL;
        }
    }
    packet.reset(av_packet_alloc());
    scratch.reset(av_frame_alloc());
    if (!packet || !scratch) {
        setError(error, QStringLiteral("Out of memory"));
        return false;
    }
    const AVRational tb = stream->time_base;
    originTs = av_rescale_q(info.startTimeUs, kMicrosecondsTb, tb);
    firstTs = stream->start_time != AV_NOPTS_VALUE ? stream->start_time : originTs;
    const AVRational rate = info.frameRate.isValid()
        ? AVRational {info.frameRate.num, info.frameRate.den}
        : kFallbackFrameRate;
    frameStepTs = std::max<int64_t>(1, av_rescale_q(1, av_inv_q(rate), tb));
    {
        const double tickUs = 1e6 * double(tb.num) / double(std::max(1, tb.den));
        const double frameUs = 1e6 * double(rate.den) / double(std::max(1, rate.num));
        // Half µs; a coarse time base (a tick of 200 µs or more) rounds the frame's own stamp.
        frameSlackHalfUs
            = tickUs >= 200.0 ? 1 + std::min(int64_t(std::ceil(tickUs)), int64_t(frameUs)) : 1;
    }

    const HwAccelMode requested
        = info.isStillImage ? HwAccelMode::Off : hwOverride.value_or(preferredHwAccel());
    // FFmpeg explains why a GPU refuses a stream in its own log (profile not supported, VAAPI
    // connection failed, ...): keep the first error for the line that says why we decode in
    // software.
    FfmpegLogCapture capture;
    if (!openCodec(requested, error)) {
        return false;
    }
    // Decode (and for hardware: download) the first frame now. This validates the file and
    // the whole hardware path end to end, and gives us the clamp lower bound.
    bool ok = decodeOne(cur);
    if (activeHw != HwAccelMode::Off && (!ok || hwFailed || !currentVideoFrame())) {
        if (!ok && !hwFailed && hwFailReason.isEmpty()) {
            hwFailReason = QStringLiteral("no frame decoded");
        }
        hwOpenDetail = capture.firstError();
        ok = switchToSoftware(true) && seek(firstTs, 0) && decodeOne(cur);
    }
    if (!ok) {
        setError(error, QStringLiteral("No decodable video frames"));
        return false;
    }
    firstFrameTs = cur.pts;

    // Clip geometry is fixed at open (MediaInfo::displayWidth is the contract for frameAt()
    // sizes): every frame uses the container's sample aspect ratio, or — if the container
    // declares none — the first frame's. Some decoders report a different SAR on later frames
    // (H.263 CIF switches to 12:11 after a seek), which must not resize the clip.
    const AVRational frameSar = cur.av->sample_aspect_ratio;
    if (stream->sample_aspect_ratio.num <= 0 && stream->codecpar->sample_aspect_ratio.num <= 0
        && frameSar.num > 0 && frameSar.den > 0) {
        AVRational sar = frameSar;
        av_reduce(&sar.num, &sar.den, sar.num, sar.den, INT16_MAX);
        info.sampleAspectRatio = {sar.num, sar.den};
        info.displayWidth = int(std::lround(double(info.width) * sar.num / sar.den));
        info.displayHeight = info.height;
        if (info.rotation == 90 || info.rotation == 270) {
            std::swap(info.displayWidth, info.displayHeight);
        }
    }

    if (info.isStillImage) {
        // A single image FFmpeg can read but Qt cannot (e.g. DPX/EXR): keep it as a still.
        still = currentImage({});
        if (still.isNull()) {
            setError(error, QStringLiteral("Cannot convert image"));
            return false;
        }
        isStill = true;
        freeCodec();
        fmt.reset();
        return true;
    }
    logOpened();
    return true;
}

QImage VideoDecoder::Impl::stillAt(QSize maxSize)
{
    return scaledCopy(still, maxSize, stillScaled, stillScaledFor);
}

// ---- Output ---------------------------------------------------------------------------------

std::shared_ptr<const VideoFrame> VideoDecoder::Impl::currentVideoFrame()
{
    if (!cur.video && cur) {
        FrameMeta meta;
        meta.ptsUs = std::max<int64_t>(0, tsToUs(cur.pts));
        if (next) {
            meta.durationUs = tsToUs(next.pts) - meta.ptsUs;
        } else if (cur.av->duration > 0) {
            meta.durationUs = av_rescale_q(cur.av->duration, stream->time_base, kMicrosecondsTb);
        }
        meta.sampleAspectRatio = info.sampleAspectRatio; // fixed per clip, see openVideo()
        meta.rotation = info.rotation;
        const bool hwFrame = cur.av->hw_frames_ctx != nullptr;
        {
            auto lock = hwFrame ? lockHw() : std::unique_lock<std::mutex>();
            factory.setHeldLock(&lock);
            cur.video = factory.make(cur.av.get(), meta);
            if (!cur.video && hwFrame) {
                // One retry: a transient failure (driver busy) succeeds now; a broken surface
                // fails again immediately and the caller re-decodes the frame in software.
                const QString first = factory.lastErrorString();
                cur.video = factory.make(cur.av.get(), meta);
                if (cur.video) {
                    qCDebug(lcMedia).noquote()
                        << "hardware frame download succeeded on retry after:" << first;
                }
            }
            factory.setHeldLock(nullptr);
        }
        if (!cur.video && activeHw != HwAccelMode::Off) {
            hwFailed = true; // download failed twice
            hwFailReason = QStringLiteral("frame download: ") + factory.lastErrorString();
        }
    }
    return cur.video;
}

QImage VideoDecoder::Impl::convertFrame(const AVFrame* frame, QSize maxSize)
{
    const AVRational sar {info.sampleAspectRatio.num, info.sampleAspectRatio.den};
    QSize display(int(std::lround(double(frame->width) * sar.num / sar.den)), frame->height);
    const bool quarterTurn = info.rotation == 90 || info.rotation == 270;
    if (quarterTurn) {
        display.transpose();
    }
    const QSize out = fitSize(display, maxSize);
    imageMapping = int(hdrMappingOf(frame));
    QImage image = converter.convert(frame, quarterTurn ? out.transposed() : out);
    if (!image.isNull() && info.rotation != 0) {
        // QTransform::rotate() turns clockwise in Qt's y-down image coordinates.
        image = image.transformed(QTransform().rotate(info.rotation));
        if (image.format() != QImage::Format_ARGB32_Premultiplied) {
            image.convertTo(QImage::Format_ARGB32_Premultiplied);
        }
    }
    return image;
}

QImage VideoDecoder::Impl::bgraImage(const VideoFrame& video, QSize maxSize)
{
    imageMapping = video.convertedFrom;
    const QImage view(video.data[0], video.width, video.height, video.linesize[0],
        QImage::Format_ARGB32_Premultiplied);
    const AVRational sar {info.sampleAspectRatio.num, info.sampleAspectRatio.den};
    QSize display(int(std::lround(double(video.width) * sar.num / sar.den)), video.height);
    const bool quarterTurn = info.rotation == 90 || info.rotation == 270;
    if (quarterTurn) {
        display.transpose();
    }
    const QSize out = fitSize(display, maxSize);
    QImage image = view.scaled(quarterTurn ? out.transposed() : out, Qt::IgnoreAspectRatio,
        Qt::SmoothTransformation);
    if (image.size() == view.size()) {
        image = view.copy(); // detach from the frame's buffer
    }
    if (info.rotation != 0) {
        image = image.transformed(QTransform().rotate(info.rotation));
        if (image.format() != QImage::Format_ARGB32_Premultiplied) {
            image.convertTo(QImage::Format_ARGB32_Premultiplied);
        }
    }
    return image;
}

std::shared_ptr<const VideoFrame> VideoDecoder::Impl::readAheadAt(int64_t timeUs)
{
    for (const auto& f : readAhead) {
        if (f->ptsUs <= timeUs && timeUs < f->ptsUs + f->durationUs) {
            return f;
        }
    }
    readAhead.clear();
    return nullptr;
}

QImage VideoDecoder::Impl::currentImage(QSize maxSize)
{
    if (curImageValid && maxSize == curImageMaxSize) {
        return curImage;
    }
    // Hardware surfaces are converted from their downloaded copy (shared with decodeFrame()),
    // software frames straight from the decoder output.
    const AVFrame* frame = cur.av.get();
    if (frame->hw_frames_ctx) {
        std::shared_ptr<const VideoFrame> video = currentVideoFrame();
        if (video && video->dmabuf) {
            video = video->dmabuf->download(); // zero-copy decoder asked for an image
        }
        if (video && !video->avFrame && video->format == PixelFormat::Bgra && video->data[0]) {
            // Layouts outside PixelFormat (alpha, 12-bit, 4:4:4: ProRes 4444 on Vulkan) were
            // converted once to Bgra by the factory; there is no AVFrame to convert again.
            QImage image = bgraImage(*video, maxSize);
            curImage = image;
            curImageMaxSize = maxSize;
            curImageValid = !image.isNull();
            return image;
        }
        if (!video || !video->avFrame) {
            return {};
        }
        frame = video->avFrame;
    }
    QImage image = convertFrame(frame, maxSize);
    curImage = image;
    curImageMaxSize = maxSize;
    curImageValid = !image.isNull();
    return image;
}

// ---- Public API ---------------------------------------------------------------------------

VideoDecoder::VideoDecoder()
    : m_impl(std::make_unique<Impl>())
{ }

VideoDecoder::~VideoDecoder() = default;

void VideoDecoder::setThreadCount(int threads)
{
    m_impl->threadCount = std::max(0, threads);
    m_impl->factory.setPreview(threads == 1); // one codec thread = a thumbnail decoder
}

void VideoDecoder::setHwAccel(HwAccelMode mode)
{
    m_impl->hwOverride = mode;
}

void VideoDecoder::setExportDecode(bool enabled)
{
    m_impl->exportDecode = enabled;
}

void VideoDecoder::setZeroCopy(bool enabled)
{
    m_impl->zeroCopy = enabled;
    m_impl->factory.setZeroCopy(enabled && m_impl->activeHw == HwAccelMode::Vaapi);
}

void VideoDecoder::setZeroCopyGate(std::shared_ptr<const std::atomic<bool>> gate)
{
    m_impl->zeroCopyGate = gate;
    m_impl->factory.setZeroCopyGate(std::move(gate));
}

bool VideoDecoder::zeroCopyRequested() const
{
    return m_impl->zeroCopy;
}

bool VideoDecoder::zeroCopyActive() const
{
    return m_impl->factory.zeroCopy() && m_impl->activeHw == HwAccelMode::Vaapi;
}

void VideoDecoder::setSkipNonReference(bool skip)
{
    Impl& d = *m_impl;
    d.skipNonReference = skip;
    if (d.codec)
        d.codec->skip_frame = skip ? AVDISCARD_NONREF : AVDISCARD_DEFAULT;
}

HwAccelMode VideoDecoder::activeHwAccel() const
{
    return m_impl->activeHw;
}

bool VideoDecoder::open(const QString& path, QString* error)
{
    close();
    initFfmpeg();
    bool ok = false;
    ImageHeader header;
    const MediaRoute route = routeFor(path, &header);
    switch (route) {
    case MediaRoute::Sequence:
    case MediaRoute::Animation:
        ok = m_impl->openFrameList(path, route, header, error);
        break;
    case MediaRoute::Still:
        ok = m_impl->openStill(path, header, error);
        break;
    case MediaRoute::FFmpeg:
        break;
    }
    if (!ok && route != MediaRoute::Sequence) {
        // FFmpeg is the universal fall-back (also for images the loaders rejected).
        ok = m_impl->openVideo(path, error);
    }
    if (!ok) {
        close();
        return false;
    }
    m_impl->isOpen = true;
    return true;
}

void VideoDecoder::close()
{
    // The settings made before open() survive it (open() starts with close()): without this
    // the decoder pool's setZeroCopy(true) was dropped and every VAAPI frame was downloaded.
    const int threads = m_impl->threadCount;
    const std::optional<HwAccelMode> hw = m_impl->hwOverride;
    const bool skipNonReference = m_impl->skipNonReference;
    const bool exportDecode = m_impl->exportDecode;
    const bool zeroCopy = m_impl->zeroCopy;
    std::shared_ptr<const std::atomic<bool>> gate = std::move(m_impl->zeroCopyGate);
    m_impl = std::make_unique<Impl>();
    m_impl->threadCount = threads;
    m_impl->factory.setPreview(threads == 1);
    m_impl->hwOverride = hw;
    m_impl->exportDecode = exportDecode;
    m_impl->skipNonReference = skipNonReference;
    m_impl->zeroCopy = zeroCopy;
    m_impl->zeroCopyGate = gate;
    m_impl->factory.setZeroCopyGate(std::move(gate));
}

bool VideoDecoder::isOpen() const
{
    return m_impl->isOpen;
}

const MediaInfo& VideoDecoder::info() const
{
    return m_impl->info;
}

std::shared_ptr<const VideoFrame> VideoDecoder::decodeFrame(int64_t timeUs, Accuracy accuracy)
{
    Impl& d = *m_impl;
    if (!d.isOpen) {
        return nullptr;
    }
    if (d.isStill) {
        if (!d.stillFrame) {
            d.stillFrame = VideoFrameFactory::wrapImage(d.still, FrameMeta {}, &d.stillExtended);
            d.tag(d.stillFrame);
        }
        d.lastReturnedUs = 0;
        return d.stillFrame;
    }
    if (d.frameList) {
        if (!d.frameListPosition(std::max<int64_t>(timeUs, 0))) {
            return nullptr;
        }
        if (!d.frameListVideo) {
            FrameMeta meta;
            meta.ptsUs = d.frameList->startUs(d.frameListIndex);
            meta.durationUs = d.frameList->durationUs(d.frameListIndex);
            d.frameListVideo = VideoFrameFactory::wrapImage(
                d.frameListImage, meta, &d.frameList->extended());
            d.tag(d.frameListVideo);
        }
        d.lastReturnedUs = d.frameList->startUs(d.frameListIndex);
        return d.frameListVideo;
    }
    // No upper clamp on purpose: container durations can be short of the real last frame
    // (e.g. VFR MP4s). A target past the end seeks to the last keyframe, decodes to EOF and
    // returns the last frame, which stays cached for further past-the-end requests.
    if (!d.readAhead.empty() && accuracy == Accuracy::Exact) {
        if (auto hit = d.readAheadAt(std::max<int64_t>(timeUs, 0))) {
            d.lastReturnedUs = hit->ptsUs;
            return hit;
        }
    }
    const int64_t ts = std::max(d.frameTsAt(std::max<int64_t>(timeUs, 0)), d.firstFrameTs);
    if (accuracy == Accuracy::Exact) {
        if (auto hit = d.reverseFrame(ts)) {
            d.lastReturnedUs = hit->ptsUs;
            return hit;
        }
    }
    if (!d.position(ts, accuracy)) {
        return nullptr;
    }
    std::shared_ptr<const VideoFrame> frame = d.currentVideoFrame();
    if (!frame && d.hwFailed && d.switchToSoftware() && d.position(ts, accuracy)) {
        frame = d.currentVideoFrame();
    }
    if (frame) {
        d.lastReturnedUs = frame->ptsUs;
    }
    return frame;
}

bool VideoDecoder::prepareFrame(
    int64_t timeUs, const std::function<bool()>& stop, int readAheadFrames)
{
    Impl& d = *m_impl;
    d.readAhead.clear();
    d.stopCheck = &stop;
    d.stopped = false;
    std::shared_ptr<const VideoFrame> frame = decodeFrame(timeUs);
    const bool ok = frame != nullptr;
    // The frames after the first, decoded (and downloaded, for hardware decoding) now, so the
    // first frames of a cut do not wait for the decoder one by one (spec 72.7).
    std::vector<std::shared_ptr<const VideoFrame>> ahead;
    if (ok && readAheadFrames > 0 && frame->durationUs > 0 && (frame->avFrame || frame->dmabuf)) {
        ahead.push_back(frame);
        for (int i = 0; i < readAheadFrames && !stop(); ++i) {
            // A quarter frame into the next one: durations are rounded down.
            frame = decodeFrame(ahead.back()->ptsUs + ahead.back()->durationUs * 5 / 4);
            if (d.stopped || !frame || frame->ptsUs <= ahead.back()->ptsUs || frame->durationUs <= 0
                || !(frame->avFrame || frame->dmabuf)) {
                break;
            }
            ahead.push_back(frame);
        }
        if (ahead.size() > 1)
            d.readAhead = std::move(ahead);
    }
    d.stopCheck = nullptr;
    d.stopped = false;
    return ok;
}

int64_t VideoDecoder::decodedFrameCount() const
{
    return m_impl->decodedFrames;
}

QImage VideoDecoder::frameAt(int64_t timeUs, QSize maxSize, Accuracy accuracy)
{
    Impl& d = *m_impl;
    if (!d.isOpen) {
        return {};
    }
    if (d.isStill) {
        d.lastReturnedUs = 0;
        d.imageMapping = d.pictureMapping;
        return d.stillAt(maxSize);
    }
    if (d.frameList) {
        if (!d.frameListPosition(std::max<int64_t>(timeUs, 0))) {
            return {};
        }
        d.lastReturnedUs = d.frameList->startUs(d.frameListIndex);
        d.imageMapping = d.pictureMapping;
        return Impl::scaledCopy(d.frameListImage, maxSize, d.frameListScaled, d.frameListScaledFor);
    }
    if (!d.readAhead.empty() && accuracy == Accuracy::Exact) {
        if (auto hit = d.readAheadAt(std::max<int64_t>(timeUs, 0))) {
            std::shared_ptr<const VideoFrame> cpu = hit;
            if (cpu->dmabuf) {
                cpu = cpu->dmabuf->download();
            }
            QImage image = cpu && cpu->avFrame ? d.convertFrame(cpu->avFrame, maxSize) : QImage();
            if (!image.isNull()) {
                d.lastReturnedUs = hit->ptsUs;
                return image;
            }
        }
    }
    const int64_t ts = std::max(d.frameTsAt(std::max<int64_t>(timeUs, 0)), d.firstFrameTs);
    if (accuracy == Accuracy::Exact) {
        if (auto hit = d.reverseFrame(ts)) {
            QImage cached = hit->avFrame ? d.convertFrame(hit->avFrame, maxSize)
                : hit->format == PixelFormat::Bgra && hit->data[0] ? d.bgraImage(*hit, maxSize)
                                                                   : QImage();
            if (!cached.isNull()) {
                d.lastReturnedUs = hit->ptsUs;
                return cached;
            }
        }
    }
    if (!d.position(ts, accuracy)) {
        return {};
    }
    QImage image = d.currentImage(maxSize);
    if (image.isNull() && d.activeHw != HwAccelMode::Off && !d.hwFailed) {
        // The hardware picture could not be turned into an image: never show it as black.
        d.hwFailed = true;
        d.hwFailReason = QStringLiteral("the decoded picture could not be converted");
    }
    if (image.isNull() && d.hwFailed && d.switchToSoftware() && d.position(ts, accuracy)) {
        image = d.currentImage(maxSize);
    }
    if (!image.isNull()) {
        d.lastReturnedUs = std::max<int64_t>(0, d.tsToUs(d.cur.pts));
    }
    return image;
}

void VideoDecoder::setRawColor(bool raw)
{
    Impl& d = *m_impl;
    if (raw == d.rawColor)
        return;
    d.rawColor = raw;
    d.converter.setKeepHdr(raw);
    d.factory.setKeepHdr(raw);
    d.curImageValid = false;
    d.cur.video.reset();
}

int VideoDecoder::lastImageMapping() const
{
    return m_impl->imageMapping;
}

int64_t VideoDecoder::lastFrameTimeUs() const
{
    return m_impl->lastReturnedUs;
}

QSize VideoDecoder::fitSize(QSize source, QSize maxSize)
{
    if (source.isEmpty()) {
        return {};
    }
    constexpr double kUnbounded = std::numeric_limits<double>::infinity();
    const double scaleX
        = maxSize.width() > 0 ? double(maxSize.width()) / source.width() : kUnbounded;
    const double scaleY
        = maxSize.height() > 0 ? double(maxSize.height()) / source.height() : kUnbounded;
    const double scale = std::min(scaleX, scaleY);
    if (std::isinf(scale)) {
        return source;
    }
    return {std::max(1, int(std::lround(source.width() * scale))),
        std::max(1, int(std::lround(source.height() * scale)))};
}

} // namespace kk::media