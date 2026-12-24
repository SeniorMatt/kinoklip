// SPDX-License-Identifier: GPL-3.0-or-later
// RenderTypes — value types shared by the Compositor API and its consumers (viewer, playback,
// export): render quality, media lookup table, render requests and rendered frames.
#pragma once

#include "core/TimelineData.h"

#include <QHash>
#include <QImage>
#include <QSize>
#include <QString>

#include <atomic>
#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

namespace kk {

struct MediaPoolState;
struct MediaItem;

/// Preview quality: the frame is rendered at a fraction of the requested size.
/// The viewer scales the (smaller) result up; export always uses Full.
enum class Quality {
    Full, ///< requested size
    Half, ///< 1/2 width and height (1/4 of the pixels)
    Quarter ///< 1/4 width and height
};

/// Linear scale factor of @p quality (1, 0.5, 0.25).
[[nodiscard]] constexpr double qualityFactor(Quality quality)
{
    return quality == Quality::Full ? 1.0 : quality == Quality::Half ? 0.5 : 0.25;
}

/// Size actually rendered for @p requested at @p quality (never smaller than 1x1).
[[nodiscard]] QSize scaledRenderSize(QSize requested, Quality quality);

/// MediaItem::id → absolute file path. ClipData only stores a media id; the renderer and the
/// audio mixer resolve it through this table. Build it on the GUI thread with
/// makeMediaPathMap() and hand the immutable shared pointer to render/audio threads.
using MediaPathMap = QHash<QString, QString>;

/// Builds the id → path table of a media pool (GUI thread; O(items)).
[[nodiscard]] std::shared_ptr<const MediaPathMap> makeMediaPathMap(const MediaPoolState& pool);

/// The path the renderers open for @p item: with its Camera Raw settings when it has its own.
[[nodiscard]] QString mediaPathOf(const MediaItem& item);

/// A proxy (or optimized media) file that stands in for a media item's video.
///
/// Proxies are *display-equivalent*: upright, square pixels, the same display aspect as the
/// original, any size (src/export/ProxyJob). The renderer decodes `path` but keeps the
/// geometry of the original: `displaySize` is the original's upright display size in pixels
/// (the unit of the crop parameters and of the fit into the timeline frame), so a clip looks
/// the same with or without its proxy, only less detailed.
struct ProxyRef
{
    QString path;
    QSizeF displaySize; ///< original display size (after SAR and rotation), pixels
};

/// MediaItem::id → substitute video file. Only the items listed use a substitute; audio
/// always comes from the MediaPathMap (AudioMixer). Built on the GUI thread
/// (src/export/ProxyResolver), immutable once shared.
using ProxyMap = QHash<QString, ProxyRef>;

/// One chunk of the render cache that is on disk, as seen by the Compositor (see
/// render/RenderCacheKeys.h): timeline frames [start, end) are shown from a single media clip
/// `timeline` (frame `start` = the file's first frame) with `media` as its path table.
struct RenderCacheChunk
{
    int64_t start = 0;
    int64_t end = 0;
    std::shared_ptr<const TimelineData> timeline;
    std::shared_ptr<const MediaPathMap> media;
};

/// The cached chunks of ONE timeline snapshot (immutable). The Compositor uses them only for
/// requests whose RenderRequest::timeline is exactly `snapshot` (pointer identity): any edit
/// makes a new snapshot, so a stale view can never show outdated pictures.
struct RenderCacheView
{
    std::shared_ptr<const TimelineData> snapshot;
    std::vector<RenderCacheChunk> chunks; ///< sorted by start, non-overlapping

    /// Chunk containing @p frame, or nullptr (binary search).
    [[nodiscard]] const RenderCacheChunk* find(int64_t frame) const;
};

/// What a render request should produce (bit flags, combine with |).
enum RenderOutput : unsigned {
    /// An RGBA8 GL texture in the shared context group, for zero-copy display
    /// (RenderedFrame::texture + RenderedFrame::fence). Ignored by the CPU fallback.
    OutputTexture = 1u << 0,
    /// A QImage (Format_ARGB32_Premultiplied) read back from the GPU, for export/tests.
    /// The CPU fallback always produces the image.
    OutputImage = 1u << 1,
    /// Planar / semi-planar YUV (RenderRequest::yuv) converted on the GPU and read back as
    /// RenderedFrame::yuv, for export: no RGBA readback and no CPU colour conversion. GPU
    /// backend only (Compositor::supportsYuv()); the image is not filled.
    OutputYuv = 1u << 2,
};

/// Pixel formats the GPU can convert to before readback (BT.709 limited range, 4:2:0 chroma is
/// the average of each 2x2 block, 4:2:2 of each horizontal pair; the integer maths of
/// export/RgbToYuv.cpp, so results equal the CPU converter's).
enum class YuvFormat {
    None,
    Yuv420P8, ///< AV_PIX_FMT_YUV420P
    Nv12, ///< AV_PIX_FMT_NV12
    Yuv422P8, ///< AV_PIX_FMT_YUV422P
    Yuv422P10, ///< AV_PIX_FMT_YUV422P10LE
};

/// A converted picture. The three planes live in one buffer; for the planar formats U and V
/// share rows (U in the left half, V in the right half), so strides are large and equal.
struct YuvPicture
{
    YuvFormat format = YuvFormat::None;
    int width = 0;
    int height = 0;
    std::shared_ptr<const uint8_t> data; ///< keeps the buffer alive (recycled when released)
    qsizetype offset[3] = {0, 0, 0}; ///< byte offset of Y, U, V (V unused for NV12)
    int stride[3] = {0, 0, 0}; ///< bytes per row
};

/// Compositing page viewers: render one node of a clip's composition instead of the
/// timeline (RenderRequest::compositionNode, Compositor::renderCompositionNode()).
struct CompositionNodeView
{
    quint64 clipId = 0; ///< a video clip of the request's root timeline
    quint64 nodeId = 0; ///< node of its composition (0 = its MediaOut)
    int64_t compFrame = 0; ///< clip-local frame (0 = the clip's first frame)
    /// 0 = the clip's composition; 1 / 2 = the composition of the clip's own transitionIn /
    /// transitionOut (spec 128): comp frame 0 is then the first frame of the transition window,
    /// and MediaIn1 / MediaIn2 are the two clips of the transition.
    int transition = 0;
};

/// Look-ahead over frames [first, end) of a playing timeline: no picture is rendered; decoders
/// for the clips that come into view there are opened and positioned on worker threads, so
/// the render thread finds them ready at the cut (RenderRequest::prepare).
struct PrepareRange
{
    /// The frame played just before `first`; what it already shows needs no preparation. -1: the
    /// play position jumps to `first` (loop wrap), nothing continues.
    int64_t previous = -1;
    int64_t first = 0;
    int64_t end = 0;
    double firstDueMs = 0.0; ///< when `first` will be on screen, from the time of the request
    double frameMs = 0.0; ///< wall time between two frames of the range
};

/// One request for the Compositor.
struct RenderRequest
{
    std::shared_ptr<const TimelineData> timeline; ///< immutable snapshot (Timeline::snapshot())
    /// Media id → path table; nullptr = the table given to Compositor::setMediaPaths().
    std::shared_ptr<const MediaPathMap> media;
    int64_t frame = 0; ///< timeline frame (PLAN §5.1)
    QSize outSize; ///< output size in pixels; empty = timeline resolution
    Quality quality = Quality::Full;
    unsigned outputs = OutputTexture; ///< RenderOutput flags
    /// Optional cancellation flag: when it is true by the time the render thread picks the
    /// request up, the request is skipped and completes with `ok == false, cancelled == true`
    /// (a request already being rendered finishes normally). Lets playback drop its stale
    /// look-ahead on a seek instead of waiting for it.
    std::shared_ptr<const std::atomic<bool>> cancelled = nullptr;
    /// Draw the captions of the enabled subtitle tracks over the picture (viewer; export
    /// with "burn into video"). Only the root timeline's subtitle tracks are drawn.
    bool subtitles = true;
    /// Draw the data burn-in of the timeline (core/BurnIn.h) over the picture, last: the
    /// viewer and export. Off for thumbnails, analysis and (unless chosen) stills.
    bool burnIn = false;
    /// Video substitutes (proxy / optimized media); nullptr = camera originals (export).
    std::shared_ptr<const ProxyMap> proxies = nullptr;
    /// Render cache of `timeline`; nullptr or a view of another snapshot = render normally.
    /// A frame inside a cached chunk is rendered from the chunk's file instead (the request is
    /// rewritten by Compositor::renderAsync(); RenderedFrame::fromCache tells).
    std::shared_ptr<const RenderCacheView> renderCache = nullptr;
    /// Set: render the image of this composition node (at the timeline's resolution scaled
    /// by outSize / quality, premultiplied, transparent where the node draws nothing) instead
    /// of the timeline frame; `frame` is ignored and the render cache is never used.
    std::optional<CompositionNodeView> compositionNode = std::nullopt;
    /// Color page "bypass all grades" (Shift+D, viewer only): render without the clip and
    /// timeline grades. The render cache is not used then (its chunks hold graded pictures).
    bool bypassGrades = false;
    /// false: render the clips without their Dynamic Zoom (the viewer while its on-screen
    /// Dynamic Zoom controls are shown, spec 24.20). The render cache is not used then.
    bool dynamicZoom = true;
    /// Set: prepare decoders for these frames instead of rendering (`frame` is ignored). The
    /// future completes at once with an empty frame; `cancelled` also stops the preparation in
    /// progress (a seek, an edit) within one decoded frame.
    std::optional<PrepareRange> prepare = std::nullopt;
    /// true: the AI effects (Background Removal, spec 78) wait for their results, so the frame
    /// is final (export, render cache). false: a result still being computed is replaced by
    /// the unprocessed picture so playback never stalls.
    bool waitForAi = false;
    /// Decoders opened for this request decode for an export (VideoDecoder::setExportDecode()):
    /// NVDEC before VAAPI, every core for software decoding. Set on the look-ahead requests too.
    bool exportDecode = false;
    /// Playback is far behind the clock and decoding cannot keep up: decoders discard the frames
    /// no other frame refers to, so the picture catches up (the discarded frames are not shown;
    /// FrameScheduler / lookAheadKeys()).
    bool catchUp = false;
    /// Issued by the playback scheduler against a running clock (not for a paused frame, a step, a
    /// scrub, an export or a test): the renderer may show a nearby frame instead of the exact one
    /// when decoding cannot keep up (reverse playback's decode-ahead, VideoDecoder::setReverseAhead()).
    bool realtime = false;
    /// Scrubbing (a playhead being dragged): after this many milliseconds of decoding, clips
    /// whose frame is still far away show the nearest picture reached so far
    /// (VideoDecoder::decodeFrameNear(), RenderedFrame::offFrames). 0 = every frame exact.
    int nearAfterMs = 0;
    /// Set to true when a newer position is wanted: decoding then settles for the nearest picture
    /// as well, not before kMinNearMs. nullptr = never.
    std::shared_ptr<const std::atomic<bool>> hurry = nullptr;
    static constexpr int kMinNearMs = 30;
    /// Pixel format for OutputYuv.
    YuvFormat yuv = YuvFormat::None;
};

/// Result of a render request. Immutable once handed out; share it as RenderedFramePtr.
///
/// Pixel convention (texture and image alike): premultiplied alpha, gamma-encoded (sRGB-ish)
/// RGB, row 0 = TOP of the picture. Areas no clip covers are transparent black, so
/// "premultiplied over black" (what export wants) is simply the RGB channels.
///
/// Texture lifetime: `texture` belongs to the compositor's pool and is NOT reused while this
/// object is alive. Keep the RenderedFramePtr until the draw that samples it has been
/// submitted (e.g. until the next frame replaces it), and never past the Compositor's
/// lifetime.
struct RenderedFrame
{
    int64_t frame = 0; ///< timeline frame that was rendered
    QSize size; ///< pixel size of texture/image (requested size scaled by Quality)
    bool ok = false; ///< false: invalid or cancelled request — everything else empty
    bool cancelled = false; ///< skipped because RenderRequest::cancelled was set
    /// GL_TEXTURE_2D name (GL_RGBA8) in the shared context group, or 0 (CPU fallback, or
    /// OutputTexture not requested). Bind it in any context that shares with
    /// QOpenGLContext::globalShareContext().
    unsigned texture = 0;
    /// GLsync fence (cast to GLsync) signalled when the texture is complete. The consumer calls
    /// `glWaitSync(fence, 0, GL_TIMEOUT_IGNORED)` in its own context before sampling. Owned by
    /// the compositor — never delete it. nullptr when there is no texture.
    void* fence = nullptr;
    QImage image; ///< ARGB32_Premultiplied when OutputImage was requested (or CPU fallback)
    YuvPicture yuv; ///< when OutputYuv was requested (format != None)
    double renderMs = 0.0; ///< wall-clock time the render thread spent on this frame
    // Stages of renderMs (render-thread wall clock; GPU work runs asynchronously):
    double decodeMs = 0.0; ///< decoding every visible clip (incl. hardware frame download)
    double uploadMs = 0.0; ///< plane texture uploads
    double compositeMs = 0.0; ///< drawing layers, effects, transitions (excluding uploads)
    double outputMs = 0.0; ///< output slot + fence (+ readback for OutputImage)
    bool fromCache = false; ///< shown from the render cache (RenderRequest::renderCache)
    /// How many timeline frames the source pictures are away from `frame` (the farthest visible
    /// clip; > 0: too early, < 0: too late). 0 = exact; else only with RenderRequest::nearAfterMs
    /// or `hurry`.
    double offFrames = 0.0;
    [[nodiscard]] bool exact() const { return offFrames == 0.0; }
    /// Which source pictures this frame was drawn from: a hash of the presentation times of the
    /// decoded frames of every visible media clip (0 = none, e.g. only generators). Two frames
    /// with the same value show the same source picture; playback statistics count the repeats.
    uint64_t sourceId = 0;

    /// RenderedFrame objects alive in the process (leak checks: it returns to its baseline
    /// when nothing shows or caches a frame, see tests/playback/test_memorysoak.cpp).
    [[nodiscard]] static int aliveCount() { return Live::count.load(); }

private:
    struct Live
    {
        static inline std::atomic<int> count {0};
        Live() { count.fetch_add(1); }
        Live(const Live&) { count.fetch_add(1); }
        Live& operator=(const Live&) = default;
        ~Live() { count.fetch_sub(1); }
    };
    Live m_live;
};

/// Adds the presentation time @p ptsUs of one decoded source frame to a RenderedFrame::sourceId
/// (never 0 once something was added).
[[nodiscard]] inline uint64_t mixSourceId(uint64_t id, int64_t ptsUs)
{
    uint64_t h = (id ^ uint64_t(ptsUs)) * 0x9E3779B97F4A7C15ull;
    h ^= h >> 29;
    return h ? h : 1;
}

/// Shared handle to a rendered frame (releasing the last reference recycles the texture).
using RenderedFramePtr = std::shared_ptr<const RenderedFrame>;

} // namespace kk
