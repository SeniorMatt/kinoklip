// SPDX-License-Identifier: GPL-3.0-or-later
// VideoEffectKeys11 — ids and parameter keys of the depth effects (spec 382): Depth Map, Rack
// Focus and Relight. Included by core/VideoEffectKeys.h.
#pragma once

#include <QString>

namespace kk::fxid {
inline constexpr char DepthMap[] = "depth_map";
inline constexpr char RackFocus[] = "rack_focus";
inline constexpr char Relight[] = "relight";
} // namespace kk::fxid

namespace kk::fxkeys {
// all three
inline const QString DepthSteady = QStringLiteral("depthSteady");
inline const QString DepthQuality = QStringLiteral("depthQuality");
// Depth Map
inline const QString DepthOutput = QStringLiteral("depthOutput");
inline const QString DepthNear = QStringLiteral("depthNear");
inline const QString DepthFar = QStringLiteral("depthFar");
inline const QString DepthSoftness = QStringLiteral("depthSoftness");
inline const QString DepthInvert = QStringLiteral("depthInvert");
// Rack Focus
// FocusDistance: the key of Lens Correction (VideoEffectKeys.h) serves here too.
inline const QString FocusDepth = QStringLiteral("focusDepth");
inline const QString FocusBlur = QStringLiteral("focusBlur");
inline const QString FocusAperture = QStringLiteral("focusAperture");
inline const QString FocusHighlights = QStringLiteral("focusHighlights");
inline const QString FocusThreshold = QStringLiteral("focusThreshold");
// Relight
inline const QString LightX = QStringLiteral("lightX");
inline const QString LightY = QStringLiteral("lightY");
inline const QString LightDistance = QStringLiteral("lightDistance");
inline const QString LightColor = QStringLiteral("lightColor");
inline const QString LightStrength = QStringLiteral("lightStrength");
inline const QString LightReach = QStringLiteral("lightReach");
inline const QString LightRelief = QStringLiteral("lightRelief");
} // namespace kk::fxkeys

namespace kk::fxchoice {
inline const QString DepthShowMap = QStringLiteral("map");
inline const QString DepthShowMask = QStringLiteral("mask");
inline const QString DepthCut = QStringLiteral("cut");
inline const QString DepthPreview = QStringLiteral("preview");
inline const QString DepthFull = QStringLiteral("full");
inline const QString ApertureRound = QStringLiteral("round");
inline const QString ApertureSix = QStringLiteral("six");
inline const QString ApertureEight = QStringLiteral("eight");
} // namespace kk::fxchoice
