// SPDX-License-Identifier: GPL-3.0-or-later
// ExportJob — renders a timeline snapshot to a file: frames from the Compositor (2-3 requests
// in flight, PBO readback), audio from an AudioMixer, encoding with libavcodec and muxing with
// libavformat. Blocking run() for a worker thread; progress callback; cancel from any thread.
#pragma once

#include "export/ExportSettings.h"
#include "render/RenderTypes.h"

#include <QString>
#include <QStringList>

#include <atomic>
#include <cstdint>
#include <functional>
#include <limits>
#include <memory>

namespace kk {

class Compositor;
struct TimelineData;

/// Progress of a running job.
struct ExportProgress
{
    int64_t framesDone = 0; ///< frames encoded so far
    int64_t totalFrames = 0; ///< frames in the render range
    double fps = 0.0; ///< current speed (frames per second, sliding window of ~1 s)
    double elapsedSeconds = 0.0;
    double etaSeconds = -1.0; ///< estimated remaining time; < 0 while unknown
    bool memoryLow = false; ///< paused: the machine is nearly out of memory (resumes by itself)

    /// 0..1 completion.
    [[nodiscard]] double fraction() const
    {
        return totalFrames > 0 ? double(framesDone) / double(totalFrames) : 0.0;
    }
};

/// Outcome of ExportJob::run().
struct ExportResult
{
    bool ok = false;
    bool cancelled = false; ///< cancel() was called; partial output was removed
    QString error; ///< user-readable reason when !ok && !cancelled
    QString outputPath; ///< the file (or the sequence pattern) that was written
    QStringList files; ///< every file written (one for movies, N for sequences)
    QString videoEncoder; ///< libavcodec encoder used ("h264_vaapi", ...), empty if none
    EncoderBackend videoBackend = EncoderBackend::Software;
    /// The video encoding failed (not the muxer, the audio or a cancel); with a hardware encoder
    /// run() then renders again with the software encoder.
    bool videoEncodeFailed = false;
    /// Set when the render succeeded with the software encoder after the hardware encoder
    /// failed: what happened, for the user ("h264_vaapi failed (...); rendered with libx264").
    QString fallbackNote;
    int64_t frames = 0; ///< frames written
    /// Normalize audio to (spec 134): the integrated loudness measured before rendering (LUFS)
    /// and the gain applied (dB); NaN / 0 when normalizing was off or the mix was silent.
    double audioMeasuredLufs = std::numeric_limits<double>::quiet_NaN();
    double audioGainDb = 0.0;
    bool audioLimited = false; ///< the true peak ceiling needed the limiter
    /// Loudness of the mix after the gain and limiter, re-measured before rendering (LUFS);
    /// NaN when normalizing was off.
    double audioResultLufs = std::numeric_limits<double>::quiet_NaN();
    /// Normalize audio to could not land within 0.5 LU of the target under the true peak ceiling.
    bool audioTargetMissed = false;
    /// Heavy limiting was needed (more than 6 dB off a peak) to reach the target.
    bool audioHeavyLimiting = false;
    /// User-readable note (translated) about the two cases above; empty when all is well.
    QString audioNotice;
    double seconds = 0.0; ///< wall-clock time of the job
    /// Average speed in frames per second (frames / seconds).
    [[nodiscard]] double averageFps() const { return seconds > 0 ? double(frames) / seconds : 0.0; }
};

/// One render job (docs/archive/plan.md §5.6).
///
/// Pipeline: run() keeps up to kFramesInFlight Compositor::renderAsync() requests queued (the
/// render thread renders frame N+1 while frame N is read back and encoded here), converts
/// each RGBA frame to the encoder's pixel format (VideoEncoder), mixes the audio that belongs
/// to the frame (AudioMixer, 48 kHz) and hands both to the interleaving muxer (MediaWriter).
/// Video pts = frame index from the range start (time base 1/fps, exactly the timeline
/// rate, no retiming); audio pts = sample index at the output rate, starting at the same
/// instant, so A/V sync is exact by construction.
///
/// Hardware encoders: EncoderCatalog::candidates() lists working encoders; if opening one at
/// the real size fails (e.g. resolution limits), the next one (finally software) is used.
///
/// Thread-safety: run() blocks; call it from a worker thread (or the main thread of a CLI
/// tool) — never from the Compositor's render thread. cancel() and isCancelled() may be
/// called from any thread. The Compositor must outlive run().
class ExportJob
{
public:
    /// Requests kept queued in the compositor (2-3 lets readback overlap rendering).
    static constexpr int kFramesInFlight = 3;

    /// The log line of a finished render ("rendered 450 frames to x_%05d.png in ..."). The path
    /// goes in as an argument of one multi-arg call so a "%05d" in it is not substituted.
    [[nodiscard]] static QString summaryLine(const ExportResult& result, OutputKind kind);

    /// True if an export converts to YUV on the GPU for a compositor described as
    /// @p backendDescription (Compositor::backendDescription()). Software GL (llvmpipe, softpipe,
    /// swrast) converts on the CPU: its GPU path produced files that differed from the CPU path
    /// in CI (rarely, from the second frame on) and is not faster there.
    /// KINOKLIP_EXPORT_GPU_YUV=0 turns the GPU conversion off, =1 turns it on for any renderer.
    [[nodiscard]] static bool gpuYuvAllowed(const QString& backendDescription);

    using ProgressCallback = std::function<void(const ExportProgress&)>;

    /// @p timeline and @p media are immutable snapshots taken when the job was queued.
    ExportJob(ExportSettings settings, std::shared_ptr<const TimelineData> timeline,
        std::shared_ptr<const MediaPathMap> media);
    ~ExportJob();
    ExportJob(const ExportJob&) = delete;
    ExportJob& operator=(const ExportJob&) = delete;

    /// The compositor used for video (required when settings().hasVideo()).
    void setCompositor(Compositor* compositor) { m_compositor = compositor; }
    /// Renders with proxy / optimized media instead of the camera originals (Deliver's "Use
    /// proxy media" option; the default, nullptr, always renders the originals).
    void setProxies(std::shared_ptr<const ProxyMap> proxies) { m_proxies = std::move(proxies); }

    /// Renders the whole range. @p progress is called on the calling thread after every
    /// frame (keep it cheap; throttle UI updates yourself). On error or cancel every file
    /// written by this job is deleted.
    [[nodiscard]] ExportResult run(const ProgressCallback& progress = {});

    /// Requests cancellation; run() returns soon after with cancelled = true.
    void cancel() { m_cancel.store(true, std::memory_order_relaxed); }
    /// True once cancel() was called.
    [[nodiscard]] bool isCancelled() const { return m_cancel.load(std::memory_order_relaxed); }

    /// The job's settings.
    [[nodiscard]] const ExportSettings& settings() const { return m_settings; }
    /// The timeline snapshot.
    [[nodiscard]] const std::shared_ptr<const TimelineData>& timeline() const { return m_timeline; }

private:
    ExportResult runStill();
    ExportResult runStreams(const ProgressCallback& progress);

    ExportSettings m_settings;
    std::shared_ptr<const TimelineData> m_timeline;
    std::shared_ptr<const MediaPathMap> m_media;
    std::shared_ptr<const ProxyMap> m_proxies;
    Compositor* m_compositor = nullptr;
    std::atomic<bool> m_cancel {false};
};

} // namespace kk
