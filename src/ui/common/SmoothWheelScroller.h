#pragma once

#include <QObject>
#include <QPointer>
#include <functional>

class QAbstractScrollArea;
class QScrollBar;
class QVariantAnimation;
class QWheelEvent;

/// Smooth, consistent wheel scrolling for item views (idea after Dolphin's smooth scroller,
/// rewritten). Installed as an event filter on the viewport of a QAbstractScrollArea.
///
/// A wheel notch moves a target offset by a fraction of one row; a short ease-out animation
/// carries the scroll bar there. Further notches during the animation extend the target (not
/// the current value), so fast spinning accelerates without stutter. Touchpads (pixel deltas)
/// follow the fingers directly. Ctrl / Shift / Alt wheels and horizontal wheels are left to the
/// caller / Qt. The animation stops when the user drags the bar or anything else moves it.
class SmoothWheelScroller : public QObject
{
    Q_OBJECT
public:
    /// @p rowHeight gives the height in pixels of one row (item) now; @p rowsPerNotch is how many
    /// rows one notch scrolls at the default 3 wheel lines.
    SmoothWheelScroller(
        QAbstractScrollArea* area, std::function<int()> rowHeight, double rowsPerNotch);

    /// Length of the ease-out animation in ms; 0 jumps at once. Negative (default) = 130 ms,
    /// or 0 with the "Smooth motion" preference off, reduced motion, or on the offscreen platform.
    static void setAnimationDuration(int ms);
    static int animationDuration();

    bool isAnimating() const;
    /// The offset the scroll bar is heading for (its value when idle).
    int targetValue() const;

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    bool handleWheel(const QWheelEvent* event);
    void moveTo(double target);
    void stop();

    QPointer<QAbstractScrollArea> m_area;
    QPointer<QScrollBar> m_bar;
    std::function<int()> m_rowHeight;
    double m_rowsPerNotch;
    QVariantAnimation* m_anim = nullptr;
    double m_target = 0;
    double m_remainder = 0; ///< pixels below 1 left from high-resolution input
    bool m_setting = false; ///< we are the one moving the bar
};
