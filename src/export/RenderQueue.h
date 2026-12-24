// SPDX-License-Identifier: GPL-3.0-or-later
// RenderQueue — the Deliver page's render queue: jobs (settings + timeline snapshot) run one
// after another on a background thread while the user keeps editing.
#pragma once

#include "export/ExportJob.h"

#include <QList>
#include <QObject>
#include <QString>

#include <atomic>
#include <memory>

class QThread;

namespace kk {

class Compositor;
namespace remote {
struct Task;
}

/// Sequential background render queue.
///
/// Jobs snapshot the timeline and media table when they are added, so later edits do not
/// change a queued render. "Render All" (startAll()) runs every queued job in order on one
/// worker thread; progress arrives through jobChanged() at most every kProgressIntervalMs.
/// The queue owns one Compositor for exporting (created on first use, on the GUI thread),
/// separate from any viewer so previews do not wait behind export frames.
///
/// Thread-safety: GUI thread only (signals are emitted on the GUI thread).
class RenderQueue : public QObject
{
    Q_OBJECT
public:
    /// Throttle of progress notifications.
    static constexpr int kProgressIntervalMs = 100;

    /// Life cycle of a job.
    enum class Status {
        Queued,
        Rendering,
        Done,
        Failed,
        Cancelled
    };

    /// One job as shown in the queue.
    struct Job
    {
        quint64 id = 0;
        QString name; ///< "Timeline 1 — clip.mp4"
        ExportSettings settings;
        std::shared_ptr<const TimelineData> timeline;
        std::shared_ptr<const MediaPathMap> media;
        /// Proxy / optimized media to render with (Deliver "Use proxy media"); nullptr =
        /// camera originals (the default).
        std::shared_ptr<const ProxyMap> proxies;
        Status status = Status::Queued;
        /// Set: the job renders on another computer (RemoteRender), not here.
        std::shared_ptr<const remote::Task> remoteTask;
        ExportProgress progress;
        ExportResult result; ///< valid once finished
        bool resumable = true; ///< false: an "individual clips" job
        bool paused = false; ///< pause() was called
        /// Video kept of a stopped render (spec 338): folder, owner token, frames.
        QString partsFolder;
        QString partsToken;
        int64_t framesKept = 0;
        int64_t keepBefore = -1; ///< rewind(): the frame to go back to
    };

    explicit RenderQueue(QObject* parent = nullptr);
    /// Cancels a running job and waits for its thread.
    ~RenderQueue() override;

    /// Adds a job (Queued). @return its id.
    quint64 addJob(const QString& name, const ExportSettings& settings,
        std::shared_ptr<const TimelineData> timeline, std::shared_ptr<const MediaPathMap> media,
        std::shared_ptr<const ProxyMap> proxies = nullptr);
    /// Uses @p compositor (owned by the caller, must outlive the queue) instead of creating
    /// one; lets background queues (proxies, render cache) share a single render thread.
    void setCompositor(Compositor* compositor) { m_external = compositor; }
    /// Renders of this queue can be paused, taken back and continued (spec 338; the Deliver
    /// page's queue). Off by default: a cancelled render leaves nothing behind.
    void setResumable(bool resumable) { m_resumable = resumable; }
    /// Job @p id renders with @p task on another computer: it cannot be paused or taken back.
    void setRemote(quint64 id, std::shared_ptr<const remote::Task> task);
    /// Job @p id is not resumable ("individual clips").
    void setJobNotResumable(quint64 id);
    /// Pauses the rendering job @p id (no more frames are rendered until resume()).
    void pause(quint64 id);
    void resume(quint64 id);
    /// True if a stopped or failed job @p id has video to go on from.
    [[nodiscard]] static bool canContinue(const Job& job);
    /// True if job @p id can be taken back: paused or stopped, with kept video.
    [[nodiscard]] static bool canRewind(const Job& job);
    /// Goes on with a paused job, or renders a stopped one again from what was kept.
    void continueJob(quint64 id);
    /// Takes a paused or stopped job back to range-relative frame @p frame, gives it a new
    /// timeline snapshot and continues. @return empty, or why it cannot (the job is unchanged).
    QString rewind(quint64 id, int64_t frame, std::shared_ptr<const TimelineData> timeline,
        std::shared_ptr<const MediaPathMap> media,
        std::shared_ptr<const ProxyMap> proxies = nullptr);
    /// Background queue (proxies, render cache): jobs run at a lower nice value, so playback
    /// and the editor keep their cores while a job runs; an idle machine renders at full speed.
    void setBackground(bool background) { m_background = background; }
    /// Replaces the name, settings, timeline snapshot, media and proxies of job @p id (Resolve's
    /// "Update Job" after editing a job); a finished job is queued again. @return false if the
    /// job renders or is unknown.
    bool updateJob(quint64 id, const QString& name, const ExportSettings& settings,
        std::shared_ptr<const TimelineData> timeline, std::shared_ptr<const MediaPathMap> media,
        std::shared_ptr<const ProxyMap> proxies = nullptr);
    /// Removes a job that is not rendering. @return false if it is rendering or unknown.
    bool removeJob(quint64 id);
    /// Starts rendering every queued job, one after another.
    void startAll();
    /// Renders just job @p id (if queued), then stops.
    void start(quint64 id);
    /// Cancels job @p id: a running job stops (partial output removed), a queued one is
    /// marked Cancelled.
    void cancel(quint64 id);
    /// Cancels the running job and stops processing the queue.
    void stop();
    /// Removes every Done/Failed/Cancelled job.
    void clearFinished();

    /// All jobs in queue order.
    [[nodiscard]] const QList<Job>& jobs() const { return m_jobs; }
    /// Job by id, or nullptr.
    [[nodiscard]] const Job* job(quint64 id) const;
    /// True while a job renders.
    [[nodiscard]] bool isRunning() const { return m_thread != nullptr; }
    /// Human-readable status ("Queued", "Rendering 42%", ...).
    [[nodiscard]] static QString statusText(const Job& job);

    /// Blocks (processing events) until no job runs; for tests and the CLI. @return false on
    /// timeout.
    bool waitForIdle(int timeoutMs);

Q_SIGNALS:
    void jobAdded(quint64 id);
    void jobRemoved(quint64 id);
    /// Status or progress of a job changed.
    void jobChanged(quint64 id);
    /// A job finished (ok, failed or cancelled).
    void jobFinished(quint64 id, bool ok);
    /// The queue started or stopped rendering.
    void runningChanged(bool running);

private:
    Job* findJob(quint64 id);
    void startNext();
    void startJob(Job& job);
    void startRemoteJob(Job& job);
    void cancelRunning();
    static void discardParts(const Job& job);
    void onProgress(quint64 id, const ExportProgress& progress);
    void onFinished(quint64 id, const ExportResult& result);

    QList<Job> m_jobs;
    quint64 m_nextId = 1;
    bool m_processAll = false; ///< continue with the next queued job after one finishes
    quint64 m_onlyJob = 0; ///< start(id): render only this one
    QThread* m_thread = nullptr; ///< worker of the running job
    std::shared_ptr<ExportJob> m_running;
    std::shared_ptr<std::atomic<bool>> m_remoteCancel; ///< set while a remote job runs
    quint64 m_runningId = 0;
    std::unique_ptr<Compositor> m_compositor;
    Compositor* m_external = nullptr; ///< setCompositor()
    bool m_background = false; ///< setBackground()
    bool m_resumable = false; ///< setResumable()
    quint64 m_rewinding = 0; ///< the running job restarts as soon as it stops
};

} // namespace kk
