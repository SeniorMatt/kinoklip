// SPDX-License-Identifier: GPL-3.0-or-later
#include "app/IdleRest.h"

#include "media/HwAccel.h"

#include <QGuiApplication>

#include <thread>

namespace kk {

IdleRest::IdleRest(QObject* parent)
    : IdleRest(
        [] {
            // Closing takes the driver a moment. What the thread did is seen the next time.
            std::thread([] { media::restHwDecoding(); }).detach();
            return false;
        },
        [] { media::warmUpHwDecoding(); }, kDelayMs, parent)
{
    connect(qApp, &QGuiApplication::applicationStateChanged, this, &IdleRest::applicationStateChanged);
}

IdleRest::IdleRest(
    std::function<bool()> rest, std::function<void()> wake, int delayMs, QObject* parent)
    : QObject(parent)
    , m_rest(std::move(rest))
    , m_wake(std::move(wake))
{
    m_timer.setSingleShot(true);
    m_timer.setInterval(delayMs);
    connect(&m_timer, &QTimer::timeout, this, &IdleRest::rest);
}

void IdleRest::applicationStateChanged(Qt::ApplicationState state)
{
    if (state == Qt::ApplicationActive) {
        m_timer.stop();
        m_wake(); // does nothing unless it was closed
    } else if (!m_timer.isActive()) {
        m_timer.start();
    }
}

void IdleRest::rest()
{
    // Still in use (playing, rendering or thumbnails in the background): look again later.
    if (!m_rest())
        m_timer.start();
}

} // namespace kk
