// SPDX-License-Identifier: GPL-3.0-or-later
// TrackerRunner — follows one point (or one plane, see TrackJob::planar) through a range of comp
// frames, off the UI thread, and reports every position as it is found. The pictures come from a
// FrameSource the caller supplies (the Compositing page gives it the playback engine's
// renderCompositionNode(), so there is no second decode path); this class knows nothing about nodes
// or the project.
#pragma once

#include "compositing/tracking/MeshTracker.h"
#include "compositing/tracking/PlanarTracker.h"
#include "compositing/tracking/PointTracker.h"
#include "compositing/tracking/Preprocess.h"
#include "render/RenderTypes.h"

#include <QFutureWatcher>
#include <QObject>

#include <array>
#include <cstdint>
#include <deque>
#include <functional>
#include <future>
#include <memory>
#include <vector>

namespace kk::tracking {

/// One tracked position. Normalised frame coordinates like the node parameters: u from the
/// left, v from the BOTTOM (0.5, 0.5 = the middle of the picture).
struct TrackSample
{
    int64_t frame = 0; ///< comp frame
    double u = 0.5;
    double v = 0.5;
    double correlation = 1.0; ///< quality of the match, -1..1 (1 at the start frame)
    /// Planar jobs: the region's corners (top-left, top-right, bottom-right, bottom-left) as
    /// u0, v0, u1, v1, ... in the same normalised coordinates; u, v is then the region's centre.
    std::array<double, 8> corners {};
    bool planar = false;
    /// Mesh jobs: the grid points as u0, v0, u1, v1, ... (row by row), same coordinates.
    std::vector<double> mesh;
};

/// What to track.
struct TrackJob
{
    /// Frames from firstFrame to lastFrame inclusive, in that order (lastFrame < firstFrame
    /// tracks backwards). The point is at (startU, startV) on firstFrame.
    int64_t firstFrame = 0;
    int64_t lastFrame = 0;
    double startU = 0.5;
    double startV = 0.5;
    /// Planar tracking: follow the region with these corners (top-left, top-right, bottom-right,
    /// bottom-left, u0, v0, u1, v1, ...) on firstFrame instead of a point. patternFraction is then
    /// the side of a patch and searchFraction the side of the box a patch may move in.
    bool planar = false;
    std::array<double, 8> startCorners {};
    /// Mesh tracking (Surface Tracker): follow a grid of meshCols x meshRows points, given on
    /// firstFrame as u0, v0, u1, v1, ... row by row. patternFraction is the side of a point's
    /// pattern, searchFraction the side of its search box; meshSmoothing is MeshSettings::smoothing.
    bool mesh = false;
    int meshCols = 0;
    int meshRows = 0;
    std::vector<double> startMesh;
    double meshSmoothing = 0.5;
    /// Box sides as a fraction of the picture width (resolution independent).
    double patternFraction = 0.05;
    double searchFraction = 0.15;
    double minCorrelation = 0.6;
    /// Planar jobs: what the plane may do (PlanarSettings).
    bool allowScale = true, allowRotation = true, allowShear = true, allowPerspective = true;
    /// Planar jobs that follow a spline layer (spec 348): white where the layer is visible on
    /// @p frame when the plane moved by @p motion since the first frame (both in the pictures'
    /// pixels). Called on the worker thread, so it must own what it reads.
    std::function<QImage(int64_t frame, const Homography& motion, QSize size)> shapeMask;
    /// What the matcher sees (channel, Normalize, levels, threshold, invert, blur; spec 269). The
    /// default leaves the picture alone, so a job without it tracks as before.
    Preprocess preprocess;
    /// The picture of a comp frame. Called on the thread that calls start(); the returned
    /// future may be waited on from any thread. A frame that is not ok ends the run (Failed).
    std::function<std::future<RenderedFramePtr>(int64_t frame)> source;
    /// Planar jobs: the Track Mask picture of a comp frame (same size as `source`'s pictures;
    /// white = track here). Empty = no mask. A mask frame that is not ok counts as "no mask".
    std::function<std::future<RenderedFramePtr>(int64_t frame)> maskSource;
};

enum class TrackOutcome {
    Finished, ///< every frame of the range was tracked
    Stopped, ///< stop() was called
    Lost, ///< the pattern could not be found in a frame (the frames before it were tracked)
    Failed ///< a picture could not be produced
};

/// Runs one TrackJob at a time. Each frame is one background step (wait for the picture,
/// grey conversion, matching); the next picture is already being rendered meanwhile.
/// Thread-safety: GUI thread only (signals are delivered there).
class TrackerRunner : public QObject
{
    Q_OBJECT
public:
    explicit TrackerRunner(QObject* parent = nullptr);
    ~TrackerRunner() override;

    /// Starts @p job (a run in progress is stopped first). False if the job is empty.
    bool start(TrackJob job);
    /// Ends the run after the frame in progress; the samples so far stay available.
    void stop();
    [[nodiscard]] bool isRunning() const { return m_running; }
    /// The positions found by the latest run, in the order they were found.
    [[nodiscard]] const std::vector<TrackSample>& samples() const { return m_samples; }
    /// Number of frames of the latest job.
    [[nodiscard]] int64_t totalFrames() const { return m_total; }

signals:
    /// Frame @p sample.frame was tracked.
    void sampleReady(const kk::tracking::TrackSample& sample);
    /// @p done of @p total frames are tracked.
    void progress(int done, int total);
    /// The run ended. @p reason is a short sentence for the user (empty for Finished/Stopped).
    void finished(kk::tracking::TrackOutcome outcome, const QString& reason);

private:
    /// What one background step returns.
    struct Step
    {
        TrackOutcome outcome = TrackOutcome::Finished;
        QString reason;
        TrackSample sample;
    };
    /// State the background steps share; steps of one run never overlap in time.
    struct Run
    {
        TrackJob job;
        PointTracker tracker;
        PlanarTracker planarTracker;
        MeshTracker meshTracker;
        Homography motion; ///< of the plane, up to the latest frame
    };

    /// One background step of a mesh job (reset on the first frame, track on the others).
    static void runMesh(Run& run, const GrayImage& gray, bool first, Step& step);
    /// One background step of a planar job (reset on the first frame, track on the others).
    static void runPlanar(
        Run& run, const GrayImage& gray, const GrayImage* mask, bool first, Step& step);
    void requestFrame();
    void launchStep();
    void onStepDone(quint64 generation);
    void end(TrackOutcome outcome, const QString& reason);

    std::shared_ptr<Run> m_run;
    std::deque<std::pair<int64_t, std::shared_ptr<std::future<RenderedFramePtr>>>> m_pending;
    std::deque<std::shared_ptr<std::future<RenderedFramePtr>>> m_pendingMask; ///< parallel to m_pending
    QFutureWatcher<Step>* m_watcher = nullptr;
    std::vector<TrackSample> m_samples;
    int64_t m_nextToRequest = 0;
    int64_t m_total = 0;
    quint64 m_generation = 0;
    bool m_running = false;
};

} // namespace kk::tracking

Q_DECLARE_METATYPE(kk::tracking::TrackSample)
