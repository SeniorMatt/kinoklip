// SPDX-License-Identifier: GPL-3.0-or-later
// IdleRest — lets the machine sleep while another program is used (spec 336): some time after
// Kinoklip stops being the active window, the hardware decoding connection that nothing uses is
// closed (media::restHwDecoding()); coming back opens it again in the background.
#pragma once

#include <QObject>
#include <QTimer>

#include <functional>

namespace kk {

class IdleRest : public QObject
{
    Q_OBJECT
public:
    /// The compositor closes its own decoders after 15 s without work (Compositor::Options).
    static constexpr int kDelayMs = 30000;

    explicit IdleRest(QObject* parent = nullptr);
    /// Tests: @p rest returns true if it closed something, @p wake opens it again; both are
    /// called on the GUI thread.
    IdleRest(std::function<bool()> rest, std::function<void()> wake, int delayMs, QObject* parent);

    void applicationStateChanged(Qt::ApplicationState state);

private:
    void rest();

    std::function<bool()> m_rest;
    std::function<void()> m_wake;
    QTimer m_timer;
};

} // namespace kk
