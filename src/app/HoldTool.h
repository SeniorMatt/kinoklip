// SPDX-License-Identifier: GPL-3.0-or-later
// HoldTool — holding a tool's key switches the timeline tool only while it is held (spec 334).
//
// The tool keys keep working through their actions' shortcuts. This watches the application's
// key and mouse events: when a tool shortcut fired and its key is then held (longer than
// kHoldMs, or the mouse was pressed meanwhile), releasing it brings the previous tool back.
#pragma once

#include "ui/timeline/TimelineController.h"

#include <QElapsedTimer>
#include <QObject>
#include <QPointer>

#include <functional>

class QWidget;

namespace kk {

class ActionRegistry;

class HoldTool : public QObject
{
    Q_OBJECT
public:
    static constexpr qint64 kHoldMs = 250; ///< a press longer than this is a hold

    /// @p controller returns the timeline whose tool is switched (it is rebuilt with the look);
    /// @p blocked says that keys are not tool keys now (Vim mode outside INSERT).
    HoldTool(QWidget* window, ActionRegistry& actions,
        std::function<TimelineController*()> controller, std::function<bool()> blocked,
        QObject* parent = nullptr);

    /// Milliseconds since an arbitrary start (tests pretend time passed).
    void setClock(std::function<qint64()> clock) { m_clock = std::move(clock); }

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    void keyPressed(int key, Qt::KeyboardModifiers modifiers);
    void keyReleased(int key);
    void fired(const QString& actionId);
    /// The key is up (or the window lost the keyboard): the previous tool comes back now, or
    /// after the drag that is in progress.
    void finish(bool back);
    void restore();

    QWidget* m_window = nullptr;
    ActionRegistry& m_actions;
    std::function<TimelineController*()> m_controller;
    std::function<bool()> m_blocked;
    std::function<qint64()> m_clock;
    QElapsedTimer m_time;

    int m_key = 0; ///< the tool key that is down (0: none)
    QString m_action; ///< the tool action that key belongs to
    bool m_fired = false; ///< its shortcut really switched the tool
    bool m_used = false; ///< the mouse was pressed while the key was down
    bool m_pending = false; ///< restore when the drag ends
    qint64 m_pressedAt = 0;
    TimelineTool m_previous = TimelineTool::Select;
    TimelineTool m_held = TimelineTool::Select;
};

} // namespace kk
