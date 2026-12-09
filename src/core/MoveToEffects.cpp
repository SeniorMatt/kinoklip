// SPDX-License-Identifier: GPL-3.0-or-later
// MoveToEffects implementation (see MoveToEffects.h).
#include "core/MoveToEffects.h"

#include "core/EffectRegistry.h"
#include "core/ParamKeys.h"
#include "core/VideoEffectKeys.h"

#include <algorithm>
#include <cmath>

namespace kk::movetoeffects {

namespace {

namespace k = fxkeys;

/// The Transform section's animated keys.
const QString* const kTransformKeys[]
    = {&keys::PosX, &keys::PosY, &keys::ZoomX, &keys::ZoomY, &keys::Rotation, &keys::AnchorX,
        &keys::AnchorY};
const QString* const kCropKeys[] = {&keys::CropL, &keys::CropR, &keys::CropT, &keys::CropB};

/// @p value multiplied by @p factor and limited to [lo, hi]: the constant, every key, and the
/// value offsets of free handles (a handle's slope scales with the value).
AnimatedValue converted(const AnimatedValue& value, double factor, double lo, double hi)
{
    AnimatedValue out = value;
    out.base = std::clamp(value.base * factor, lo, hi);
    for (Keyframe& key : out.keys) {
        key.value = std::clamp(key.value * factor, lo, hi);
        key.in.dv *= factor;
        key.out.dv *= factor;
    }
    return out;
}

/// The animated value of @p key in @p set; the documented default when the set has none.
AnimatedValue valueOf(const ParamSet& set, const QString& key, double def)
{
    const auto it = set.values.constFind(key);
    return it == set.values.cend() ? AnimatedValue(def) : *it;
}

bool differsFromDefault(const ParamSet& set, const QString& key, double def)
{
    const auto it = set.values.constFind(key);
    if (it == set.values.cend())
        return false;
    return it->isAnimated() || std::abs(it->base - def) > 1e-9;
}

double defaultOf(const QString& key)
{
    return key == keys::ZoomX || key == keys::ZoomY ? 1.0 : 0.0;
}

} // namespace

bool hasContent(const ClipData& clip, Section section)
{
    const ParamSet& p = clip.transform;
    switch (section) {
    case Section::Transform:
        for (const QString* key : kTransformKeys) {
            if (differsFromDefault(p, *key, defaultOf(*key)))
                return true;
        }
        return p.staticValue(keys::FlipH, false).toBool() || p.staticValue(keys::FlipV, false).toBool();
    case Section::Cropping:
        for (const QString* key : kCropKeys) {
            if (differsFromDefault(p, *key, 0.0))
                return true;
        }
        return false;
    case Section::Masks:
        return !clip.masks.isEmpty();
    }
    return false;
}

QVector<quint64> move(ClipData& clip, Section section, TimelineData& ids, QSizeF sourcePx)
{
    QVector<quint64> created;
    if (!hasContent(clip, section))
        return created;
    const EffectRegistry& registry = EffectRegistry::instance();
    ParamSet& p = clip.transform;
    switch (section) {
    case Section::Transform: {
        EffectInstance fx
            = registry.createEffect(QLatin1String(fxid::Transform), ids.allocateId());
        // Position, anchor (= the effect's pivot) and rotation keep their units.
        fx.params.values[k::OffsetX] = valueOf(p, keys::PosX, 0.0);
        fx.params.values[k::OffsetY] = valueOf(p, keys::PosY, 0.0);
        fx.params.values[k::Rotation] = valueOf(p, keys::Rotation, 0.0);
        fx.params.values[k::CenterX] = valueOf(p, keys::AnchorX, 0.0);
        fx.params.values[k::CenterY] = valueOf(p, keys::AnchorY, 0.0);
        // Zoom is a factor, the effect's Scale a percent from 1 to 1000.
        const AnimatedValue zoomX = valueOf(p, keys::ZoomX, 1.0);
        const AnimatedValue zoomY = valueOf(p, keys::ZoomY, 1.0);
        fx.params.values[k::Scale] = converted(zoomX, 100.0, 1.0, 1000.0);
        const bool linked = zoomX == zoomY;
        fx.params.setStatic(k::LinkScale, linked);
        if (!linked)
            fx.params.values[k::ScaleY] = converted(zoomY, 100.0, 1.0, 1000.0);
        fx.params.setStatic(k::FlipH, p.staticValue(keys::FlipH, false).toBool());
        fx.params.setStatic(k::FlipV, p.staticValue(keys::FlipV, false).toBool());
        created.append(fx.id);
        clip.effects.append(std::move(fx)); // the transform acts last
        for (const QString* key : kTransformKeys)
            p.values.remove(*key);
        p.statics.remove(keys::FlipH);
        p.statics.remove(keys::FlipV);
        p.statics.remove(keys::ZoomLinked);
        break;
    }
    case Section::Cropping: {
        if (sourcePx.width() <= 0 || sourcePx.height() <= 0)
            return created;
        EffectInstance fx
            = registry.createEffect(QLatin1String(fxid::FeatheredCrop), ids.allocateId());
        // Source pixels become a percent of the picture; the fixed crop has a hard edge.
        const struct
        {
            const QString* from;
            const QString* to;
            double size;
        } rows[] = {{&keys::CropL, &k::Left, sourcePx.width()},
            {&keys::CropR, &k::Right, sourcePx.width()},
            {&keys::CropT, &k::Top, sourcePx.height()},
            {&keys::CropB, &k::Bottom, sourcePx.height()}};
        for (const auto& row : rows)
            fx.params.values[*row.to] = converted(valueOf(p, *row.from, 0.0), 100.0 / row.size, 0.0, 100.0);
        fx.params.values[k::Feather] = AnimatedValue(0.0);
        created.append(fx.id);
        clip.effects.prepend(std::move(fx)); // the crop acts on the source picture: first
        for (const QString* key : kCropKeys)
            p.values.remove(*key);
        break;
    }
    case Section::Masks:
        for (const MaskData& mask : QVector<MaskData>(clip.masks)) {
            if (const quint64 id = moveMask(clip, mask.id, ids))
                created.append(id);
        }
        break;
    }
    return created;
}

quint64 moveMask(ClipData& clip, quint64 maskId, TimelineData& ids)
{
    const auto it = std::find_if(
        clip.masks.begin(), clip.masks.end(), [maskId](const MaskData& m) { return m.id == maskId; });
    if (it == clip.masks.end())
        return 0;
    EffectInstance fx = EffectRegistry::instance().createEffect(QLatin1String(fxid::Mask), ids.allocateId());
    fx.mask = *it;
    fx.mask->id = fx.id;
    fx.enabled = it->enabled; // the effect's own switch takes over the mask's
    fx.mask->enabled = true;
    clip.masks.erase(it);
    const quint64 id = fx.id;
    clip.effects.append(std::move(fx)); // the masks act after the effects
    return id;
}

} // namespace kk::movetoeffects
