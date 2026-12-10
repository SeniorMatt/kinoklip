// SPDX-License-Identifier: GPL-3.0-or-later
// SourceDragHandle — the small film-strip / waveform grips under the Clip Monitor: dragging one
// drops only the video or only the audio of the marked range onto the timeline.
#pragma once

#include <QPoint>
#include <QToolButton>

namespace kk {

/// A flat icon button that starts a drag instead of a click: when the pointer moves a drag
/// distance with the left button down it emits dragRequested() once (the owner runs the QDrag).
///
/// Thread-safety: GUI thread only.
class SourceDragHandle : public QToolButton
{
    Q_OBJECT
public:
    explicit SourceDragHandle(QWidget* parent = nullptr);

Q_SIGNALS:
    void dragRequested();

protected:
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;

private:
    QPoint m_press;
    bool m_armed = false;
};

} // namespace kk
