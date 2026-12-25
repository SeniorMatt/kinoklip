// SPDX-License-Identifier: GPL-3.0-or-later
// MediaCache — asynchronous, cached thumbnails, poster frames and waveforms for the UI.
#pragma once

#include "core/ColorManagement.h"

#include "media/ColorStripData.h"
#include "media/WaveformData.h"

#include <QCache>
#include <QTimer>
#include <QHash>
#include "core/ClipAttributes.h"

#include <QHash>
#include <QImage>
#include <QMutex>
#include <QObject>
#include <QSet>
#include <QString>
#include <QThreadPool>

#include <atomic>
#include <cstdint>
#include <deque>
#include <functional>
#include <list>
#include <memory>
#include <mutex>
#include <utility>

namespace kk::media {

class VideoDecoder;

/// Process-wide cache of UI-sized media previews. Every getter returns immediately: either
/// the cached result, or null/nullptr after scheduling the work on a background thread pool;
/// when the work is done the matching signal fires and the getter then returns the result.
///
/// ```cpp
/// connect(&MediaCache::instance(), &MediaCache::thumbnailReady, this, [this] { update(); });
/// const QImage thumb = MediaCache::instance().thumbnail(path, timeUs, 64);
/// if (!thumb.isNull()) painter.drawImage(rect, thumb);   // else: draw a placeholder
/// ```
///
/// Caching: results live in a memory LRU (bounded) and on disk under
/// `QStandardPaths::CacheLocation + "/media"`, keyed by file path + modification time + size,
/// so they survive restarts and are recomputed when a file changes. Identical in-flight
/// requests are deduplicated; failures (unreadable file, no audio...) are remembered and not
/// retried until invalidate() or clearMemoryCache().
///
/// Thread-safety: the getters may be called from any thread; signals are emitted in the
/// thread the cache lives in (the main thread). Background work never blocks the caller.
/// The singleton is owned by the QCoreApplication and shut down when it quits.
class MediaCache : public QObject
{
    Q_OBJECT

public:
    /// The process-wide instance. Requires an existing Q(Core)Application.
    static MediaCache& instance();

    ~MediaCache() override;

    /// Thumbnail of the frame at media time `timeUs` (µs), `height` pixels high (width follows
    /// the display aspect ratio). To raise the hit rate the request is snapped (see
    /// snapThumbnailTimeUs() / snapThumbnailHeight()), so the image may be up to 7 px taller
    /// than asked and show a frame up to 250 ms away — draw it scaled into your target rect.
    /// @return the cached image, or a null QImage → thumbnailReady(path) follows later.
    QImage thumbnail(const QString& path, int64_t timeUs, int height);

    /// Like thumbnail(), but for timeline strips: the request height is rounded up to a coarse
    /// ladder (so a smooth track-height zoom needs few distinct decodes) and, while the exact
    /// tile is not cached, the closest tile already in memory (other height, or the
    /// neighbouring time step) is returned at once (scale it into your rect). The exact one is
    /// still scheduled; thumbnailReady() follows. Null only when nothing near is cached.
    QImage thumbnailOrNearest(const QString& path, int64_t timeUs, int height);

    /// Height used by thumbnailOrNearest(): 16, 24, 32, 48, 64, 96, 128, 192 ... (x1.5 steps).
    static int ladderThumbnailHeight(int height);

    /// The exact frame at media time `timeUs` (µs, not snapped), `height` pixels high (snapped
    /// like thumbnail()), for frame-accurate previews such as the two-up trim view. Kept in
    /// the memory cache only (never written to disk).
    /// @return the cached image, or a null QImage → frameReady(path) follows later.
    QImage frame(const QString& path, int64_t timeUs, int height);

    /// Representative image for media pool icons: the frame at 10 % of the duration (or the
    /// still image itself), `height` pixels high (snapped like thumbnail()).
    /// @return the cached image, or a null QImage → posterFrameReady(path) follows later.
    QImage posterFrame(const QString& path, int height);

    /// Waveform of the file's audio (peaks and RMS, WaveformData::peaksPerSecond = 200).
    /// A long file is delivered in parts: while the job runs this returns what is computed so far
    /// (shorter than the media; waveformReady() follows with every longer part).
    /// @return the cached data, or nullptr → waveformReady(path) follows (unless the file has
    /// no audio, in which case it stays nullptr).
    std::shared_ptr<const WaveformData> waveform(const QString& path);

    /// The colour strip of the file's video (computeColorStrip()), on its own low priority
    /// thread; waits while the program plays. A long file comes in parts, like waveform().
    /// @return the cached data, or nullptr → colorStripReady(path) follows.
    std::shared_ptr<const ColorStripData> colorStrip(const QString& path);

    /// Time actually used for a thumbnail request: rounded to a 0.5 s grid for heights up to
    /// 135 px (timeline strips) and to a 0.1 s grid above (hover/scrub previews). Stills → 0.
    static int64_t snapThumbnailTimeUs(int64_t timeUs, int height);

    /// Height actually rendered for a request: rounded up to a multiple of 8, within 8..2160.
    static int snapThumbnailHeight(int height);

    /// Root directory of the on-disk cache (default `CacheLocation/media`).
    QString cacheDirectory() const;

    /// Moves the on-disk cache (e.g. a temporary dir in tests). Existing memory entries stay.
    void setCacheDirectory(const QString& directory);

    /// The Camera Raw settings of the media pool's RAW files, by path: their thumbnails show
    /// them. Files that changed are announced with thumbnailReady() and posterFrameReady().
    void setCameraRaw(const QHash<QString, CameraRaw>& settings);

    /// Drops all in-memory results, remembered failures and idle decoders (disk is kept).
    void clearMemoryCache();

    /// Forgets everything cached in memory for `path` (call after the file changed).
    void invalidate(const QString& path);

    /// Colour management of the open project (core/ColorManagement.h): thumbnails, posters and
    /// exact frames are converted from each file's input color space (@p inputSpaces: path ->
    /// Clip Attributes choice, absent = automatic) to the output color space. A change drops
    /// the pictures in memory and emits colorManagementChanged().
    void setColorManagement(
        const cm::ColorManagement& management, const QHash<QString, QString>& inputSpaces);
    /// Grows with every change of setColorManagement() (keys of picture caches of views).
    [[nodiscard]] int colorRevision() const;

    /// How the preview decoders (thumbnails, posters, exact frames) decode.
    enum class PreviewDecoding {
        Software,
        Hardware, ///< the global hardware preference (preferredHwAccel())
        /// Default: software up to 1920x1200, hardware above. Small frames decode as fast in
        /// software, and hardware decoders opened in parallel delayed the program playback's
        /// own hardware decoder (first play after an import dropped frames; docs/archive/polish-v3,
        /// Round 3); large HEVC / 4K frames are much faster on the hardware decoder.
        BySize
    };
    /// Decoding of the preview decoders opened from now on (idle ones are closed).
    void setPreviewDecoding(PreviewDecoding mode);
    /// Tells the cache that the program is playing. While active, new thumbnail / poster /
    /// frame / waveform jobs are parked and trickle through one at a time per pool at the
    /// lowest thread priority, so background decoding hardly competes with the playback decoder for
    /// cores (docs/behavior-spec.md, thumbnails during playback). Jobs already running finish.
    /// Parked jobs start when playback stops; the newest kMaxDeferredJobs are kept, older ones are
    /// forgotten (asked for again if still drawn).
    /// A thumbnail job that starts while playing (the trickle) is cheap: it takes the keyframe
    /// at or before the time (one decoded frame, a short read, not hundreds of frames from the
    /// last keyframe of a long GOP) on a software decoder (never the playback's hardware
    /// device), and its thread gets the idle scheduling class where the system has one. Such
    /// a tile is kept in memory only; when playback stops it is dropped and, if still drawn,
    /// asked for again and rendered exact (thumbnailReady() tells the views to draw).
    void setPlaybackActive(bool active);
    [[nodiscard]] bool playbackActive() const { return m_playbackActive; }
    /// Closes the decoders kept open between jobs (also done after a quiet spell) and returns
    /// freed heap pages to the system.
    void closeIdleDecoders();
    /// Decoders kept open for reuse, and tiles / waveforms held in memory (tests, leak checks).
    [[nodiscard]] int idleDecoderCount();
    [[nodiscard]] int cachedImageCount();
    /// Bytes held by the tile cache and by the waveform cache (memory profile, tests).
    [[nodiscard]] int64_t cachedImageBytes();
    [[nodiscard]] int64_t cachedWaveformBytes();
    /// Soft memory budget of finished waveforms (tests). Waveforms asked for within the last
    /// few seconds are kept even above it, so long clips on the timeline never evict each other.
    void setWaveformBudgetKb(int kb, int keepMs = 20000);
    /// Number of parked jobs (tests).
    [[nodiscard]] int deferredJobCount() const;
    /// Number of image jobs asked for and not yet delivered (queued, parked or running; tests).
    [[nodiscard]] int pendingImageCount() const;
    /// Test hooks. Parked jobs trickle while playing: at most `limit` (default 1) per pool run
    /// at a time, newest first, at the lowest thread priority. peakTrickleJobs() is the most
    /// that ever ran at once in the image or the waveform pool.
    void setTrickleJobLimit(int limit) { m_trickleLimit = limit; }
    [[nodiscard]] int peakTrickleJobs(bool waveform) const { return m_tricklePeak[waveform]; }

    /// Cancels queued work and waits for running jobs; afterwards all getters only return
    /// already cached results and no ...Ready signal is emitted any more (not even for jobs
    /// that were running during the call). Called automatically when the application quits.
    void shutdown();

signals:
    /// Pictures asked for earlier are out of date: ask and draw again.
    void colorManagementChanged();
    /// A thumbnail for `path` became available; call thumbnail() again.
    void thumbnailReady(const QString& path);
    /// A poster frame for `path` became available; call posterFrame() again.
    void posterFrameReady(const QString& path);
    /// A frame() for `path` became available; call frame() again.
    void frameReady(const QString& path);
    /// The waveform of `path` became available; call waveform() again.
    void waveformReady(const QString& path);
    /// More of the colour strip of `path` became available; call colorStrip() again.
    void colorStripReady(const QString& path);

private:
    enum class ImageKind {
        Thumbnail,
        Poster,
        Frame, ///< frame(): exact time, memory only
    };
    /// One image job: what to render and its memory-cache key.
    struct ImageRequest
    {
        ImageKind kind = ImageKind::Thumbnail;
        QString path;
        QString decodePath; ///< what is opened: camera RAW carries its settings
        int64_t timeUs = 0;
        int height = 0;
        QString key;
        /// Set by the job when it starts while the program plays: the nearest keyframe on a
        /// software decoder instead of the exact frame (see setPlaybackActive()).
        bool approximate = false;
        int colorRevision = 0; ///< colorRevision() the job ran with
    };

    explicit MediaCache(QObject* parent = nullptr);

    /// Starts @p job on @p pool, or parks it while playback is active. @p key leaves m_inFlight
    /// if the job is dropped from the parked list.
    void submit(QThreadPool& pool, const QString& key, std::function<void()> job);
    QImage requestImage(const ImageRequest& request);
    void runImageJob(const ImageRequest& request);
    QImage renderImage(const ImageRequest& request, bool* hasAlpha,
        const cm::ColorManagement& colors, const QString& inputSpace);
    void finishImage(const ImageRequest& request, const QImage& image);
    void dropApproximateImages();
    void runWaveformJob(const QString& path);
    void runColorJob(const QString& path);
    void trimWaveforms(); ///< m_mutex held: drops the least recent waveforms that nobody asked for lately
    void finishWaveform(const QString& path, const std::shared_ptr<const WaveformData>& data);
    std::unique_ptr<VideoDecoder> acquireDecoder(const QString& path, bool softwareOnly = false);
    void releaseDecoder(const QString& path, std::unique_ptr<VideoDecoder> decoder);
    QString diskDirectory(const QString& path, const char* kind) const;

    mutable QMutex m_mutex; ///< guards everything below except the pools / decoder list
    QCache<QString, QImage> m_images;
    QCache<QString, std::shared_ptr<const WaveformData>> m_waveforms; ///< trimmed by trimWaveforms()
    QHash<QString, qint64> m_waveformUsed; ///< waveform key -> last request (ms), m_mutex
    qint64 m_waveformBudgetKb = 0;
    qint64 m_waveformKeepMs = 20000;
    QSet<QString> m_inFlight;
    /// Colour strips are a few KiB each: bounded by number. m_mutex.
    QCache<QString, std::shared_ptr<const ColorStripData>> m_colorStrips {2000};
    QHash<QString, std::shared_ptr<const ColorStripData>> m_partialColorStrips;
    /// Waveforms still being computed: the part done so far (drawn until the job ends), m_mutex.
    QHash<QString, std::shared_ptr<const WaveformData>> m_partialWaveforms;
    cm::ColorManagement m_colors; ///< setColorManagement(), guarded by m_mutex
    QHash<QString, QString> m_inputSpaces;
    int m_colorRevision = 0;
    QHash<QString, QString> m_approximate; ///< memory-cache key -> path of approximate tiles
    QSet<QString> m_failed;
    QString m_cacheDirectory;

    struct Deferred
    {
        QThreadPool* pool;
        QString key;
        std::function<void()> job;
    };
    static constexpr int kMaxDeferredJobs = 256;
    int m_batch = 0; ///< priority of the jobs submitted now (newest first), m_mutex
    bool m_batchOpen = false; ///< the event loop has not run since the batch began, m_mutex
    void pumpDeferred();
    int m_trickleRunning[2] = {0, 0}; ///< parked jobs running now [image, waveform], m_mutex
    std::atomic<int> m_tricklePeak[2] {0, 0};
    std::atomic<int> m_trickleLimit {1};
    std::deque<Deferred> m_deferred; ///< parked while playing, guarded by m_mutex
    std::atomic<bool> m_playbackActive {false};
    std::atomic<bool> m_cancelled {false};
    /// rawThumbnailPath() of @p path with its registered settings.
    QString decodePathOf(const QString& path);

    QHash<QString, CameraRaw> m_cameraRaw; ///< guarded by m_mutex
    QThreadPool m_imagePool; ///< thumbnails/posters: short jobs
    QThreadPool m_waveformPool; ///< waveforms: long jobs, kept apart so they cannot starve images
    QThreadPool m_colorPool; ///< colour strips: long jobs, one at a time, low priority

    std::mutex m_decoderMutex;
    std::list<std::pair<QString, std::unique_ptr<VideoDecoder>>> m_idleDecoders; ///< MRU first
    std::atomic<PreviewDecoding> m_previewDecoding {PreviewDecoding::BySize};
    QTimer m_idleDecoderTimer; ///< closes the idle decoders after a quiet spell
};

} // namespace kk::media
