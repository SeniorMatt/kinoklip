// SPDX-License-Identifier: GPL-3.0-or-later
// RenderQueue — job bookkeeping on the GUI thread, rendering on a worker QThread.
#include "export/RenderQueue.h"

#include "export/RemoteRender.h"

#include "core/MemoryReport.h"
#include "core/ThreadNice.h"
#include "export/ExportLog.h"
#include "core/TimelineData.h"
#include "export/EdlExport.h"
#include "export/RenderParts.h"
#include "render/Compositor.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QPointer>
#include <QThread>

#include <cmath>
#include <utility>

namespace kk {

RenderQueue::RenderQueue(QObject* parent)
    : QObject(parent)
{ }

RenderQueue::~RenderQueue()
{
    m_processAll = false;
    cancelRunning();
    if (m_thread) {
        m_thread->wait();
        delete m_thread;
        m_thread = nullptr;
    }
}

quint64 RenderQueue::addJob(const QString& name, const ExportSettings& settings,
    std::shared_ptr<const TimelineData> timeline, std::shared_ptr<const MediaPathMap> media,
    std::shared_ptr<const ProxyMap> proxies)
{
    Job job;
    job.proxies = std::move(proxies);
    job.id = m_nextId++;
    job.name = name;
    job.settings = settings;
    job.timeline = std::move(timeline);
    job.media = std::move(media);
    m_jobs.push_back(job);
    Q_EMIT jobAdded(job.id);
    return job.id;
}

bool RenderQueue::updateJob(quint64 id, const QString& name, const ExportSettings& settings,
    std::shared_ptr<const TimelineData> timeline, std::shared_ptr<const MediaPathMap> media,
    std::shared_ptr<const ProxyMap> proxies)
{
    Job* job = findJob(id);
    if (!job || job->status == Status::Rendering)
        return false;
    if (job->settings.outputPath != settings.outputPath) {
        discardParts(*job);
        job->partsFolder.clear();
        job->partsToken.clear();
        job->framesKept = 0;
    }
    job->keepBefore = -1;
    job->remoteTask.reset(); // it holds the project of before; the page sets it again
    job->name = name;
    job->settings = settings;
    job->timeline = std::move(timeline);
    job->media = std::move(media);
    job->proxies = std::move(proxies);
    job->status = Status::Queued;
    job->progress = {};
    job->result = {};
    Q_EMIT jobChanged(id);
    return true;
}

bool RenderQueue::removeJob(quint64 id)
{
    for (int i = 0; i < m_jobs.size(); ++i) {
        if (m_jobs[i].id == id) {
            if (m_jobs[i].status == Status::Rendering) {
                return false;
            }
            discardParts(m_jobs[i]);
            m_jobs.removeAt(i);
            Q_EMIT jobRemoved(id);
            return true;
        }
    }
    return false;
}

RenderQueue::Job* RenderQueue::findJob(quint64 id)
{
    for (Job& job : m_jobs) {
        if (job.id == id) {
            return &job;
        }
    }
    return nullptr;
}

const RenderQueue::Job* RenderQueue::job(quint64 id) const
{
    for (const Job& job : m_jobs) {
        if (job.id == id) {
            return &job;
        }
    }
    return nullptr;
}

void RenderQueue::startAll()
{
    m_processAll = true;
    m_onlyJob = 0;
    if (!m_thread) {
        startNext();
    }
}

void RenderQueue::start(quint64 id)
{
    if (m_thread) {
        return; // one job at a time; it will be picked up by startAll() later
    }
    m_processAll = false;
    m_onlyJob = id;
    startNext();
}

void RenderQueue::cancel(quint64 id)
{
    Job* job = findJob(id);
    if (!job) {
        return;
    }
    if (job->status == Status::Rendering && m_runningId == id) {
        if (m_rewinding == id)
            m_rewinding = 0;
        cancelRunning(); // onFinished() updates the status
    } else if (job->status == Status::Queued) {
        job->status = Status::Cancelled;
        Q_EMIT jobChanged(id);
    }
}

void RenderQueue::stop()
{
    m_processAll = false;
    m_rewinding = 0;
    cancelRunning();
}

void RenderQueue::cancelRunning()
{
    if (m_running) {
        m_running->cancel();
    }
    if (m_remoteCancel)
        m_remoteCancel->store(true);
}

void RenderQueue::setRemote(quint64 id, std::shared_ptr<const remote::Task> task)
{
    if (Job* job = findJob(id); job && job->status != Status::Rendering) {
        job->remoteTask = std::move(task);
        if (job->remoteTask) {
            job->resumable = false;
            //: a render job and the computer it renders on
            job->name = QCoreApplication::translate("kk::RenderQueue", "%1 (on %2)")
                            .arg(job->name, job->remoteTask->computer.name);
        }
        Q_EMIT jobChanged(id);
    }
}

void RenderQueue::clearFinished()
{
    for (int i = m_jobs.size() - 1; i >= 0; --i) {
        const Status s = m_jobs[i].status;
        if (s == Status::Done || s == Status::Failed || s == Status::Cancelled) {
            const quint64 id = m_jobs[i].id;
            discardParts(m_jobs[i]);
            m_jobs.removeAt(i);
            Q_EMIT jobRemoved(id);
        }
    }
}

void RenderQueue::setJobNotResumable(quint64 id)
{
    if (Job* job = findJob(id))
        job->resumable = false;
}

void RenderQueue::pause(quint64 id)
{
    Job* job = findJob(id);
    if (job && m_running && m_runningId == id && !job->paused) {
        job->paused = true;
        m_running->setPaused(true);
        Q_EMIT jobChanged(id);
    }
}

void RenderQueue::resume(quint64 id)
{
    Job* job = findJob(id);
    if (job && m_running && m_runningId == id && job->paused) {
        job->paused = false;
        m_running->setPaused(false);
        Q_EMIT jobChanged(id);
    }
}

bool RenderQueue::canContinue(const Job& job)
{
    return (job.status == Status::Cancelled || job.status == Status::Failed) && job.framesKept > 0;
}

bool RenderQueue::canRewind(const Job& job)
{
    return canContinue(job)
        || (job.status == Status::Rendering && job.paused && job.progress.resumable);
}

void RenderQueue::continueJob(quint64 id)
{
    Job* job = findJob(id);
    if (!job)
        return;
    if (job->status == Status::Rendering) {
        resume(id);
        return;
    }
    if (!canContinue(*job))
        return;
    job->status = Status::Queued;
    job->progress = {};
    job->result = {};
    Q_EMIT jobChanged(id);
    if (m_thread)
        m_processAll = true; // after the running one
    else
        start(id);
}

QString RenderQueue::rewind(quint64 id, int64_t frame, std::shared_ptr<const TimelineData> timeline,
    std::shared_ptr<const MediaPathMap> media, std::shared_ptr<const ProxyMap> proxies)
{
    Job* job = findJob(id);
    if (!job || !canRewind(*job) || !timeline)
        return QCoreApplication::translate("kk::RenderQueue", "This job cannot be taken back.");
    const QString blocker = ExportJob::resumeBlocker(job->settings, *job->timeline, *timeline);
    if (!blocker.isEmpty())
        return blocker;
    job->timeline = std::move(timeline);
    job->media = std::move(media);
    job->proxies = std::move(proxies);
    job->keepBefore = std::max<int64_t>(0, frame);
    if (job->status == Status::Rendering) {
        m_rewinding = id; // the paused run stops, then onFinished() starts it again
        m_running->cancel();
    } else {
        continueJob(id);
    }
    return {};
}

void RenderQueue::discardParts(const Job& job)
{
    exporter::RenderParts::discard(job.partsFolder, job.partsToken);
}

void RenderQueue::startNext()
{
    Job* next = nullptr;
    for (Job& job : m_jobs) {
        if (job.status == Status::Queued && (m_onlyJob == 0 || job.id == m_onlyJob)) {
            next = &job;
            break;
        }
    }
    if (!next) {
        m_processAll = false;
        m_onlyJob = 0;
        Q_EMIT runningChanged(false);
        return;
    }
    startJob(*next);
}

void RenderQueue::startRemoteJob(Job& next)
{
    const bool wasIdle = !m_thread;
    next.status = Status::Rendering;
    next.progress = {};
    next.paused = false;
    next.keepBefore = -1;
    m_runningId = next.id;
    m_remoteCancel = std::make_shared<std::atomic<bool>>(false);
    const quint64 id = next.id;
    QPointer<RenderQueue> self(this);
    m_thread = QThread::create([task = next.remoteTask, settings = next.settings,
                                   cancel = m_remoteCancel, id, self] {
        const ExportResult result = remote::render(
            *task, settings,
            [&](const ExportProgress& p) {
                QMetaObject::invokeMethod(
                    self,
                    [self, id, p] {
                        if (self)
                            self->onProgress(id, p);
                    },
                    Qt::QueuedConnection);
            },
            *cancel);
        QMetaObject::invokeMethod(
            self,
            [self, id, result] {
                if (self)
                    self->onFinished(id, result);
            },
            Qt::QueuedConnection);
    });
    m_thread->setObjectName(QStringLiteral("kk-remote-render"));
    m_thread->start();
    Q_EMIT jobChanged(id);
    if (wasIdle) {
        Q_EMIT runningChanged(true);
    }
}

void RenderQueue::startJob(Job& jobToStart)
{
    if (jobToStart.remoteTask) {
        startRemoteJob(jobToStart);
        return;
    }
    Job* next = &jobToStart;
    const bool wasIdle = !m_running;
    if (next->settings.hasVideo() && !m_compositor && !m_external) {
        m_compositor = std::make_unique<Compositor>(); // GUI thread (QOffscreenSurface)
    }
    next->status = Status::Rendering;
    next->progress = {};
    next->paused = false;
    m_runningId = next->id;
    m_running = std::make_shared<ExportJob>(next->settings, next->timeline, next->media);
    m_running->setCompositor(m_external ? m_external : m_compositor.get());
    m_running->setProxies(next->proxies);
    m_running->setResumable(m_resumable && next->resumable);
    m_running->setKeepBefore(std::exchange(next->keepBefore, -1));

    const quint64 id = next->id;
    std::shared_ptr<ExportJob> job = m_running;
    QPointer<RenderQueue> self(this);
    const bool background = m_background;
    m_thread = QThread::create([job, id, self, background] {
        if (background)
            yieldToOtherThreads(10);
        QElapsedTimer throttle;
        throttle.start();
        bool lastLow = false;
        bool lastPaused = false;
        bool first = true;
        const ExportResult result = job->run([&](const ExportProgress& p) {
            // Throttled hand-over to the GUI thread (queued call; dropped if the queue died).
            if (throttle.elapsed() < kProgressIntervalMs && p.framesDone < p.totalFrames
                && p.memoryLow == lastLow && p.paused == lastPaused && !first) {
                return;
            }
            first = false;
            lastPaused = p.paused;
            lastLow = p.memoryLow;
            throttle.restart();
            QMetaObject::invokeMethod(
                self,
                [self, id, p] {
                    if (self) {
                        self->onProgress(id, p);
                    }
                },
                Qt::QueuedConnection);
        });
        QMetaObject::invokeMethod(
            self,
            [self, id, result] {
                if (self) {
                    self->onFinished(id, result);
                }
            },
            Qt::QueuedConnection);
    });
    m_thread->setObjectName(QStringLiteral("kk-export"));
    m_thread->start(QThread::LowPriority); // the editor stays responsive
    Q_EMIT jobChanged(id);
    if (wasIdle) {
        Q_EMIT runningChanged(true);
    }
}

void RenderQueue::onProgress(quint64 id, const ExportProgress& progress)
{
    if (Job* job = findJob(id); job && job->status == Status::Rendering) {
        job->progress = progress;
        Q_EMIT jobChanged(id);
    }
}

void RenderQueue::onFinished(quint64 id, const ExportResult& result)
{
    if (m_thread) {
        m_thread->wait();
        delete m_thread;
        m_thread = nullptr;
    }
    m_running.reset();
    m_remoteCancel.reset();
    m_runningId = 0;
    const bool rewinding = std::exchange(m_rewinding, 0) == id;
    qCInfo(lcExport).noquote() << "memory after the render"
                               << (result.ok                 ? "(finished):"
                                          : result.cancelled ? "(cancelled):"
                                                             : "(failed):")
                               << memreport::oneLine()
                               << Compositor::liveStats().join(QLatin1Char(';'));
    if (Job* job = findJob(id)) {
        job->paused = false;
        // A run that failed before it opened the chunks (no encoder, say) keeps what was there.
        if (result.ok || !result.partsFolder.isEmpty()) {
            job->partsFolder = result.partsFolder;
            job->partsToken = result.partsToken;
            job->framesKept = result.framesKept;
        }
        if (rewinding && result.cancelled) {
            startJob(*job); // back to the frame chosen, with the new timeline
            return;
        }
        job->result = result;
        job->status = result.ok ? Status::Done
            : result.cancelled  ? Status::Cancelled
                                : Status::Failed;
        if (result.ok) {
            job->progress.framesDone = job->progress.totalFrames = result.frames;
            job->progress.etaSeconds = 0;
        }
        Q_EMIT jobChanged(id);
    }
    Q_EMIT jobFinished(id, result.ok);
    if (m_processAll) {
        startNext();
    } else {
        m_onlyJob = 0;
        Q_EMIT runningChanged(false);
    }
}

QString RenderQueue::statusText(const Job& job)
{
    auto tr = [](const char* text) { return QCoreApplication::translate("kk::RenderQueue", text); };
    switch (job.status) {
    case Status::Queued:
        return tr("Queued");
    case Status::Rendering: {
        if (job.progress.memoryLow)
            return tr("Paused: the computer is nearly out of memory. Close other programs; "
                      "the render goes on by itself.");
        const int percent = int(std::floor(job.progress.fraction() * 100));
        if (job.paused) {
            const Rational fps = job.timeline ? job.timeline->fps : Rational {25, 1};
            return tr("Paused at %1% (%2 rendered)")
                .arg(percent)
                .arg(edl::timecode(job.progress.framesDone, fps));
        }
        QString text = tr("Rendering %1%").arg(percent);
        if (!job.progress.note.isEmpty())
            text = job.progress.note + QLatin1Char(' ') + text;
        if (job.progress.fps > 0) {
            text += QStringLiteral(" · %1 fps").arg(job.progress.fps, 0, 'f', 1);
        }
        if (job.progress.etaSeconds >= 0) {
            const int eta = int(std::ceil(job.progress.etaSeconds));
            text += tr(" · %1:%2 left").arg(eta / 60).arg(eta % 60, 2, 10, QLatin1Char('0'));
        }
        return text;
    }
    case Status::Done: {
        const int secs = int(std::round(job.result.seconds));
        QString text = tr("Done in %1:%2 (%3 fps)")
                           .arg(secs / 60)
                           .arg(secs % 60, 2, 10, QLatin1Char('0'))
                           .arg(job.result.averageFps(), 0, 'f', 1);
        if (job.result.audioTargetMissed)
            text += tr(" · loudness target not reached");
        else if (job.result.audioHeavyLimiting)
            text += tr(" · heavy limiting");
        return text;
    }
    case Status::Failed:
        return tr("Failed: %1").arg(job.result.error);
    case Status::Cancelled:
        if (job.framesKept > 0) {
            const Rational fps = job.timeline ? job.timeline->fps : Rational {25, 1};
            return tr("Stopped (%1 kept)").arg(edl::timecode(job.framesKept, fps));
        }
        return tr("Cancelled");
    }
    return {};
}

bool RenderQueue::waitForIdle(int timeoutMs)
{
    QElapsedTimer timer;
    timer.start();
    while (m_thread || m_processAll) {
        if (timer.elapsed() > timeoutMs) {
            return false;
        }
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        QThread::msleep(2);
    }
    return true;
}

} // namespace kk
