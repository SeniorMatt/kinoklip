// SPDX-License-Identifier: GPL-3.0-or-later
// GlComposition — GPU evaluation of a Compositing page node graph (core/Composition.h) for
// one comp frame: a pull from MediaOut (or any node, for the page's viewers), each node one
// or two passes over premultiplied RGBA16F targets at comp resolution.
#pragma once

#include "core/Composition.h"
#include "render/CompMath.h"
#include "render/GlCompFilters.h"
#include "render/GlCompMatte.h"
#include "render/GlCompColor.h"
#include "render/GlCompPuppet.h"
#include "render/GlCompWarp.h"
#include "render/GlEffects.h"
#include "render/GlGenerators.h"
#include "render/GlKit.h"
#include "render/GlMasks.h"
#include "render/GlScene3D.h"
#include "render/TitleRenderer.h"

#include <atomic>
#include <QHash>
#include <QSet>
#include <QSize>
#include <QSizeF>

#include <functional>
#include <memory>
#include <vector>

namespace kk::render {

/// What a composition reads from the renderer that owns it (GlRenderer).
class CompSources
{
public:
    virtual ~CompSources() = default;
    /// Draws the picture of MediaIn @p node at comp frame @p compFrame into @p target (cleared,
    /// comp size): the source fitted into the frame like a clip at zoom 1. False if there is
    /// nothing to draw (offline media, not decoded). May bind other targets meanwhile.
    virtual bool drawMediaIn(const CompNode& node, int64_t compFrame, const RenderTarget& target)
        = 0;
    /// A cached texture of @p style (TitleRenderer); 0 on failure. @p rect: where the image
    /// lies in the canvas (output px).
    virtual GLuint titleTexture(const TitleStyle& style, QRectF* rect) = 0;
};

/// One evaluation request.
struct CompEval
{
    const Composition* comp = nullptr;
    int64_t compFrame = 0; ///< clip-local frame (keyframes)
    quint64 owner = 0; ///< the clip that holds the composition (0 = none): keeps node state apart
    QSizeF frame; ///< timeline size (node units)
    QSize size; ///< target pixels (frame × scale)
    double scale = 1.0; ///< target pixels per timeline pixel
    double fps = 25.0;
    CompSources* sources = nullptr;
};

/// Evaluator of compositions (render thread only, like GlKit).
///
/// Approach: compops::evaluationOrder() gives the nodes the pulled node depends on in
/// dependency order; every node is evaluated once per call (the per-frame cache), and its
/// target is released as soon as the last node reading it has run (reference counts), so a
/// chain of ten nodes needs only two or three live targets. Disabled nodes, identity effects
/// and MediaOut alias their main input (no pass). Mask inputs multiply the node's effect:
/// result = mix(input, effect, mask alpha), done in the node's own pass where it has one
/// (Merge) or in one extra mix pass. See src/render/readme.md, "Compositions".
class GlComposition
{
public:
    /// Compiles the programs. False with a reason.
    bool initialize(GlKit& kit, QString* why);
    void destroy(GlKit& kit);
    /// Once per frame, and when the renderer gives up its memory: the caches of the 3D scenes.
    void trim(GlKit& kit)
    {
        m_scene3d.trim(kit);
        trimNodeCache();
    }
    void releaseCaches(GlKit& kit)
    {
        m_scene3d.releaseCaches(kit);
        m_kept.clear();
    }
    void dropPictures()
    {
        m_scene3d.dropPictures();
        m_kept.clear();
    }
    /// Node pictures taken from the cache instead of being drawn again, in this process (tests).
    [[nodiscard]] static int keptPictureUses() { return s_keptUses; }
    /// Off: every node is drawn every time (tests and measurements).
    static void setKeepNodePictures(bool on) { s_keep = on; }
    /// The renderer's effect lookup (descriptor id -> effect, nullptr when there is none; the
    /// renderer builds an effect on its first use), masks and generators (owned by the
    /// renderer, alive while this is used).
    void setShared(
        std::function<GlEffect*(const QString&)> effects, GlMasks* masks, GlGenerators* generators)
    {
        m_effects = std::move(effects);
        m_masks = masks;
        m_generators = generators;
    }

    /// The image of node @p nodeId at the request's frame, as a new target of `ev.size`
    /// (premultiplied RGBA16F; transparent where the node draws nothing). An unknown node
    /// gives a transparent target.
    [[nodiscard]] PooledTarget evaluate(GlKit& kit, const CompEval& ev, quint64 nodeId);

    /// The Merge node's blend of two full-frame pictures: @p layer (premultiplied, its
    /// opacity already applied) over @p background with blend mode @p mode (blendmodes::
    /// index), drawn into the bound target of the same size (blending off). The timeline's
    /// composite modes (Inspector > Composite) use it, so both pages blend alike.
    void blendLayers(GlKit& kit, GLuint background, GLuint layer, int mode);

private:
    /// Result of one node during an evaluation.
    struct Slot
    {
        quint64 id = 0;
        PooledTarget own; ///< the node's own target (empty: aliased or transparent)
        int owner = -1; ///< slot whose target is this node's image (-1 = transparent)
        int refs = 0; ///< remaining reads of `own` (counted on the owner slot)
        const RenderTarget* kept = nullptr; ///< a target of the node cache, instead of `own`
        [[nodiscard]] const RenderTarget* target() const { return own ? own.get() : kept; }
    };

    /// A node's picture kept from an earlier frame (spec 379): a node that neither has an
    /// animated parameter nor anything that changes with time above it draws the same every
    /// time, so it is drawn once. Only the last such node before a changing one is kept.
    struct Kept
    {
        quint64 owner = 0;
        quint64 node = 0;
        QSize size;
        QSizeF frame;
        double scale = 1.0;
        double fps = 25.0;
        int fonts = 0;
        GLenum format = 0; ///< of the target: what the passes draw into
        std::vector<CompNode> nodes; ///< the node and everything above it, as drawn
        PooledTarget target;
        int64_t used = 0; ///< m_frame of the last use
        quint64 stores = 0; ///< generation of the Magic Mask and fill stores
    };
    /// Which slots of the current list are drawn, taken from the cache, or kept after drawing.
    struct CachePlan
    {
        std::vector<char> needed, store;
        std::vector<std::vector<const CompNode*>> above; ///< per stored or taken slot
    };
    CachePlan planNodeCache(const CompEval& ev);
    void keepNodePicture(const CompEval& ev, const std::vector<const CompNode*>& above, int index);
    void trimNodeCache();

    void evalNode(GlKit& kit, const CompEval& ev, int index);
    /// Index into m_slots of node @p id, or -1.
    [[nodiscard]] int slotOf(quint64 id) const;
    /// The image slot of input @p port of @p node (-1 = transparent / not connected).
    [[nodiscard]] int inputOwner(const CompNode& node, const QString& port) const;
    [[nodiscard]] GLuint textureOf(GlKit& kit, int owner) const;
    /// Drops one read of @p owner's target (released when no read is left).
    void release(int owner);
    /// Gives slot @p index the image of slot @p owner (pass-through).
    void alias(int index, int owner);

    PooledTarget newTarget(GlKit& kit, const CompEval& ev, bool clear);
    /// mix(a, b, amount · mask alpha) into a new target (a / b / mask may be 0 = transparent
    /// or, for the mask, "everywhere").
    PooledTarget mixPass(
        GlKit& kit, const CompEval& ev, GLuint a, GLuint b, GLuint mask, float amount);

    /// The Common Controls (compmath::applyCommon()) of the result @p result of a node whose
    /// main input is @p in (0 = transparent); @p mask 0 = no Effect Mask.
    PooledTarget commonPassOf(GlKit& kit, const CompEval& ev, const compmath::CommonParams& c,
        GLuint in, GLuint result, GLuint mask);

    /// @p texture drawn through @p inputToOutput (timeline px) by the per-pixel resampler.
    PooledTarget resamplePass(GlKit& kit, const CompEval& ev, GLuint texture,
        const QTransform& inputToOutput, const compmath::Resampling& r, bool* invertible);
    /// @p texture resampled at every motion blur sample (matrixAt(frame) = input to output) and
    /// averaged with the sample weights.
    PooledTarget blurredResample(GlKit& kit, const CompEval& ev, GLuint texture,
        const compmath::MotionBlurSamples& mb, const compmath::Resampling& rs,
        const std::function<QTransform(double)>& matrixAt);
    /// @p fgOverride: a Tracker's foreground matrix (spec 263) instead of the Merge node's own.
    PooledTarget merge(GlKit& kit, const CompEval& ev, const CompNode& n, int bg, int fg, int mask,
        const QTransform* fgOverride = nullptr);
    PooledTarget transformNode(GlKit& kit, const CompEval& ev, const CompNode& n, int input);
    PooledTarget rectNode(GlKit& kit, const CompEval& ev, const CompNode& n, int input);
    /// Loader: the clip frame (CompLoader) uploaded into a new target.
    PooledTarget loaderNode(GlKit& kit, const CompEval& ev, const CompNode& n);
    /// @p image (premultiplied ARGB32, any size: stretched to the frame) uploaded into a new target.
    PooledTarget uploadedImage(GlKit& kit, const CompEval& ev, const QImage& image);
    /// pRender: the particle stream simulated and drawn like the CPU renderer does (the same
    /// code, spec 129), uploaded into a new target.
    PooledTarget particleRender(GlKit& kit, const CompEval& ev, const CompNode& n);
    /// Particle nodes make no picture; a pEmitter with a Bitmap style keeps its Sprite input's
    /// picture (read back from the GPU) for pRender.
    void particleNode(GlKit& kit, const CompEval& ev, int index);
    /// @p owner's target read back as a premultiplied picture (null for no target).
    QImage readBack(GlKit& kit, int owner);
    /// Paint (spec 131): the strokes drawn by render/CompPaint over the input read back; empty
    /// (the input passes through) when no stroke is visible at the frame.
    PooledTarget paintNode(GlKit& kit, const CompEval& ev, const CompNode& n, int mainOwner);
    /// The node picture a scene object reads (scene3d::textureKey()): its texture, or 0.
    [[nodiscard]] GLuint sceneTexture(quint64 key) const;
    /// The same, read back for the software rasterizer.
    [[nodiscard]] QImage sceneImage(GlKit& kit, quint64 key);
    /// The 3D viewer's picture of scene node @p node: grid, scene, clouds and errors.
    PooledTarget sceneView(GlKit& kit, const CompEval& ev, const CompNode& node);
    /// @p image (premultiplied ARGB32 of the target's size) drawn over the bound @p target.
    void paintOver(GlKit& kit, const RenderTarget& target, const QImage& image);
    /// Renderer3D: the scene drawn by GlScene3D (spec 371), or by the software rasterizer (spec
    /// 130) and uploaded, into a new target.
    PooledTarget sceneRender(GlKit& kit, const CompEval& ev, const CompNode& n);
    /// Time Speed / Time Stretcher: the input pulled again at the mapped frame (and the next
    /// one, mixed, with Blend interpolation).
    PooledTarget timeNode(GlKit& kit, const CompEval& ev, const CompNode& n);
    PooledTarget background(GlKit& kit, const CompEval& ev, const CompNode& n);
    PooledTarget text(GlKit& kit, const CompEval& ev, const CompNode& n);
    PooledTarget noise(GlKit& kit, const CompEval& ev, const CompNode& n);
    PooledTarget maskNode(GlKit& kit, const CompEval& ev, const CompNode& n, int input);
    PooledTarget colorNode(GlKit& kit, const CompEval& ev, const CompNode& n, int input);
    PooledTarget effectNode(GlKit& kit, const CompEval& ev, const CompNode& n, int input);
    /// Soft Glow, Light Wrap and the other nodes of GlCompFilters.
    PooledTarget filterNode(GlKit& kit, const CompEval& ev, const CompNode& n, int input);
    /// The target of slot @p owner, nullptr when it is transparent.
    [[nodiscard]] const RenderTarget* targetOf(int owner) const;

    std::function<GlEffect*(const QString&)> m_effects;
    GlMasks* m_masks = nullptr;
    GlGenerators* m_generators = nullptr;

    GlCompFilters m_fx;
    GlCompWarp m_fxWarp;
    GlCompPuppet m_puppet;
    GlCompColor m_fxColor;
    GlCompMatte m_fxMatte;
    GlScene3D m_scene3d;
    GlProgram m_merge;
    GLint m_mergeFgMatrix = -1, m_mergeMode = -1, m_mergeOpacity = -1, m_mergeHasFg = -1,
          m_mergeHasMask = -1;
    GlProgram m_mix;
    GLint m_mixAmount = -1, m_mixHasMask = -1;
    GlProgram m_common;
    GLint m_commonHasMask = -1, m_commonBlend = -1, m_commonChannels = -1, m_commonInverted = -1,
          m_commonMultiply = -1;
    GlProgram m_corrector;
    GLint m_ccLevels = -1, m_ccLgg = -1, m_ccSat = -1;
    GlProgram m_channels;
    GLint m_chSources = -1;
    GlProgram m_lumaKey, m_paintMask;
    GLint m_lkParams = -1, m_lkInvert = -1, m_pmMode = -1;
    GlProgram m_resample;
    GLint m_resampleInverse = -1, m_resampleEdges = -1, m_resampleFilter = -1;
    GLint m_mergeOp = -1, m_mergeAlphaGain = -1, m_mergeSubAdd = -1, m_mergeBurnIn = -1;
    GlProgram m_warp;
    GLint m_warpInverse = -1;
    GlProgram m_noise;
    GLint m_nSize = -1, m_nCentre = -1, m_nRot = -1, m_nScale = -1, m_nDetail = -1, m_nShape = -1,
          m_nTime = -1, m_nSeed = -1, m_nColor1 = -1, m_nColor2 = -1;

    // Per-evaluation scratch (capacity reused): one slot list per re-entry depth (a MediaIn
    // showing a nested timeline may evaluate another composition while this one runs).
    static constexpr int kMaxDepth = 18;
    std::vector<std::vector<Slot>> m_stack;
    std::vector<QHash<quint64, QImage>> m_sprites; ///< per depth: pEmitter id -> its Sprite picture
    /// Per depth: scene3d::textureKey() -> the slot whose target is that picture (kept until
    /// the evaluation ends).
    std::vector<QHash<quint64, int>> m_scenePictures;
    std::vector<Kept> m_kept;
    int64_t m_frame = 0; ///< trim() calls so far
    static inline std::atomic<int> s_keptUses {0};
    static inline std::atomic<bool> s_keep {true};
    int m_depth = 0; ///< current list (0 = unused, 1 = outermost evaluation)
    ClipData m_maskClip; ///< carries one MaskData for GlMasks::apply()
    QSet<QString> m_warned; ///< node types without a GPU implementation, reported once
};

} // namespace kk::render
