// SPDX-License-Identifier: GPL-3.0-or-later
// SmoothMotion — the switch and the small helpers of the interface's light motion (issue 68,
// spec 270): eased wheel scrolling in every scroll area, eased wheel zoom, hover fades, the
// fade-in of a panel that opens. The timeline's own edit animations stay in UiAnimation.
#pragma once

#include <QObject>
#include <QPointF>

#include <functional>
#include <optional>

class QApplication;
class QVariantAnimation;
class QWidget;

namespace kk::smoothmotion {

/// True if the interface motion runs: Preferences > UI Settings > "Smooth motion" is on
/// (prefs::kSmoothMotion, default true), no reduced-motion request is active and, on the
/// offscreen platform (the tests), a test or KK_ANIMATIONS=1 turned it on. Reduced motion is:
/// the environment variable KK_REDUCED_MOTION=1 (or any value but 0 / empty), or the desktop's
/// animation speed set to instant (KDE kdeglobals AnimationDurationFactor=0). Qt 6.4's
/// QStyleHints has no reduced-motion hint; newer Qt's hint would be one more input here.
[[nodiscard]] bool enabled();
/// True if the user (the environment or the desktop) asks for no motion.
[[nodiscard]] bool reducedMotionRequested();
/// Overrides the switch (tests; the preference page's live apply uses reload()).
/// std::nullopt goes back to the computed value.
void setEnabledForTesting(std::optional<bool> on);
/// Rereads the preference and the desktop settings (start-up and after Preferences applies).
void reload();

/// Duration in ms for a motion of @p baseMs: 0 while motion is off (everything finishes at
/// once), else @p baseMs. All motions use 100 to 180 ms.
[[nodiscard]] int duration(int baseMs);

/// Installs the application-wide parts: a SmoothWheelScroller on every scroll area that shows
/// (item views, QScrollArea; not text edits, popups, graphics views or areas with the dynamic
/// property "kkNoSmoothWheel"), and the fade-in of panels. Idempotent. Not installed in tests
/// unless a test calls it.
void install(QApplication& app);

/// Hover fade of a button (0 = at rest, 1 = hovered): a per-widget level that eases over
/// about 120 ms after the pointer enters or leaves. The style reads it while painting; without
/// motion, or for a widget that has no fader, it is simply @p hovered.
[[nodiscard]] double hoverLevel(const QWidget* widget, bool hovered);
/// Gives @p widget a hover fader (called by the style's polish()); safe to repeat.
void attachHoverFade(QWidget* widget);

/// Eased wheel zoom: zoomBy() splits a zoom factor over about 140 ms into small factors given
/// to the @p apply callback, which zooms around the anchor as the view always did. The product
/// of all the steps equals the factor asked for, so the view ends where an instant zoom ends.
/// A new request while one runs adds to what is left. Without motion it applies at once.
class SmoothZoom : public QObject
{
    Q_OBJECT
public:
    using Apply = std::function<void(QPointF anchor, double factor)>;
    SmoothZoom(QObject* parent, Apply apply);
    void zoomBy(QPointF anchor, double factor);
    [[nodiscard]] bool isAnimating() const;
    /// Applies what is left at once and stops.
    void finish();

private:
    Apply m_apply;
    QVariantAnimation* m_anim = nullptr;
    QPointF m_anchor;
    double m_totalLog = 0; ///< log of the factor this run still has to give
    double m_doneEased = 0; ///< eased progress already applied
};

} // namespace kk::smoothmotion
