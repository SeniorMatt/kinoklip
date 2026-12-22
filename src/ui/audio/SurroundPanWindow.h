// SPDX-License-Identifier: GPL-3.0-or-later
// SurroundPanWindow — the floating 5.1 / 7.1 panner of one audio track.
#pragma once

#include "core/MixerOps.h"
#include "core/Surround.h"

#include <QWidget>

class QDoubleSpinBox;
class QSlider;

namespace kk {

class MixerController;

/// The room of a surround track: five speakers (L R C on the front wall, Ls Rs on the rear wall),
/// or seven in 7.1 (Ls Rs in the middle, Lb Rb on the rear wall), and a puck the user drags. Emits the new position; it draws, the window edits.
class SurroundRoom : public QWidget
{
    Q_OBJECT
public:
    explicit SurroundRoom(QWidget* parent = nullptr);

    [[nodiscard]] SurroundPan pan() const { return m_pan; }
    void setPan(const SurroundPan& pan);
    /// 6 (5.1) or 8 (7.1): which speakers are drawn.
    void setChannels(int channels);
    [[nodiscard]] int channels() const { return m_channels; }
    /// Widget position of the puck for @p pan, and the pan for a widget position (clamped).
    [[nodiscard]] QPointF puckPosition(const SurroundPan& pan) const;
    [[nodiscard]] SurroundPan panAt(const QPointF& pos) const;
    [[nodiscard]] QSize sizeHint() const override { return {220, 220}; }

signals:
    void dragStarted();
    void moved(double x, double y);
    void dragFinished();

protected:
    void paintEvent(QPaintEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void mouseDoubleClickEvent(QMouseEvent* event) override;

private:
    [[nodiscard]] QRectF roomRect() const;

    SurroundPan m_pan;
    int m_channels = 6;
    bool m_dragging = false;
};

/// Tool window with the room, and numeric fields plus sliders for left-right, front-back and
/// the LFE send of one audio track. Every change is one undo step (a drag is one step in
/// total); the window follows the timeline (undo, redo, project load) and closes when its
/// track is deleted.
///
/// Thread-safety: GUI thread only.
class SurroundPanWindow : public QWidget
{
    Q_OBJECT
public:
    SurroundPanWindow(MixerController* controller, quint64 trackId, QWidget* parent = nullptr);

    [[nodiscard]] quint64 trackId() const { return m_trackId; }
    [[nodiscard]] SurroundRoom* room() const { return m_room; }
    /// The numeric fields: left-right and front-back in percent (-100 .. 100), LFE 0 .. 100.
    [[nodiscard]] QDoubleSpinBox* xSpin() const { return m_xSpin; }
    [[nodiscard]] QDoubleSpinBox* ySpin() const { return m_ySpin; }
    [[nodiscard]] QDoubleSpinBox* lfeSpin() const { return m_lfeSpin; }
    /// Sets the whole position as one undo step.
    void setPan(const SurroundPan& pan);

private:
    void refresh();
    void apply(const SurroundPan& pan);

    MixerController* m_controller;
    quint64 m_trackId;
    SurroundRoom* m_room = nullptr;
    QDoubleSpinBox* m_xSpin = nullptr;
    QDoubleSpinBox* m_ySpin = nullptr;
    QDoubleSpinBox* m_lfeSpin = nullptr;
    QSlider* m_xSlider = nullptr;
    QSlider* m_ySlider = nullptr;
    QSlider* m_lfeSlider = nullptr;
};

} // namespace kk
