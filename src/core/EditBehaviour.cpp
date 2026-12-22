// SPDX-License-Identifier: GPL-3.0-or-later
// EditBehaviour — QSettings lookup of the editing conventions.
#include "core/EditBehaviour.h"

#include <QSettings>

#include <algorithm>
#include <cmath>

namespace kk {

bool EditBehaviour::limitTransitionsByHandles()
{
    return !QSettings().value(QStringLiteral("edit/transitionFreezeFrames"), false).toBool();
}

bool EditBehaviour::askBeforeTrimmingForTransition()
{
    return QSettings().value(QStringLiteral("edit/transitionTrimAsk"), false).toBool();
}

bool EditBehaviour::overlapTransitions()
{
    return QSettings().value(QStringLiteral("edit/overlapTransitions"), false).toBool();
}

bool EditBehaviour::syncLockNewTracks()
{
    return QSettings().value(QStringLiteral("edit/syncLockNewTracks"), true).toBool();
}

bool EditBehaviour::holdToolKey()
{
    return QSettings().value(QStringLiteral("edit/holdToolKey"), true).toBool();
}

EditBehaviour EditBehaviour::fromSettings()
{
    const QSettings s;
    EditBehaviour b;
    auto real
        = [&s](const char* key, double def) { return s.value(QLatin1String(key), def).toDouble(); };
    auto flag
        = [&s](const char* key, bool def) { return s.value(QLatin1String(key), def).toBool(); };
    b.stillSeconds = real("edit/stillSeconds", b.stillSeconds);
    b.generatorSeconds = real("edit/generatorSeconds", b.generatorSeconds);
    b.transitionSeconds = real("edit/transitionSeconds", b.transitionSeconds);
    b.multiFrameNudge
        = std::max(1, s.value(QStringLiteral("edit/multiFrameNudge"), b.multiFrameNudge).toInt());
    b.threePointEditing = flag("edit/threePointEditing", b.threePointEditing);
    b.rippleDeleteGapAtPlayhead
        = flag("edit/rippleDeleteGapAtPlayhead", b.rippleDeleteGapAtPlayhead);
    b.rippleDeleteClipAtPlayhead
        = flag("edit/rippleDeleteClipAtPlayhead", b.rippleDeleteClipAtPlayhead);
    b.selectToolRollsAtCut = flag("edit/selectToolRollsAtCut", b.selectToolRollsAtCut);
    b.trimToolSlideInNameBar = flag("edit/trimToolSlideInNameBar", b.trimToolSlideInNameBar);
    b.timelineTabs = flag("edit/timelineTabs", b.timelineTabs);
    // Same key and values as prefs::kZoomAnchor / prefs::zoomAroundMouse().
    b.zoomAnchor = s.value(QStringLiteral("edit/zoomAnchor")).toString() == QLatin1String("playhead")
        ? ZoomAnchor::Playhead
        : ZoomAnchor::Cursor;
    const QString wheel = s.value(QStringLiteral("edit/wheelScheme")).toString();
    b.wheelScheme = wheel == QLatin1String("classic") ? WheelScheme::Classic
        : wheel == QLatin1String("zoom")              ? WheelScheme::Zoom
                                                      : WheelScheme::Resolve;
    b.twoUpProgramLook = flag("edit/twoUpProgramLook", b.twoUpProgramLook);
    b.rulerPressJumpsPlayhead = flag("edit/rulerPressJumpsPlayhead", b.rulerPressJumpsPlayhead);
    b.transitionFreezeFrames = flag("edit/transitionFreezeFrames", b.transitionFreezeFrames);
    return b;
}

int64_t EditBehaviour::frames(double seconds, Rational fps)
{
    // fps.num / fps.den frames per second; round to the nearest frame.
    const double f = seconds * double(fps.num) / double(fps.den);
    return std::max<int64_t>(1, int64_t(std::llround(f)));
}

} // namespace kk

namespace kk {

void EditBehaviour::setZoomAnchor(ZoomAnchor anchor)
{
    QSettings().setValue(QStringLiteral("edit/zoomAnchor"),
        anchor == ZoomAnchor::Cursor ? QStringLiteral("mouse") : QStringLiteral("playhead"));
}

void EditBehaviour::setWheelScheme(WheelScheme scheme)
{
    QSettings().setValue(QStringLiteral("edit/wheelScheme"),
        scheme == WheelScheme::Classic ? QStringLiteral("classic")
            : scheme == WheelScheme::Zoom ? QStringLiteral("zoom")
                                          : QStringLiteral("resolve"));
}

void EditBehaviour::setTimelineTabs(bool on)
{
    QSettings().setValue(QStringLiteral("edit/timelineTabs"), on);
}

void EditBehaviour::setRulerPressJumpsPlayhead(bool on)
{
    QSettings().setValue(QStringLiteral("edit/rulerPressJumpsPlayhead"), on);
}

void EditBehaviour::migrateSettings()
{
    QSettings s;
    if (s.contains(QStringLiteral("edit/trimToPlayheadRipples")))
        s.remove(QStringLiteral("edit/trimToPlayheadRipples"));
}

} // namespace kk
