// SPDX-License-Identifier: GPL-3.0-or-later
// CompMaskTrack — the Follow Subject row of a mask node in the Compositing Inspector (spec
// section 388): one click makes the mask follow what is under it, forward and back.
#pragma once

#include "compositing/tracking/CompMaskTrack.h"

#include <QPointer>
#include <QWidget>

#include <future>

class QCheckBox;
class QLabel;
class QToolButton;

namespace kk {

struct AppContext;
class CompSession;

/// Created once by the CompInspector and moved into the parameter area of the mask node shown,
/// so a run keeps going while another node is selected. The keys are one undo step when both
/// directions are done. Thread-safety: GUI thread only.
class CompMaskTrackPanel : public QWidget
{
    Q_OBJECT
public:
    /// The picture of a node at a comp frame; for tests without a compositor.
    using FrameSource
        = std::function<std::future<RenderedFramePtr>(quint64 nodeId, int64_t frame, QSize size)>;

    CompMaskTrackPanel(AppContext& ctx, CompSession* session, QWidget* parent = nullptr);

    void setNode(quint64 nodeId);
    void setFrameSourceOverride(FrameSource source) { m_override = std::move(source); }
    /// The Track button. False when nothing was started; the reason is in statusText().
    bool track();
    void stop();
    [[nodiscard]] bool isRunning() const { return m_runNode != 0; }
    [[nodiscard]] QString statusText() const;

    // Widgets (tests).
    [[nodiscard]] QToolButton* trackButton() const { return m_track; }
    [[nodiscard]] QCheckBox* perspectiveBox() const { return m_perspective; }
    [[nodiscard]] QCheckBox* keepKeysBox() const { return m_keep; }

private:
    bool startRun(bool forward, QString* why);
    void onFinished(tracking::TrackOutcome outcome, const QString& reason);
    void updateState();

    AppContext& m_ctx;
    QPointer<CompSession> m_session;
    tracking::TrackerRunner m_runner;
    FrameSource m_override;
    quint64 m_node = 0; ///< node shown
    quint64 m_runNode = 0; ///< node being tracked, 0 = none
    quint64 m_messageNode = 0; ///< node the status line belongs to
    int64_t m_start = 0;
    bool m_forward = true;
    bool m_discard = false;
    std::vector<tracking::TrackSample> m_samples;
    QString m_message;
    QToolButton* m_track = nullptr;
    QToolButton* m_stop = nullptr;
    QLabel* m_status = nullptr;
    QCheckBox* m_perspective = nullptr;
    QCheckBox* m_keep = nullptr;
};

} // namespace kk
