// SPDX-License-Identifier: GPL-3.0-or-later
// The depth effects (docs/behavior-spec.md section 382): Depth Map, Rack Focus and Relight. They
// use an AI model that estimates the distance of every point (src/matting); the pixels are drawn
// by render/GlDepthEffects.cpp.
#include "core/EffectBuilders.h"
#include "core/EffectRegistry.h"
#include "core/VideoEffectKeys.h"

#include <QCoreApplication>

namespace kk {

using namespace builders;

namespace {

QString tr(const char* text)
{
    return QCoreApplication::translate("kk::BuiltinVideoEffects", text);
}

/// The two settings of the map itself, the last rows of all three effects.
QVector<ParamDescriptor> withDepthSettings(QVector<ParamDescriptor> params)
{
    namespace k = fxkeys;
    namespace c = fxchoice;
    params.append(number(k::DepthSteady, tr("Steady over Time"), 0, 100, 50, 1, QStringLiteral("%")));
    params.append(choice(k::DepthQuality, tr("Depth Quality"), {c::DepthPreview, c::DepthFull},
        {tr("Preview (fast)"), tr("Full (slow)")}, c::DepthPreview));
    return params;
}

} // namespace

void EffectRegistry::registerVideoEffects12()
{
    namespace k = fxkeys;
    namespace c = fxchoice;
    const QString percent = QStringLiteral("%");

    EffectDescriptor map = descriptor(QLatin1String(fxid::DepthMap), tr("Depth Map"),
        EffectCategory::VideoEffect,
        tr("AI tool: shows how far away every point is, or keeps only a range of distances"),
        withDepthSettings({
            choice(k::DepthOutput, tr("Output"), {c::DepthShowMap, c::DepthShowMask, c::DepthCut},
                {tr("Depth Map"), tr("Mask of the Range"), tr("Keep the Range")}, c::DepthShowMap),
            number(k::DepthNear, tr("Near Limit"), 0, 100, 0, 0.5, percent),
            number(k::DepthFar, tr("Far Limit"), 0, 100, 50, 0.5, percent),
            number(k::DepthSoftness, tr("Softness"), 0, 100, 10, 0.5, percent),
            boolean(k::DepthInvert, tr("Invert"), false),
        }));
    map.group = QLatin1String(effectgroups::Key);
    add(std::move(map));

    EffectDescriptor focus = descriptor(QLatin1String(fxid::RackFocus), tr("Rack Focus"),
        EffectCategory::VideoEffect,
        tr("AI tool: blurs by distance, with a focus distance and a depth of field you can "
           "animate"),
        withDepthSettings({
            number(k::FocusDistance, tr("Focus Distance"), 0, 100, 20, 0.5, percent),
            number(k::FocusDepth, tr("Depth of Field"), 0, 100, 15, 0.5, percent),
            number(k::FocusBlur, tr("Blur"), 0, 80, 20, 0.5, QStringLiteral("px")),
            choice(k::FocusAperture, tr("Aperture"),
                {c::ApertureRound, c::ApertureSix, c::ApertureEight},
                {tr("Round"), tr("6 Blades"), tr("8 Blades")}, c::ApertureRound),
            number(k::FocusHighlights, tr("Highlights"), 0, 100, 40, 1, percent),
            number(k::FocusThreshold, tr("Highlight Threshold"), 0, 100, 75, 1, percent),
        }));
    focus.group = QLatin1String(effectgroups::Blur);
    add(std::move(focus));

    EffectDescriptor light = descriptor(QLatin1String(fxid::Relight), tr("Relight"),
        EffectCategory::VideoEffect,
        tr("AI tool: adds a light that falls on the shapes of the picture"),
        withDepthSettings({
            number(k::LightX, tr("Position X"), -50, 150, 25, 0.5, percent),
            number(k::LightY, tr("Position Y"), -50, 150, 25, 0.5, percent),
            number(k::LightDistance, tr("Light Distance"), -100, 100, -30, 1, percent),
            color(k::LightColor, tr("Light Color"), QColor(255, 236, 200)),
            number(k::LightStrength, tr("Strength"), 0, 200, 80, 1, percent),
            number(k::LightReach, tr("Reach"), 5, 300, 80, 1, percent),
            number(k::LightRelief, tr("Relief"), 0, 100, 50, 1, percent),
        }));
    light.group = QLatin1String(effectgroups::Light);
    add(std::move(light));
}

} // namespace kk
