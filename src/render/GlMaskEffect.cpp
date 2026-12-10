// SPDX-License-Identifier: GPL-3.0-or-later
// GlMaskEffect — the Mask effect (GitHub issue 48): multiplies the layer, as the effects above it
// in the stack left it, by the matte of the effect's shape (EffectInstance::mask). The matte maths
// is the clip mask pass of GlMasks; only the place in the pipeline differs (here: where the effect
// stands in the stack, there: after the whole stack and the grade).
#include "core/VideoEffectKeys.h"
#include "render/GlEffects.h"
#include "render/GlMasks.h"

#include <cmath>

namespace kk::render {

namespace {

class MaskEffect final : public GlEffect
{
public:
    bool initialize(GlKit& kit, QString* why) override { return m_masks.initialize(kit, why); }
    void destroy(GlKit& kit) override { m_masks.destroy(kit); }

    PooledTarget apply(GlKit& kit, const EffectInput& in) override
    {
        if (!in.mask || !in.layer || in.scale <= 0.0)
            return {};
        // The content is the layer without its margin (see EffectInput::paddingPx).
        const double scale = in.scale;
        const MaskLayerGeometry geometry {
            QSizeF((in.layer->size.width() - 2.0 * in.paddingPx) / scale,
                (in.layer->size.height() - 2.0 * in.paddingPx) / scale),
            scale, in.paddingPx};
        if (in.maskRun && in.maskRun->size() > 1)
            return m_masks.applyList(kit, *in.layer, geometry, *in.maskRun, in.localFrame);
        return m_masks.applyOne(kit, *in.layer, geometry, *in.mask, in.localFrame);
    }

private:
    GlMasks m_masks;
};

const GlEffectFactory kMaskTable[] = {
    {fxid::Mask, [] { return std::unique_ptr<GlEffect>(std::make_unique<MaskEffect>()); }},
};

} // namespace

std::span<const GlEffectFactory> maskGlEffects()
{
    return kMaskTable;
}

} // namespace kk::render
