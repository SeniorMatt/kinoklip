// SPDX-License-Identifier: GPL-3.0-or-later
#include "compositing/tracking/RegionFollow.h"

#include "compositing/tracking/MaskTrackJob.h"
#include "core/VideoEffectKeys.h"

namespace kk::tracking {

namespace k = fxkeys;

MaskData regionMask(const EffectInstance& fx, int64_t frame, quint64 id)
{
    const bool ellipse = fx.params.staticValue(k::Shape).toString() == QLatin1String("ellipse");
    MaskData mask = makeMask(ellipse ? MaskShape::Ellipse : MaskShape::Rectangle, id,
        QSizeF(fx.params.value(k::Width, frame, 400), fx.params.value(k::Height, frame, 300)));
    mask.params.setBase(maskkeys::PosX, fx.params.value(k::CenterX, frame, 0));
    mask.params.setBase(maskkeys::PosY, fx.params.value(k::CenterY, frame, 0));
    return mask;
}

bool regionFromMask(EffectInstance& fx, const MaskData& mask, int64_t duration)
{
    AnimatedValue x, y, w, h;
    bool any = false;
    for (int64_t f = 0; f < duration; ++f) {
        const QRectF bounds = maskBounds(mask, f);
        if (bounds.width() <= 0 || bounds.height() <= 0)
            continue;
        any = true;
        x.setKey(f, bounds.center().x(), Interp::Linear);
        y.setKey(f, bounds.center().y(), Interp::Linear);
        w.setKey(f, bounds.width(), Interp::Linear);
        h.setKey(f, bounds.height(), Interp::Linear);
    }
    if (!any)
        return false;
    fx.params.animated(k::CenterX, 0) = x;
    fx.params.animated(k::CenterY, 0) = y;
    fx.params.animated(k::Width, 400) = w;
    fx.params.animated(k::Height, 300) = h;
    return true;
}

bool regionFromTrack(EffectInstance& fx, const ClipData& clip, const EffectInstance& track,
    int64_t offsetFrame, QSizeF frameSize, Rational fps)
{
    MaskData mask = regionMask(fx, offsetFrame, 1);
    FollowOptions o;
    o.size = true;
    if (!followMatchMove(mask, clip, track, offsetFrame, frameSize, fps, o))
        return false;
    return regionFromMask(fx, mask, clip.duration);
}

} // namespace kk::tracking
