// SPDX-License-Identifier: GPL-3.0-or-later
// Stale pixels after scrolling (GitHub issue 66, Fedora 45 / KDE Plasma 6.8): Qt scrolls an opaque
// widget by copying its old pixels inside the backing store (QWidget::scroll, used by every item
// view and scroll area). With a fractional device pixel ratio or on Wayland the copy lands on the
// wrong device pixels and leaves fragments of the old rows behind. Qt's own switch
// QT_NO_FAST_SCROLL (read once, at the first scroll) makes a scroll repaint the area instead.
#pragma once

#include <QByteArray>
#include <QEvent>
#include <QObject>
#include <QRect>
#include <QSize>
#include <QWidget>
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

/// Issues 101 and 66 (75 % display scale): a window with an OpenGL child (the viewer) is shown
/// through a texture, and Qt 6.8's compositor uploads only the changed part of it. It should
/// scale that rectangle to device pixels, but its scaledRegion() (qbackingstoredefaultcompositor.cpp)
/// returns the logical rectangle unscaled when the ratio is 1 or less, and rounds position and
/// size apart above 1. Below 1 the upload then starts too far right and down, so the upper left of
/// what changed keeps the old picture. The upload takes the bounding rectangle of the dirty
/// region, so one extra dirty pixel in the window's top left corner makes that rectangle cover
/// every device pixel that changed; above 1 a second one in the bottom right corner does (the
/// whole window is then uploaded).
class FractionalFlushFilter : public QObject
{
public:
    using QObject::QObject;

    /// The extra dirty pixels (logical, window coordinates) for a window of @p size at @p ratio.
    static QList<QRect> extraDirt(const QSize& size, double ratio)
    {
        if (std::abs(ratio - std::round(ratio)) <= 0.01)
            return {};
        QList<QRect> rects {QRect(0, 0, 1, 1)};
        if (ratio > 1.0)
            rects.append(QRect(size.width() - 1, size.height() - 1, 1, 1));
        return rects;
    }

protected:
    bool eventFilter(QObject* watched, QEvent* event) override
    {
        // Delivered to the window before it paints what is dirty, so the pixels join this paint.
        if (event->type() == QEvent::UpdateRequest && watched->isWidgetType()) {
            auto* window = static_cast<QWidget*>(watched);
            if (window->isWindow()) {
                for (const QRect& r : extraDirt(window->size(), window->devicePixelRatio()))
                    window->update(r);
            }
        }
        return false;
    }
};

/// Installs the filter application-wide; it does nothing at whole display scales.
inline void installFlushFilter(QObject* app)
{
    app->installEventFilter(new FractionalFlushFilter(app));
}

} // namespace kk::scrollcopy
