// SPDX-License-Identifier: GPL-3.0-or-later
// CameraTrackerPanel — the Camera Tracker node's controls in the Compositing Inspector: Auto
// Track, Solve, the selected points (delete, ground plane, origin, scale), Export, and the
// result in plain words.
#pragma once

#include "compositing/tracking/camera/CameraData.h"
#include "compositing/tracking/camera/CameraTrackRunner.h"

#include <QPointer>
#include <QWidget>

class QDoubleSpinBox;
class QLabel;
class QProgressBar;
class QToolButton;

namespace kk {

struct AppContext;
class CompSession;

/// Created once by the CompInspector and moved into the parameter area whenever a Camera Tracker
/// node is shown, so a run goes on while another node is selected. Every result is one undo
/// step. Opening another clip cancels the run.
///
/// Thread-safety: GUI thread only.
class CameraTrackerPanel : public QWidget
{
    Q_OBJECT
public:
    CameraTrackerPanel(AppContext& ctx, CompSession* session, QWidget* parent = nullptr);

    void setNode(quint64 nodeId);
    /// Follows the features through the whole clip; false if it cannot start.
    bool track();
    /// Solves the camera from the stored tracks; false if there are none.
    bool solve();
    void cancel();
    bool exportScene();
    bool groundPlane();
    bool origin();
    bool setScaleDistance(double distance);
    [[nodiscard]] bool isRunning() const { return m_runner.isRunning(); }
    [[nodiscard]] QString statusText() const;

private:
    void updateState();
    void onTracked(bool ok);
    void onSolved();
    /// Changes the node's data (and the exported nodes) as one undo step.
    bool changeData(const QString& label, const std::function<bool(camtrack::CameraData&)>& change);
    [[nodiscard]] std::optional<camtrack::CameraData> data() const;
    [[nodiscard]] QString describe() const;

    AppContext& m_ctx;
    QPointer<CompSession> m_session;
    camtrack::CameraTrackRunner m_runner;
    quint64 m_node = 0;
    quint64 m_runNode = 0;
    bool m_discard = false;
    QString m_notice; ///< about the last run, shown instead of the stored result
    QString m_cachedText;
    std::optional<camtrack::CameraData> m_cached;
    QToolButton* m_track = nullptr;
    QToolButton* m_solve = nullptr;
    QToolButton* m_stop = nullptr;
    QToolButton* m_delete = nullptr;
    QToolButton* m_ground = nullptr;
    QToolButton* m_origin = nullptr;
    QToolButton* m_setScale = nullptr;
    QToolButton* m_export = nullptr;
    QDoubleSpinBox* m_distance = nullptr;
    QProgressBar* m_bar = nullptr;
    QLabel* m_selected = nullptr;
    QLabel* m_status = nullptr;
};

} // namespace kk
