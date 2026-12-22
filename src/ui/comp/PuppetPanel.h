// SPDX-License-Identifier: GPL-3.0-or-later
// PuppetPanel — the Puppet node's controls in the Compositing Inspector: the selected pin's
// angle and stiffness, keys for the pins, delete, and taking the outline of the picture again.
#pragma once

#include <QPointer>
#include <QWidget>

class QDoubleSpinBox;
class QLabel;
class QToolButton;

namespace kk {

struct AppContext;
class CompSession;
class PlaybackEngine;

/// Created once by the CompInspector and moved into the parameter area for a Puppet node. The
/// pin it edits is the one selected in the viewer (CompSession::pointSelection()).
/// Thread-safety: GUI thread only.
class PuppetPanel : public QWidget
{
    Q_OBJECT
public:
    PuppetPanel(AppContext& ctx, CompSession* session, QWidget* parent = nullptr);
    void setNode(quint64 nodeId);

    /// The alpha outline of the picture at the input of Puppet node @p nodeId on the current
    /// frame, as the node stores it; empty without transparency (the mesh is the whole frame).
    [[nodiscard]] static QString captureOutline(
        PlaybackEngine* engine, AppContext& ctx, const CompSession& session, quint64 nodeId);

    // Widgets (tests).
    [[nodiscard]] QDoubleSpinBox* angleBox() const { return m_angle; }
    [[nodiscard]] QDoubleSpinBox* stiffnessBox() const { return m_stiffness; }
    [[nodiscard]] QToolButton* keyButton() const { return m_key; }
    [[nodiscard]] QToolButton* deleteButton() const { return m_delete; }

private:
    void updateState();
    /// Sets field @p field of the selected pin (a key at the playhead when it is animated).
    void setPinValue(const char* field, double value);

    AppContext& m_ctx;
    QPointer<CompSession> m_session;
    quint64 m_node = 0;
    QLabel* m_status = nullptr;
    QDoubleSpinBox* m_angle = nullptr;
    QDoubleSpinBox* m_stiffness = nullptr;
    QToolButton* m_key = nullptr;
    QToolButton* m_delete = nullptr;
    QToolButton* m_outline = nullptr;
};

} // namespace kk
