// SPDX-License-Identifier: GPL-3.0-or-later
#include "compositing/tracking/camera/CameraTrackRunner.h"

#include <QtConcurrent/QtConcurrentRun>

namespace kk::camtrack {

CameraTrackRunner::CameraTrackRunner(QObject* parent)
    : QObject(parent)
{
    connect(&m_solveWatcher, &QFutureWatcher<SolveResult>::finished, this, [this] {
        if (!m_solving)
            return;
        m_solving = m_running = false;
        m_result = m_solveWatcher.result();
        emit solved();
    });
}

CameraTrackRunner::~CameraTrackRunner()
{
    ++m_generation;
    if (m_stepWatcher)
        m_stepWatcher->disconnect();
    if (m_cancel)
        m_cancel->store(true);
    m_solveWatcher.disconnect();
    m_solveWatcher.waitForFinished(); // the worker reports to this object
}

int64_t CameraTrackRunner::frameOf(int64_t step) const
{
    const int64_t n = m_run->job.frames;
    return step < n ? step : 2 * (n - 1) - step;
}

bool CameraTrackRunner::track(FeatureJob job)
{
    if (m_running || !job.source || job.frames < 2)
        return false;
    m_run = std::make_shared<Run>(Run {std::move(job), FeatureTracker()});
    m_run->tracker = FeatureTracker(m_run->job.features);
    m_pending.clear();
    m_requested = m_done = 0;
    m_running = true;
    ++m_generation;
    emit progress(0);
    requestFrame();
    requestFrame();
    nextStep();
    return true;
}

void CameraTrackRunner::requestFrame()
{
    // Steps 0 .. n - 1 go forward, n .. 2n - 2 come back.
    if (m_requested > 2 * (m_run->job.frames - 1))
        return;
    const int64_t frame = frameOf(m_requested++);
    auto picture = std::make_shared<std::future<RenderedFramePtr>>(m_run->job.source(frame));
    std::shared_ptr<std::future<RenderedFramePtr>> mask;
    if (m_run->job.exclude)
        mask = std::make_shared<std::future<RenderedFramePtr>>(m_run->job.exclude(frame));
    m_pending.emplace_back(picture, mask);
}

void CameraTrackRunner::nextStep()
{
    if (m_pending.empty()) {
        m_tracks = m_run->tracker.tracks(m_run->job.minLength);
        finishTracking(true);
        return;
    }
    const auto [picture, mask] = m_pending.front();
    m_pending.pop_front();
    requestFrame();
    const std::shared_ptr<Run> run = m_run;
    const int64_t step = m_done, frame = frameOf(step);
    if (m_stepWatcher)
        m_stepWatcher->deleteLater();
    m_stepWatcher = new QFutureWatcher<bool>(this);
    const quint64 generation = m_generation;
    connect(m_stepWatcher, &QFutureWatcher<bool>::finished, this, [this, generation] {
        if (generation != m_generation)
            return;
        if (!m_stepWatcher->result()) {
            finishTracking(false);
            return;
        }
        ++m_done;
        emit progress(int(100 * m_done / (2 * m_run->job.frames - 1)));
        nextStep();
    });
    m_stepWatcher->setFuture(QtConcurrent::run([run, picture, mask, step, frame] {
        const RenderedFramePtr rendered = picture->get();
        if (!rendered || !rendered->ok || rendered->image.isNull())
            return false;
        const tracking::GrayImage gray = tracking::grayFromImage(rendered->image);
        tracking::GrayImage leaveOut;
        if (mask) {
            const RenderedFramePtr m = mask->get();
            if (m && m->ok && !m->image.isNull())
                leaveOut = tracking::grayFromImage(m->image);
        }
        if (step < run->job.frames)
            run->tracker.addFrame(gray, leaveOut.isEmpty() ? nullptr : &leaveOut);
        else
            run->tracker.addEarlierFrame(int(frame), gray, leaveOut.isEmpty() ? nullptr : &leaveOut);
        return true;
    }));
}

void CameraTrackRunner::finishTracking(bool ok)
{
    ++m_generation;
    m_running = false;
    m_pending.clear();
    emit tracked(ok);
}

bool CameraTrackRunner::solve(TrackSet tracks, SolveOptions options)
{
    if (m_running)
        return false;
    m_cancel = std::make_shared<std::atomic_bool>(false);
    options.cancel = m_cancel.get();
    options.progress = [this](int percent) {
        QMetaObject::invokeMethod(this, [this, percent] {
            if (m_solving)
                emit progress(percent);
        }, Qt::QueuedConnection);
    };
    m_running = m_solving = true;
    const auto cancel = m_cancel;
    m_solveWatcher.setFuture(QtConcurrent::run(
        [tracks = std::move(tracks), options, cancel] { return solveCamera(tracks, options); }));
    return true;
}

void CameraTrackRunner::cancel()
{
    if (!m_running)
        return;
    if (m_solving) {
        m_cancel->store(true); // solved() follows with status Cancelled
        return;
    }
    finishTracking(false);
}

} // namespace kk::camtrack
