// SPDX-License-Identifier: GPL-3.0-or-later
// Stale pixels after scrolling (GitHub issue 66, Fedora 45 / KDE Plasma 6.8): Qt scrolls an opaque
// widget by copying its old pixels inside the backing store (QWidget::scroll, used by every item
// view and scroll area). With a fractional device pixel ratio or on Wayland the copy lands on the
// wrong device pixels and leaves fragments of the old rows behind. Qt's own switch
// QT_NO_FAST_SCROLL (read once, at the first scroll) makes a scroll repaint the area instead.
#pragma once

#include <QByteArray>
#include <QList>
#include <QString>
#include <QtGlobal>

#include <cmath>

namespace kk::scrollcopy {

/// True when scroll copies are unsafe: a Wayland session or any screen with a fractional device
/// pixel ratio. KK_FAST_SCROLL=1 / 0 forces the choice.
inline bool shouldRepaintInsteadOfCopy(const QString& platform, const QList<double>& ratios)
{
    if (qEnvironmentVariableIsSet("KK_FAST_SCROLL"))
        return qEnvironmentVariableIntValue("KK_FAST_SCROLL") == 0;
    if (platform.startsWith(QLatin1String("wayland"), Qt::CaseInsensitive))
        return true;
    for (const double r : ratios) {
        if (std::abs(r - std::round(r)) > 0.01)
            return true;
    }
    return false;
}

/// Sets QT_NO_FAST_SCROLL (and QT_NO_FAST_MOVE, the same copy for moved widgets) when needed.
/// Call after QApplication exists and before the first window shows.
inline bool apply(const QString& platform, const QList<double>& ratios)
{
    const bool on = shouldRepaintInsteadOfCopy(platform, ratios);
    if (on) {
        qputenv("QT_NO_FAST_SCROLL", "1");
        qputenv("QT_NO_FAST_MOVE", "1");
    }
    return on;
}

} // namespace kk::scrollcopy
