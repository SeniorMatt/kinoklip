// SPDX-License-Identifier: GPL-3.0-or-later
// VideoDecoderImpl — internal: the state of a VideoDecoder, shared by VideoDecoder.cpp (opening,
// hardware selection, output) and VideoDecoderSeek.cpp (decode/seek state machine).
#pragma once

#include "media/FFmpegUtil.h"
#include "media/FrameConverter.h"
#include "media/HwDevices.h"
#include "media/ImageFrameList.h"
#include "media/VideoDecoder.h"
#include "media/VideoFrameFactory.h"

#include <QImage>

#include <atomic>
#include <mutex>
#include <thread>
#include <optional>
#include <vector>

namespace kk::media {

namespace detail {

/// A decoder output frame (hardware surface or software frame) plus its timestamp, and the
/// VideoFrame made from it — created lazily, only for frames that are actually returned.
struct DecodedFrame
{
    FramePtr av;
    int64_t pts = AV_NOPTS_VALUE;
    std::shared_ptr<const VideoFrame> video;
    explicit operator bool() const { return av != nullptr; }
};

/// A frame of the reverse cache with the stream timestamps it answers: [ts, endTs).
struct CachedFrame
{
    int64_t ts = 0;
    int64_t endTs = 0;
    std::shared_ptr<const VideoFrame> video;
};

} // namespace detail

// ---- Implementation state ---------------------------------------------------------------
//
// The decoder keeps two frames: `cur` (the last frame handed out, or about to be) and `next`
// (the frame after it, decoded as look-ahead). `cur` is the right answer for every time in
// [cur.pts, next.pts) — or [cur.pts, ∞) once the stream hit EOF. Knowing `next` is what makes
// the answer exact even for variable-frame-rate files with unreliable frame durations.
//
// Allocation-free steady state: AVPacket/AVFrame structs are recycled (spareFrames), decoder
// buffers come from FFmpeg's pools, GPU downloads from VideoFrameFactory's pool.

struct VideoDecoder::Impl
{
    Impl() = default;
    ~Impl();
    Impl(const Impl&) = delete;
    Impl& operator=(const Impl&) = delete;

    MediaInfo info;
    int threadCount = 0;
    bool skipNonReference = false; ///< setSkipNonReference(), kept across open()
    std::optional<HwAccelMode> hwOverride;
    bool exportDecode = false; ///< VideoDecoder::setExportDecode(), kept across open()
    bool zeroCopy = false; ///< VideoDecoder::setZeroCopy(), kept across open()
    std::shared_ptr<const std::atomic<bool>> zeroCopyGate; ///< setZeroCopyGate(), kept across open()
    bool isOpen = false;
    int64_t lastReturnedUs = -1;

    // Still images: decoded once, scaled copies on demand.
    bool isStill = false;
    QImage still;
    QImage stillExtended; ///< LoadedImage::extended of `still`
    QImage stillScaled;
    QSize stillScaledFor;
    std::shared_ptr<const VideoFrame> stillFrame;

    // Image sequences and Qt animations (animated WebP): one image per frame.
    std::unique_ptr<detail::ImageFrameList> frameList;
    int frameListIndex = -1; ///< index of the frame `frameListImage` holds
    QImage frameListImage; ///< full size
    QImage frameListScaled; ///< frameListImage scaled for frameListScaledFor
    QSize frameListScaledFor;
    std::shared_ptr<const VideoFrame> frameListVideo; ///< frameListImage wrapped

    // FFmpeg state (video files).
    detail::FormatContextPtr fmt;
    detail::CodecContextPtr codec;
    AVStream* stream = nullptr;
    int streamIndex = -1;
    detail::PacketPtr packet;
    detail::FramePtr scratch;
    std::vector<detail::FramePtr> spareFrames; ///< recycled AVFrame structs (no per-frame malloc)
    detail::FrameConverter converter;
    detail::VideoFrameFactory factory;
    bool rawColor = false; ///< setRawColor()
    int imageMapping = 0; ///< lastImageMapping()
    int pictureMapping = 0; ///< HdrMapping::CameraRaw for stills and sequences of camera RAW
    /// Marks a wrapped picture with pictureMapping (for the automatic input color space).
    void tag(const std::shared_ptr<const VideoFrame>& frame) const
    {
        if (frame && pictureMapping)
            std::const_pointer_cast<VideoFrame>(frame)->convertedFrom = pictureMapping;
    }
    int64_t originTs = 0; ///< stream timestamp of media time 0
    int64_t firstTs = 0; ///< earliest timestamp of the stream (seek lower bound)
    int64_t firstFrameTs = 0; ///< pts of the first decodable frame (clamp lower bound)
    int64_t frameStepTs = 1; ///< one nominal frame period in stream time base
    /// Rounding allowance of frame lookups in half microseconds (see frameTsAt()).
    int64_t frameSlackHalfUs = 1;
    int64_t lastDecodedTs = AV_NOPTS_VALUE;
    int64_t lastSeekTs = 0;
    bool eof = false; ///< decoder fully drained; `cur` is the last frame of the stream
    bool draining = false; ///< demuxer hit EOF, flush packet sent to the decoder
    bool afterSeek = false; ///< no frame delivered since the last seek
    int64_t decodedFrames = 0; ///< see VideoDecoder::decodedFrameCount()
    const std::function<bool()>* stopCheck = nullptr; ///< set during prepareFrame()
    const std::function<bool()>* sliceStop = nullptr; ///< also pauses extendReverse() (nearFrame())
    bool stopped = false; ///< prepareFrame() gave up before the target
    detail::DecodedFrame cur;
    detail::DecodedFrame next;
    /// Frames decoded ahead by prepareFrame() (the first frame of a cut and the few after it),
    /// oldest first. decodeFrame()/frameAt() answer from them without touching the decoder,
    /// which already stands after the last one; the first request they cannot answer drops them.
    std::vector<std::shared_ptr<const VideoFrame>> readAhead;
    /// Reverse cache (spec 143): frames decoded forward in one stretch [keyframe .. target] while
    /// the requests walk backwards, so the next requests cost no decoding. `rev` is contiguous and
    /// ascending; `revExt` is the stretch below it being decoded in slices (prefetchReverse()).
    std::vector<detail::CachedFrame> rev;
    std::vector<detail::CachedFrame> revExt;
    int64_t revExtTarget = AV_NOPTS_VALUE; ///< position() target the slices of `revExt` work towards
    int64_t resumeTs = AV_NOPTS_VALUE; ///< position() target the decoder is part-way towards
    std::vector<detail::CachedFrame>* collecting = nullptr; ///< advanceTo() copies frames here
    size_t collectCap = 0;
    int64_t collectFromTs = AV_NOPTS_VALUE;
    /// Frames were decoded in catch-up mode (some missing): only served in catch-up mode.
    bool revSkipNonReference = false;
    bool revExtSkipNonReference = false; ///< the same for the stretch in `revExt`
    int64_t lastRequestTs = AV_NOPTS_VALUE; ///< last Exact request (stream time)
    int backSteps = 0; ///< consecutive requests that moved a little backwards
    /// A sped-up reversed clip asks for every 2nd / 4th / ... frame at an even step: the stretch
    /// then keeps only the frames that hold a requested time (so one stretch covers a whole GOP
    /// for the same memory and decodes it once instead of several times). 0 = keep every frame.
    int64_t strideTs = 0;
    /// The caller is playback going backwards (VideoDecoder::setReverseAhead()): the helper
    /// thread may decode, the first request of a walk included, and the frame shown meanwhile may
    /// be the nearest cached one. Never set for an export.
    bool reverseAhead = false;
    /// An export going backwards (VideoDecoder::setReverseExact()): the helper decodes ahead,
    /// but a request that needs its stretch waits for it and every frame is exact.
    bool reverseExact = false;
    int64_t lastStepTs = 0; ///< the previous backward step between two requests
    bool strideBlocked = false;
    /// Reverse decode-ahead: a second decoder of the same file on its own thread decodes the
    /// stretch below the cache while the requests are served from the cache (see
    /// startAhead()). `thread` runs while `running`; `done` is set by the thread when it ends.
    struct Ahead
    {
        std::unique_ptr<VideoDecoder> dec;
        std::thread thread;
        std::atomic<bool> cancel {false};
        std::atomic<bool> done {false};
        bool running = false;
        bool ok = false;
        bool initial = false; ///< the first stretch of a walk: the cache was empty when it started
    };
    Ahead ahead;
    const std::atomic<bool>* cancel = nullptr; ///< extendReverse() gives up when this turns true ///< the walk missed a skipped frame: keep every frame until it ends
    QImage curImage; ///< `cur` converted for curImageMaxSize
    QSize curImageMaxSize;
    bool curImageValid = false;

    // Hardware decoding.
    HwAccelMode activeHw = HwAccelMode::Off;
    detail::HwDecodeState hwState; ///< get_format callback state (codec->opaque points here)
    bool hwFailed = false; ///< hw decoding broke → switch to software at the next chance
    QString hwFailReason; ///< why (for the one log line of the fall-back)
    QString hwUnavailable; ///< "VAAPI unavailable: ..." for backends that could not even be opened
    QString hwOpenDetail; ///< FFmpeg's first error message while opening the hardware decoder
    QString hwOpenFailure; ///< "VAAPI failed: ..." when open() fell back to software
    bool hwOpenFailed = false; ///< ... because of an error (not a profile the GPU lacks)
    int hwPacketErrors = 0;
    /// The shared device's call lock (HwDeviceManager::callLock) while decoding on hardware,
    /// else nullptr. Held around every libavcodec call and download, never across two.
    std::mutex* hwLock = nullptr;
    std::unique_lock<std::mutex> lockHw() const
    {
        return hwLock ? std::unique_lock<std::mutex>(*hwLock) : std::unique_lock<std::mutex>();
    }

    // Soft seeks (see seek()): skip avcodec_flush_buffers() when re-initialising the decoder
    // is expensive and the new position starts with an IDR picture.
    bool softSeekAllowed = false;
    bool softSeekPending = false; ///< demuxer moved, decoder not flushed yet
    intptr_t generation = 0; ///< tags packets/frames; frames of older generations are stale

    /// The read-ahead frame shown at @p timeUs, or nullptr (and the read-ahead dropped).
    std::shared_ptr<const VideoFrame> readAheadAt(int64_t timeUs);
    /// @p frame (decoder output or downloaded copy) as an image of at most @p maxSize.
    QImage convertFrame(const AVFrame* frame, QSize maxSize);
    /// Display image of a frame the factory already converted to Bgra (no AVFrame behind it).
    QImage bgraImage(const VideoFrame& video, QSize maxSize);
    bool openStill(const QString& path, const ImageHeader& header, QString* error);
    bool openFrameList(
        const QString& path, detail::MediaRoute route, const ImageHeader& header, QString* error);
    bool frameListPosition(int64_t timeUs);
    static QImage scaledCopy(const QImage& image, QSize maxSize, QImage& scaled, QSize& scaledFor);
    bool openVideo(const QString& path, QString* error);
    bool openCodec(HwAccelMode requested, QString* error);
    bool switchToSoftware(bool duringOpen = false);
    void freeCodec();
    void logOpened();
    QImage stillAt(QSize maxSize);

    int64_t usToTs(int64_t us) const
    {
        return originTs
            + av_rescale_q_rnd(us, detail::kMicrosecondsTb, stream->time_base,
                AVRounding(AV_ROUND_DOWN | AV_ROUND_PASS_MINMAX));
    }
    /// The stream timestamp to look a frame up by, for media time @p us. A time computed from a
    /// timeline frame (frame * 1001 / 24000 s, rounded to µs) can fall up to half a microsecond
    /// before the start of the very frame it names: a 23.976 fps timeline asks for 1292958 µs while
    /// the frame starts at 1292958.33 µs (31031 / 24000 s), which floors to the frame before, and
    /// every third picture was shown twice. VideoFrame::ptsUs rounds the frame's start to µs, so a
    /// request is answered with the frame whose rounded start is not after it: the lookup adds half
    /// a microsecond (a request one µs before a frame that starts on a whole µs still finds the
    /// frame before). Containers with a coarse time base (milliseconds: Matroska, WebM) round the
    /// frame's own timestamp by up to half a tick, so those get half a tick (never more than half a
    /// frame) instead.
    int64_t frameTsAt(int64_t us) const
    {
        return originTs
            + av_rescale_q_rnd(2 * us + frameSlackHalfUs, AVRational {1, 2'000'000},
                stream->time_base, AVRounding(AV_ROUND_DOWN | AV_ROUND_PASS_MINMAX));
    }
    int64_t tsToUs(int64_t ts) const
    {
        return av_rescale_q(ts - originTs, stream->time_base, detail::kMicrosecondsTb);
    }

    detail::FramePtr takeFrame();
    void release(detail::DecodedFrame& frame);
    void releaseAll();
    bool isCurrent(int64_t ts) const
    {
        return cur && cur.pts <= ts && (next ? ts < next.pts : eof);
    }
    bool decodeOne(detail::DecodedFrame& out);
    bool seek(int64_t targetTs, int attempt);
    int64_t keyframeAtOrBefore(int64_t ts) const;
    bool canDecodeForwardTo(int64_t ts) const;
    void advanceTo(int64_t ts);
    bool positionExact(int64_t ts);
    bool positionNearKeyframe(int64_t ts);
    bool position(int64_t ts, Accuracy accuracy);

    // Reverse cache, see VideoDecoderReverse.cpp.
    /// Frames the cache may hold (one stretch; the cache plus a stretch being decoded are twice it).
    size_t reverseFrameLimit() const;
    /// Notes a request for @p ts; true when the requests have been walking backwards.
    bool noteRequest(int64_t ts);
    /// The cached frame answering @p ts, or nullptr.
    std::shared_ptr<const VideoFrame> reverseAt(int64_t ts) const;
    /// reverseAt(), also for a request a tick or two before a frame's start (sped-up walks).
    std::shared_ptr<const VideoFrame> reverseAtRounded(int64_t ts) const;
    /// Decodes the stretch ending at @p target and puts it below the cache; false if it failed.
    /// With @p budgetMs > 0 gives up when the time is used (call again to continue).
    enum class Extend { Failed, Done, Paused };
    Extend extendReverse(int64_t target, size_t cap, int budgetMs);
    /// Stores `cur` in `*collecting` (called before `cur` is replaced, `next` is known).
    void collectCurrent(int64_t endTs, bool force = false);
    /// True when the frame [pts, endTs) holds one of the times the walk asks for (strideTs mode).
    bool holdsRequestedTime(int64_t pts, int64_t endTs) const;
    /// The cached frame for a request at @p ts, filling the cache first when the requests walk
    /// backwards; nullptr when the normal path must answer.
    std::shared_ptr<const VideoFrame> reverseFrame(int64_t ts);
    void dropReverse();
    /// decodeFrameNear() in stream time (VideoDecoderScrub.cpp).
    std::shared_ptr<const VideoFrame> nearFrame(
        int64_t ts, const std::function<bool()>& hurry, bool* exact);
    /// Checkpoints: small copies of frames passed on the way to a scrubbed frame, about every half
    /// second, ascending. In a file with few keyframes they are what a drag can show at once.
    std::vector<detail::CachedFrame> checkpoints;
    bool keepCheckpoints = false; ///< decodeOne() calls noteCheckpoint()
    SwsContext* checkpointScaler = nullptr;
    void noteCheckpoint(const AVFrame* frame, int64_t ts);
    /// The nearest of `cur` and the checkpoints to @p ts.
    std::shared_ptr<const VideoFrame> nearestReached(int64_t ts);
    /// False with KINOKLIP_REVERSE_CACHE=off.
    static bool reverseCacheEnabled();
    /// Starts decoding the stretch ending at @p target on the helper thread (no-op while one runs).
    void startAhead(int64_t target, size_t limit, bool initial = false);
    /// Takes a finished stretch from the helper into the cache; with @p wait also waits for a
    /// running one. A cancelled or unusable result is dropped.
    void mergeAhead(bool wait);
    /// Starts the helper on the stretch below the cache when the cache is running low.
    void kickAhead();
    /// Cancels and joins the helper thread and discards its frames.
    void stopAhead();
    std::shared_ptr<const VideoFrame> currentVideoFrame();
    QImage currentImage(QSize maxSize);
};

} // namespace kk::media
