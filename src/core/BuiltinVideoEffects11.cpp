// SPDX-License-Identifier: GPL-3.0-or-later
// The Shader FX effects (GitHub issue 51, docs/behavior-spec.md section 271): Anamorphic Flare
// (Light) and Lens Water Drops (Distort). Lens Reflections, Glow, Bloom, Lens Flare, Light Rays
// and Aperture Diffraction already exist (BuiltinVideoEffects2/4.cpp). Pixel code:
// src/render/GlShaderFxEffects.cpp.
#include "core/EffectBuilders.h"
#include "core/EffectRegistry.h"
#include "core/VideoEffectKeys.h"

#include <QCoreApplication>

namespace kk {

using namespace builders;

void EffectRegistry::registerVideoEffects11()
{
    namespace k = fxkeys;
    namespace g = effectgroups;
    auto tr = [](const char* text) {
        return QCoreApplication::translate("kk::BuiltinVideoEffects", text);
    };
    const QString px = QStringLiteral("px");
    const QString percent = QStringLiteral("%");
    ParamDescriptor seed = integer(k::Seed, tr("Seed"), 0, 99999, 1);
    seed.animatable = false;
    auto fx = [&](const char* id, const QString& name, const char* group, const QString& text,
                  QVector<ParamDescriptor> params) {
        EffectDescriptor d = descriptor(
            QLatin1String(id), name, EffectCategory::VideoEffect, text, std::move(params));
        d.group = QLatin1String(group);
        add(std::move(d));
    };
    fx(fxid::AnamorphicFlare, tr("Anamorphic Flare"), g::Light,
        tr("Long horizontal blue streaks and faint ghosts from the bright lights, like an anamorphic lens"),
        {
            number(k::Threshold, tr("Threshold"), 0, 100, 90, 0.5, percent),
            number(k::Length, tr("Length"), 10, 4000, 600, 1, px),
            number(k::Thickness, tr("Thickness"), 0, 80, 4, 0.5, px),
            number(k::Intensity, tr("Intensity"), 0, 500, 70, 0.5, percent),
            number(k::Ghosts, tr("Ghosts"), 0, 200, 40, 0.5, percent),
            color(k::Color, tr("Tint"), QColor(0x4a, 0x8c, 0xff)),
        });
    fx(fxid::LensWaterDrops, tr("Lens Water Drops"), g::Distort,
        tr("Water drops on the lens: each one shows the picture upside down, the picture "
           "around them is out of focus, and they can run down the glass"),
        {
            number(k::Amount, tr("Amount"), 0, 100, 55, 0.5, percent),
            number(k::Size, tr("Size"), 8, 600, 70, 1, px),
            number(k::SizeVariation, tr("Size Variation"), 0, 100, 60, 0.5, percent),
            number(k::Refraction, tr("Refraction"), 0, 200, 100, 0.5, percent),
            number(k::Blur, tr("Blur Behind"), 0, 80, 8, 0.5, px),
            boolean(k::Slide, tr("Slide Down"), true),
            number(k::Speed, tr("Slide Speed"), 0, 400, 100, 1, percent),
            number(k::Trails, tr("Trails"), 0, 100, 60, 0.5, percent),
            seed,
        });
}

} // namespace kk
