// SPDX-License-Identifier: GPL-3.0-or-later
// runAfterFirstPaint(): work that the first frame does not need waits until the window is on screen.
#pragma once

#include "core/StartupTrace.h"

#include <QObject>
#include <QTimer>
#include <QWidget>
#include <QWindow>

#include <functional>

namespace kk {

/// Runs @p work once, in a later turn of the event loop than the one that shows @p window: after
/// the window reports that it is exposed (polled every 5 ms) plus @p settleMs for its first frame
/// to be drawn and flushed, or @p fallbackMs after the call at the latest (a window that is never
/// exposed: minimised at start, no window manager yet, a screen lock). Used by main() for the
/// pages that are not the first, the plugin scans, the project that opens and the welcome window:
/// none of them may keep the first frame waiting. KK_NO_PAINT_GATE=1 runs @p work at once (A/B
/// measurements of start-up).
inline void runAfterFirstPaint(QWidget* window, std::function<void()> work, int settleMs = 30,
    int fallbackMs = 1500)
{
    class Gate final : public QObject
    {
    public:
        Gate(QWidget* w, std::function<void()> f, int settle)
            : QObject(w)
            , m_work(std::move(f))
            , m_settleMs(settle)
        { }
        void fire()
        {
            if (m_done)
                return;
            m_done = true;
            startuptrace::mark("first paint reached");
            QTimer::singleShot(m_settleMs, parent(), [work = std::move(m_work)] { work(); });
            deleteLater();
        }

    private:
        std::function<void()> m_work;
        int m_settleMs;
        bool m_done = false;
    };
    if (qEnvironmentVariableIntValue("KK_NO_PAINT_GATE") != 0) {
        work();
        return;
    }
    auto* gate = new Gate(window, std::move(work), settleMs);
    auto* poll = new QTimer(gate);
    poll->setInterval(5);
    QObject::connect(poll, &QTimer::timeout, gate, [gate, window, poll] {
        const QWindow* handle = window->windowHandle();
        if (handle && handle->isExposed()) {
            poll->stop();
            gate->fire();
        }
    });
    poll->start();
    QTimer::singleShot(fallbackMs, gate, [gate] { gate->fire(); });
}

} // namespace kk
