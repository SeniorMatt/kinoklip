// SPDX-License-Identifier: GPL-3.0-or-later
// GlEffects — GPU implementations of the video effects of the EffectRegistry catalogue
// (v0.1: gaussian_blur, brightness_contrast, saturation, sharpen, mirror, vignette, mosaic,
// drop_shadow; v4: the keyers, colour, blur, light, stylize and distort files). To add one:
// implement GlEffect (PassEffect in GlEffectBase.h helps) and add a row to a factory table.
#pragma once

#include "core/Animation.h"
#include "core/Mask.h"
#include "render/GlKit.h"

#include <QSizeF>
#include <QString>

#include <cstdint>
#include <memory>
#include <span>
#include <vector>

namespace kk::render {

/// The clip's layer at other clip-local frames, for the effects that read other frames (Echo,
/// Strobe and the multi-frame effects of spec 60, see render/TimeEffects.h): the
/// clip's picture with the effects before the asking effect applied, rendered at the same
/// size and geometry as EffectInput::layer. Provided by the GPU renderer (GlRenderer), which
/// decodes the frames timefx::clipFrames() lists before drawing.
class LayerHistory
{
public:
    virtual ~LayerHistory() = default;
    /// The layer at @p localFrame; an empty handle if it cannot be rendered (not decoded).
    [[nodiscard]] virtual PooledTarget layerAt(int64_t localFrame) = 0;
};

/// Input of one effect application.
///
/// The "layer" is the clip's picture before its transform, at layer resolution: `scale`
/// layer pixels per timeline pixel. Effect parameters given in pixels are timeline pixels and
/// must be multiplied by `scale` (so a 10 px blur looks the same at every output size and
/// preview quality). The layer may carry a transparent margin (see GlEffect::paddingPx()).
struct EffectInput
{
    const RenderTarget* layer = nullptr; ///< premultiplied RGBA16F
    double scale = 1.0; ///< layer pixels per timeline pixel
    int64_t localFrame = 0; ///< clip-local frame for ParamSet::value()
    const ParamSet* params = nullptr;
    /// Transparent margin around the content on each side, in layer pixels (the sum of the
    /// active effects' paddingPx() times scale). The content is the layer minus this margin.
    double paddingPx = 0.0;
    double fps = 25.0; ///< timeline frame rate (animated effects: speed in cycles per second)
    /// Earlier frames of the clip (time effects); null where the renderer has none.
    LayerHistory* history = nullptr;
    /// The clip's source time at this frame, seconds (the key of stored tracks, spec 70).
    double sourceSeconds = 0.0;
    /// The clip's media file (the original, never a proxy) and whether the render must wait for
    /// the slow AI results (export, render cache) instead of drawing the unprocessed picture:
    /// Background Removal's mattes (spec 78).
    QString mediaPath;
    bool waitForAi = false;
    /// The layer may hold values above 1.0 (a float source's highlights, spec 368).
    bool extended = false;
    /// The clip's Magic Mask (the first node of its grade that has one), 0 without: Object
    /// Removal can remove that subject (spec 354).
    quint64 magicMask = 0;
    /// The shape of the Mask effect being applied (EffectInstance::mask); null for every other
    /// effect and where the caller has no clip (Color page nodes, Compositing page).
    const MaskData* mask = nullptr;
    /// Mask effects that stand next to each other in the stack form one run (GitHub issue 48):
    /// the renderer gives the whole run to the first of them and skips the others; the masks
    /// combine by their own modes (add, subtract, intersect, difference), in stack order, like the
    /// masks of the Inspector. Null or empty: @ref mask alone.
    const std::vector<const MaskData*>* maskRun = nullptr;
    /// Pictures connected to extra inputs of the effect's node (the Shadertoy node's iChannel1 to
    /// iChannel3, spec 254); null where nothing is connected and on the Edit page.
    const RenderTarget* channels[3] = {nullptr, nullptr, nullptr};
    /// Which effect instance this is (clip id and effect id mixed; a node id on the Compositing
    /// page), 0 where unknown: effects that keep pictures from frame to frame (Shadertoy buffers)
    /// keep them per instance.
    quint64 instance = 0;
};

/// One video effect, implemented as one or more fragment-shader passes over the layer.
/// Instances live on the render thread for the renderer's lifetime (stateless per frame).
class GlEffect
{
public:
    virtual ~GlEffect() = default;
    /// Compiles programs. @return false with a reason (the renderer then skips the effect).
    virtual bool initialize(GlKit& kit, QString* why) = 0;
    virtual void destroy(GlKit& kit) = 0;
    /// Transparent margin (timeline pixels) the effect needs around the content so it is not
    /// clipped (e.g. a drop shadow falling outside the clip). Default 0.
    [[nodiscard]] virtual double paddingPx(const ParamSet& params, int64_t localFrame) const
    {
        Q_UNUSED(params);
        Q_UNUSED(localFrame);
        return 0.0;
    }
    /// paddingPx() for content of @p contentPx (timeline px): effects whose margin depends
    /// on the clip's size (radial and zoom blurs) override this one. Default: paddingPx().
    [[nodiscard]] virtual double contentPaddingPx(
        const ParamSet& params, int64_t localFrame, QSizeF contentPx) const
    {
        Q_UNUSED(contentPx);
        return paddingPx(params, localFrame);
    }
    /// The node ports whose pictures go into EffectInput::channels, in that order (at most 3).
    [[nodiscard]] virtual QStringList channelPorts() const { return {}; }
    /// True if the effect recovers highlights above 1.0: an EXR clip with it (or with a grade)
    /// is drawn from its half-float picture (spec 368).
    [[nodiscard]] virtual bool extendsRange() const { return false; }
    /// True if the effect leaves the picture unchanged with these parameters (skipped).
    [[nodiscard]] virtual bool isIdentity(const ParamSet& params, int64_t localFrame) const
    {
        Q_UNUSED(params);
        Q_UNUSED(localFrame);
        return false;
    }
    /// Renders the effect of `in.layer` into a new pooled target of the same size (or returns
    /// an empty handle to keep the input unchanged).
    [[nodiscard]] virtual PooledTarget apply(GlKit& kit, const EffectInput& in) = 0;
};

/// Registration row: descriptor id (EffectRegistry, BuiltinEffects.cpp) → factory.
struct GlEffectFactory
{
    const char* id;
    std::unique_ptr<GlEffect> (*create)();
};

/// All built-in GPU effects (the single registration point: the v0.1 table in GlEffects.cpp
/// plus the tables of GlKeyers.cpp, GlColorEffects.cpp, GlBlurEffects.cpp,
/// GlStylizeEffects.cpp and GlDistortEffects.cpp).
[[nodiscard]] std::span<const GlEffectFactory> builtinGlEffects();

/// The factory of effect @p id, or nullptr when the id has none.
[[nodiscard]] const GlEffectFactory* findGlEffectFactory(const QString& id);

/// Registration tables of the v4 effect files (see builtinGlEffects()).
[[nodiscard]] std::span<const GlEffectFactory> keyerGlEffects();
[[nodiscard]] std::span<const GlEffectFactory> colorGlEffects();
[[nodiscard]] std::span<const GlEffectFactory> blurGlEffects();
[[nodiscard]] std::span<const GlEffectFactory> stylizeGlEffects();
[[nodiscard]] std::span<const GlEffectFactory> distortGlEffects();
/// Batch 2: GlGradeEffects.cpp, GlFocusEffects.cpp, GlLightEffects.cpp, GlLookEffects.cpp,
/// GlWarpEffects.cpp, GlTimeEffects.cpp.
[[nodiscard]] std::span<const GlEffectFactory> gradeGlEffects();
[[nodiscard]] std::span<const GlEffectFactory> focusGlEffects();
[[nodiscard]] std::span<const GlEffectFactory> lightGlEffects();
[[nodiscard]] std::span<const GlEffectFactory> lookGlEffects();
[[nodiscard]] std::span<const GlEffectFactory> warpGlEffects();
[[nodiscard]] std::span<const GlEffectFactory> timeGlEffects();
/// 1.2 (spec 56): GlExtraColor.cpp, GlExtraEffects.cpp.
[[nodiscard]] std::span<const GlEffectFactory> extraColorGlEffects();
/// Colour management (spec 205): GlColorManagement.cpp.
[[nodiscard]] std::span<const GlEffectFactory> colorManagementGlEffects();
[[nodiscard]] std::span<const GlEffectFactory> dctlGlEffects(); ///< GlDctl.cpp
[[nodiscard]] std::span<const GlEffectFactory> shadertoyGlEffects(); ///< GlShadertoy.cpp
[[nodiscard]] std::span<const GlEffectFactory> extraGlEffects();
/// Shader FX (GitHub issue 51): GlShaderFxEffects.cpp (Anamorphic Flare, Lens Water Drops).
[[nodiscard]] std::span<const GlEffectFactory> shaderFxGlEffects();
/// The Mask effect (GitHub issue 48): GlMaskEffect.cpp.
[[nodiscard]] std::span<const GlEffectFactory> maskGlEffects();
/// 1.2 second part (spec 57): GlDetailEffects.cpp, GlDamageEffects.cpp, GlPaintEffects.cpp,
/// GlOpticsEffects.cpp, GlUtilityEffects.cpp.
[[nodiscard]] std::span<const GlEffectFactory> detailGlEffects();
[[nodiscard]] std::span<const GlEffectFactory> damageGlEffects();
[[nodiscard]] std::span<const GlEffectFactory> paintGlEffects();
[[nodiscard]] std::span<const GlEffectFactory> opticsGlEffects();
[[nodiscard]] std::span<const GlEffectFactory> utilityGlEffects();
/// 1.2 multi-frame effects (spec 60): GlTemporalEffects.cpp, GlRepairEffects.cpp.
[[nodiscard]] std::span<const GlEffectFactory> temporalGlEffects();
[[nodiscard]] std::span<const GlEffectFactory> repairGlEffects();
/// CCTV, Digital Glitch, Drone Overlay, DSLR, DVE, Video Call, Video Camera (GlTemplateLooks.cpp).
[[nodiscard]] std::span<const GlEffectFactory> templateLookGlEffects();
/// Tracking effects (GlMeshEffects.cpp, spec 70).
[[nodiscard]] std::span<const GlEffectFactory> meshGlEffects();
/// Background Removal (GlBackgroundRemoval.cpp, spec 78).
[[nodiscard]] std::span<const GlEffectFactory> backgroundRemovalGlEffects();
/// Depth Map, Rack Focus and Relight (GlDepthEffects.cpp, spec 382).
[[nodiscard]] std::span<const GlEffectFactory> depthGlEffects();

} // namespace kk::render
