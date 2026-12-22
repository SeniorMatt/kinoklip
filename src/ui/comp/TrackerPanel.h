// SPDX-License-Identifier: GPL-3.0-or-later
// TrackerPanel — the Tracker and Planar Tracker nodes' controls in the Compositing Inspector: track
// backward, stop, track forward, a progress bar and a status line; runs the tracking and stores the
// result in the node.
#pragma once

#include "compositing/tracking/PlanarLayers.h"
#include "compositing/tracking/TrackerRunner.h"

#include <QPointer>
#include <QWidget>

class QComboBox;
class QLabel;
class QProgressBar;
class QToolButton;

namespace kk {

struct AppContext;
class CompSession;

/// The panel is created once by the CompInspector and moved into the parameter area whenever a
/// Tracker node is shown, so a track keeps running while another node is selected.
///
/// **Flow.** Track Forward / Backward starts a TrackerRunner at the playhead: the point is
/// where the node's X / Y are at that frame; the pictures are the node's tracking source (or its
/// input) rendered by the playback engine (PlaybackEngine::renderCompositionNode(), the same
/// path as the viewers). The playhead follows the tracking. When the run ends (done, stopped,
/// lost) the positions found are stored in the node as keyframes in ONE undo step
/// (tracking::storeTrack()). Opening another clip stops the run and drops the result.
///
/// Thread-safety: GUI thread only.
class TrackerPanel : public QWidget
{
    Q_OBJECT
public:
    TrackerPanel(AppContext& ctx, CompSession* session, QWidget* parent = nullptr);

    /// The Tracker or Planar Tracker node shown (0 = none).
    void setNode(quint64 nodeId);
    /// Starts tracking the shown node from the playhead; false if it cannot start (no picture
    /// to track, no engine, nothing to track in that direction, locked node). The reason is in
    /// statusText().
    bool track(bool forward);
    void stop();
    /// Planar Tracker (spec 348): analyses the whole clip forward and backward, every shape layer
    /// from the frame it was drawn on (without shapes: the surface from the playhead).
    bool analyze();
    /// Planar Tracker: removes the active shape layer, or moves it up (-1) or down (+1).
    void removeLayer();
    void moveLayer(int by);
    [[nodiscard]] bool isRunning() const { return m_runner.isRunning() || !m_passes.isEmpty(); }
    [[nodiscard]] QString statusText() const;
    [[nodiscard]] tracking::TrackerRunner* runner() { return &m_runner; }

    // Widgets (tests).
    [[nodiscard]] QToolButton* backwardButton() const { return m_backward; }
    [[nodiscard]] QToolButton* stopButton() const { return m_stop; }
    [[nodiscard]] QToolButton* forwardButton() const { return m_forward; }
    [[nodiscard]] QProgressBar* progressBar() const { return m_bar; }
    [[nodiscard]] QToolButton* analyzeButton() const { return m_analyze; }
    [[nodiscard]] QToolButton* drawShapeButton() const { return m_draw; }

private:
    void updateState();
    /// The job every run of the shown node shares (pictures, mask, settings), for the frames
    /// @p first to @p last; false (with the reason in the status line) if it cannot run.
    bool prepareJob(tracking::TrackJob& job, int64_t first, int64_t last);
    void startPass();
    void finishAnalysis(const QString& status);
    void onFinished(tracking::TrackOutcome outcome, const QString& reason);
    void setStatus(const QString& text);

    AppContext& m_ctx;
    QPointer<CompSession> m_session;
    tracking::TrackerRunner m_runner;
    quint64 m_node = 0; ///< node shown
    quint64 m_runNode = 0; ///< node being tracked
    int64_t m_runStart = 0;
    int m_runPattern = 1; ///< the Tracker pattern being tracked (1-based)
    bool m_discard = false;
    /// One direction of an analysis: a layer (-1: the surface itself) from its frame.
    struct Pass
    {
        int layer = -1;
        int64_t first = 0;
        int64_t last = 0;
    };
    QVector<Pass> m_passes; ///< still to run, the running one first
    tracking::PlanarLayers m_layers; ///< with what the passes found so far
    std::vector<tracking::TrackSample> m_surfaceSamples;
    int64_t m_done = 0; ///< frames of the passes already run
    int64_t m_allFrames = 0;
    QString m_analysisProblem; ///< a pass that lost its plane
    QToolButton* m_backward = nullptr;
    QToolButton* m_stop = nullptr;
    QToolButton* m_forward = nullptr;
    QToolButton* m_clear = nullptr;
    QProgressBar* m_bar = nullptr;
    QLabel* m_status = nullptr;
    QWidget* m_planar = nullptr; ///< the Planar Tracker's rows
    QToolButton* m_analyze = nullptr;
    QToolButton* m_draw = nullptr;
    QComboBox* m_layer = nullptr;
    QToolButton* m_up = nullptr;
    QToolButton* m_down = nullptr;
    QToolButton* m_remove = nullptr;
};

} // namespace kk
