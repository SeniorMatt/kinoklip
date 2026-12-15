// SPDX-License-Identifier: GPL-3.0-or-later
// GlGrade — the GPU pass of the Color page grade: evaluates a PreparedGrade (render/GradeEval.h)
// node by node over a premultiplied RGBA16F picture (a clip's layer or the timeline
// composite). The GLSL mirrors core/GradeMath.cpp and render/GradeEval.cpp exactly.
#pragma once

#include "render/GlEffects.h"
#include "render/GlKit.h"
#include "render/GradeEval.h"

#include <map>
#include <memory>
#include <vector>

namespace kk::render {

/// GPU grade pass. Cost per frame: one fullscreen pass per correcting corrector (plus one
/// key pass for keyed nodes under a Layer mixer), one per mixer input; curve tables, LUTs
/// and polygon points go through small textures (uploaded only when they change). Render
/// thread only (like GlKit).
class GlGrade
{
public:
    /// Compiles the programs and creates the table textures. @return false with a reason.
    bool initialize(GlKit& kit, QString* why);
    void destroy(GlKit& kit);
    /// How node effects (PreparedGradeNode::effects) find their GPU implementation by type; the
    /// renderer sets it. Without it the effects are skipped.
    void setEffectLookup(std::function<GlEffect*(const QString&)> lookup)
    {
        m_effects = std::move(lookup);
    }

    /// Applies @p grade to @p input (premultiplied RGBA16F; pixel (x, y) of the target is the
    /// pixel grid the grade was prepared for). Returns a new pooled target of the same size,
    /// or an empty handle when nothing changes.
    [[nodiscard]] PooledTarget apply(
        GlKit& kit, const RenderTarget& input, const PreparedGrade& grade);

private:
    /// Uniform locations of the corrector program.
    struct CorrectorUniforms
    {
        GLint mode = -1, corrects = -1, primaries = -1;
        GLint lift = -1, gamma = -1, gain = -1, offset = -1;
        GLint contrast = -1, pivot = -1, saturation = -1, temperature = -1, tint = -1;
        GLint softClipOn = -1, softClip = -1;
        GLint logOn = -1, logS = -1, logM = -1, logH = -1, logO = -1, logRange = -1, shadHi = -1,
            boost = -1;
        GLint lumMix = -1, hue = -1, curveMask = -1, mixer = -1, mixM = -1, mixGrey = -1;
        GLint hdr = -1, hdrStops = -1, hdrSat = -1, hdrEdge = -1, hdrFall = -1, hdrBlack = -1;
        GLint warpOn = -1, warpSize = -1;
        GLint agx = -1, agxIn = -1, agxLook = -1, agxOut = -1, agxExp = -1;
        GLint lutMode = -1, lutN = -1, lutMin = -1, lutMax = -1;
        GLint keyed = -1, mix = -1;
        GLint qual = -1, qualInvert = -1, qualUse = -1, qualHue = -1, qualSat = -1, qualLum = -1;
        GLint winCount = -1, winShape = -1, winInvert = -1, winOpacity = -1, winGeom = -1;
        GLint winRotSoft = -1, winPoints = -1;
        GLint qualMode = -1, qualR = -1, qualG = -1, qualB = -1, q3Count = -1, q3 = -1, q3Range = -1;
        GLint useMatte = -1, useKeyIn = -1, keyInInvert = -1;
        GLint useMagic = -1, magicInvert = -1, magicRect = -1;
    };

    /// One Blur palette stage on @p source (premultiplied picture): a new target.
    PooledTarget blurStage(
        GlKit& kit, GLuint source, const grademath::BlurStage& stage, const QSize& size);
    /// The Matte Finesse chain of @p node's qualifier: the raw matte (corrector mode 3), then the
    /// clean / denoise / shrink-grow / blur / ratio passes. Returns the finished matte target.
    PooledTarget matteFinesse(
        GlKit& kit, const PreparedGradeNode& node, GLuint input, const QSize& size);
    /// @p matte: a finished qualifier matte replacing the node's own qualifier key (0 = none).
    /// @p keyIn: the texture of the node's key input (0 = none).
    void drawCorrector(GlKit& kit, const PreparedGradeNode& node, GLuint input, int mode,
        GLuint matte = 0, GLuint keyIn = 0);
    void uploadCurves(GlFunctions* gl, const grademath::CurveTables& tables);
    void uploadMagic(GlFunctions* gl, const std::shared_ptr<const QImage>& mask);
    void uploadWarp(GlFunctions* gl, const grademath::WarpTables& tables);
    void uploadLut(GlFunctions* gl, const std::shared_ptr<const CubeLut>& lut);
    /// Uploads the polygon points of @p node's windows; fills @p ranges (start, count) per window.
    void uploadPoints(GlFunctions* gl, const PreparedGradeNode& node, std::vector<int>& ranges);

    /// One node effect on @p current (a target holding the node's picture): the result, or an
    /// empty handle when the effect is unknown or does nothing.
    PooledTarget effectStage(GlKit& kit, const PreparedGrade& grade, const EffectInstance& effect,
        const RenderTarget& current);

    std::function<GlEffect*(const QString&)> m_effects;
    QSet<QString> m_warnedEffects;
    GlProgram m_corrector;
    CorrectorUniforms m_u;
    struct CorrectorVariant
    {
        GlProgram program;
        std::vector<CorrectorUniforms> u;
        bool failed = false;
    };
    /// Specialised corrector programs for plain nodes, keyed by the active features.
    std::map<int, CorrectorVariant> m_variants;
    static void lookupCorrector(
        GlFunctions* gl, GlProgram& prog, std::vector<CorrectorUniforms>& all, int stages);
    static void setStageUniforms(
        GlFunctions* gl, const PreparedGradeNode& n, const CorrectorUniforms& U);
    /// One pass for a run of plain consecutive corrector nodes (see canFuse in GlGrade.cpp).
    [[nodiscard]] bool drawChain(GlKit& kit, const std::vector<const PreparedGradeNode*>& nodes, GLuint input);
    std::map<std::vector<int>, CorrectorVariant> m_chains;
    GlProgram m_parallel;
    GLint m_parallelCount = -1;
    GlProgram m_layer;
    GLint m_layerConstAlpha = -1, m_layerUseKey = -1, m_layerOpaque = -1;
    GlProgram m_keyMix, m_constKey, m_channel, m_combine, m_alpha;
    GLint m_keyMixCount = -1, m_keyMixGain = -1, m_keyMixInv = -1, m_constValue = -1,
          m_channelIndex = -1, m_alphaInvert = -1;

    GlProgram m_blur, m_blurCombine, m_blurMix;
    GLint m_blurDir = -1, m_blurRadius = -1, m_blurSigma = -1;
    GlProgram m_matteMorph, m_matteMedian, m_matteRatio;
    GLint m_morphDir = -1, m_morphRadius = -1, m_morphDilate = -1, m_medianRadius = -1,
        m_ratioValue = -1;
    GLint m_combineMix = -1, m_combineSharp = -1, m_combineCoring = -1, m_combineMid = -1;

    GLuint m_curveTex = 0; ///< kCurveTableSize x kGradeCurveCount, R32F
    GLuint m_warpTex = 0; ///< Color Warper meshes, RG32F, kWarpTexWidth x kWarpTexHeight
    GLuint m_lut3d = 0;
    GLuint m_lut1d = 0;
    std::shared_ptr<const CubeLut> m_uploadedLut; ///< the table in the textures (kept alive)
    GLuint m_pointsTex = 0; ///< polygon points, RG32F, width = point count
    int m_pointsCapacity = 0;
    GLuint m_magicTex = 0; ///< the Magic Mask of the node drawn last, R8, filtered
    std::shared_ptr<const QImage> m_uploadedMagic; ///< the picture in m_magicTex (kept alive)
    std::vector<float> m_points; ///< scratch
};

} // namespace kk::render
