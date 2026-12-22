// SPDX-License-Identifier: GPL-3.0-or-later
// CameraTrackRunner — the background side of the Camera Tracker: follows the features through
// every frame (forward, then backward) and solves the camera, both off the UI thread with
// progress and cancel. Like TrackerRunner it gets its pictures from the caller and knows
// nothing about nodes.
#pragma once

#include "compositing/tracking/camera/CameraSolver.h"
#include "compositing/tracking/camera/FeatureTracker.h"
#include "render/RenderTypes.h"

#include <QFutureWatcher>
#include <QObject>

#include <deque>
#include <future>
#include <memory>

namespace kk::camtrack {

struct FeatureJob
{
    int64_t frames = 0; ///< comp frames 0 .. frames - 1
    int features = 300;
    int minLength = 8;
    /// The picture of a comp frame, and of the mask of things to leave out (may be empty).
    std::function<std::future<RenderedFramePtr>(int64_t frame)> source, exclude;
};

/// Thread-safety: GUI thread only (signals are delivered there).
class CameraTrackRunner : public QObject
{
    Q_OBJECT
public:
    explicit CameraTrackRunner(QObject* parent = nullptr);
    ~CameraTrackRunner() override;

    bool track(FeatureJob job);
    bool solve(TrackSet tracks, SolveOptions options);
    void cancel();
    [[nodiscard]] bool isRunning() const { return m_running; }
    [[nodiscard]] const TrackSet& trackResult() const { return m_tracks; }
    [[nodiscard]] const SolveResult& solveResult() const { return m_result; }

signals:
    void progress(int percent);
    /// @p ok false: cancelled or a picture could not be made.
    void tracked(bool ok);
    /// status Cancelled when cancelled.
    void solved();

private:
    struct Run
    {
        FeatureJob job;
        FeatureTracker tracker;
    };
    void requestFrame();
    void nextStep();
    [[nodiscard]] int64_t frameOf(int64_t step) const;
    void finishTracking(bool ok);

    std::shared_ptr<Run> m_run;
    std::deque<std::pair<std::shared_ptr<std::future<RenderedFramePtr>>,
        std::shared_ptr<std::future<RenderedFramePtr>>>> m_pending;
    QFutureWatcher<bool>* m_stepWatcher = nullptr;
    QFutureWatcher<SolveResult> m_solveWatcher;
    std::shared_ptr<std::atomic_bool> m_cancel;
    TrackSet m_tracks;
    SolveResult m_result;
    int64_t m_requested = 0;
    int64_t m_done = 0;
    quint64 m_generation = 0;
    bool m_running = false;
    bool m_solving = false;
};

} // namespace kk::camtrack
