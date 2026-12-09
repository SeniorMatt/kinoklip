// SPDX-License-Identifier: GPL-3.0-or-later
// The Mask effect (GitHub issue 48, docs/behavior-spec.md section 243): a mask that sits in the
// clip's effect stack, so it cuts the picture the effects above it produced and the effects below
// it work on what is left. The shape is EffectInstance::mask (core/Mask.h: rectangle, ellipse,
// polygon, bezier, freehand with mode, invert, opacity, feather, expand and keyframes); the
// Inspector shows its rows and the viewer its handles like those of a clip mask. Pixels: the
// mask pass of render/GlMasks.cpp, run by render/GlMaskEffect.cpp.
#include "core/EffectBuilders.h"
#include "core/EffectRegistry.h"
#include "core/VideoEffectKeys.h"

#include <QCoreApplication>

namespace kk {

using namespace builders;

void EffectRegistry::registerVideoEffects10()
{
    auto tr = [](const char* text) {
        return QCoreApplication::translate("kk::BuiltinVideoEffects", text);
    };
    EffectDescriptor d = descriptor(QLatin1String(fxid::Mask), tr("Mask"),
        EffectCategory::VideoEffect,
        tr("Cuts the picture with a shape (rectangle, ellipse, polygon, bezier); the effects "
           "below it in the stack only see what is left"),
        {});
    d.group = QLatin1String(effectgroups::Transform);
    add(std::move(d));
}

} // namespace kk
