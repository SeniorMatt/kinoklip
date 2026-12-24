// SPDX-License-Identifier: GPL-3.0-or-later
// GlComposition implementation: the node passes of the Compositing page on the GPU.
#include "render/GlComposition.h"

#include "core/VideoEffectKeys.h"
#include "magicmask/MagicMaskStore.h"
#include "removal/FillStore.h"
#include "render/FontReload.h"

#include "render/CompLoader.h"
#include "render/CompPaint.h"
#include "render/CompParticles.h"
#include "render/CompScene3D.h"
#include "render/CompTimeMath.h"

#include "core/CompOps.h"
#include "core/NodeRegistry.h"
#include "render/CompMath.h"
#include "render/Generators.h"
#include "render/RenderLog.h"

#include <QPainter>

#include <algorithm>
#include <cmath>

namespace kk::render {

namespace {

namespace k = nodekeys;

const QTransform kFullscreenNdc(2, 0, 0, 2, -1, -1);

// ---- Shaders (kFragmentHeader of GlKit is prepended: vUv, vQuad, fragColor) ----

/// Merge: foreground (through uFgMatrix: output uv -> foreground uv, antialiased at its
/// edges) times opacity, combined with the background by blend mode; then the mask mixes
/// between the background and the result. Blend functions: compmath::kBlendFunctionGlsl,
/// prepended (the same as compmath::blendChannel()).
const char* const kMergeFragment = R"(
uniform sampler2D uTex;     // background
uniform sampler2D uSecond;  // foreground
uniform sampler2D uMask;
uniform mat3 uFgMatrix;
uniform int uMode;
uniform float uOpacity;
uniform int uHasFg;
uniform int uHasMask;
uniform int uOp;
uniform float uAlphaGain;
uniform float uSubAdd;
uniform float uBurnIn;
vec3 straight(vec4 c) { return c.a > 0.0 ? c.rgb / c.a : vec3(0.0); }
void main()
{
    vec4 bg = texture(uTex, vUv);
    vec4 fg = vec4(0.0);
    if (uHasFg == 1) {
        vec2 f = (uFgMatrix * vec3(vUv, 1.0)).xy;
        vec2 px = max(fwidth(f), vec2(1e-6));
        vec2 d = min(f, 1.0 - f) / px;
        float cover = clamp(min(d.x, d.y) + 0.5, 0.0, 1.0);
        fg = texture(uSecond, f) * cover;
    }
    vec4 s0 = fg;
    fg *= uOpacity;
    fg.a *= uAlphaGain;
    float keep = 1.0 - fg.a * ((1.0 - uSubAdd) + uSubAdd * uBurnIn);
    vec4 o;
    if (uMode == 0) {
        float fgScale = 1.0, bgScale = keep;
        if (uOp == 1) { fgScale = bg.a; bgScale = 0.0; }
        else if (uOp == 2) { fgScale = 1.0 - bg.a; bgScale = 0.0; }
        else if (uOp == 3) { fgScale = bg.a; }
        else if (uOp == 4) { fgScale = 1.0 - bg.a; }
        o = fg * fgScale + bg * bgScale;
    } else {
        vec3 B = kkBlend3(uMode, straight(bg), straight(s0));
        o.rgb = fg.rgb * (1.0 - bg.a) + bg.rgb * keep + fg.a * bg.a * B;
        o.a = fg.a + bg.a * keep;
    }
    o = clamp(o, 0.0, 1.0);
    if (uHasMask == 1)
        o = mix(bg, o, texture(uMask, vUv).a);
    fragColor = o;
}
)";

/// Merge / Transform resampling: the input looked up through uInvMatrix (output uv -> input
/// uv) with the edge mode and filter method (compmath::kResampleGlsl prepended).
const char* const kResampleFragment = R"(
uniform sampler2D uTex;
uniform mat3 uInvMatrix;
uniform int uEdges;
uniform int uFilter;
void main()
{
    vec2 f = (uInvMatrix * vec3(vUv, 1.0)).xy;
    fragColor = kkResample(uTex, f, uEdges, uFilter);
}
)";

/// Planar Tracker corner pin: every output pixel looks up the input through the inverse of
/// the projective map (uInvMatrix: output uv -> input uv, divided by its third coordinate, which
/// the shared vertex shader cannot do for us). Edges antialiased like the Merge foreground.
const char* const kWarpFragment = R"(
uniform sampler2D uTex;
uniform mat3 uInvMatrix;
void main()
{
    vec3 h = uInvMatrix * vec3(vUv, 1.0);
    if (abs(h.z) < 1e-9) {
        fragColor = vec4(0.0);
        return;
    }
    vec2 f = h.xy / h.z;
    vec2 px = max(fwidth(f), vec2(1e-6));
    vec2 d = min(f, 1.0 - f) / px;
    float cover = clamp(min(d.x, d.y) + 0.5, 0.0, 1.0);
    fragColor = texture(uTex, f) * cover;
}
)";

/// mix(a, b, amount · mask alpha): Dissolve, and the mask input of every other node.
const char* const kMixFragment = R"(
uniform sampler2D uTex;
uniform sampler2D uSecond;
uniform sampler2D uMask;
uniform float uAmount;
uniform int uHasMask;
void main()
{
    float t = uAmount * (uHasMask == 1 ? texture(uMask, vUv).a : 1.0);
    fragColor = mix(texture(uTex, vUv), texture(uSecond, vUv), t);
}
)";

/// The Common Controls: compmath::applyCommon() on the node's input (uTex) and result (uSecond).
const char* const kCommonFragment = R"(
uniform sampler2D uTex;
uniform sampler2D uSecond;
uniform sampler2D uMask;
uniform int uHasMask;
uniform float uBlend;
uniform vec4 uChannels;   // Process R, G, B, A (0 or 1)
uniform int uMaskInverted;
uniform int uMultiply;
vec3 straight(vec4 c) { return c.a > 0.0 ? c.rgb / c.a : vec3(0.0); }
void main()
{
    vec4 in4 = texture(uTex, vUv);
    vec4 res = texture(uSecond, vUv);
    vec4 r = res;
    if (uChannels != vec4(1.0)) {
        vec3 si = straight(in4), sr = straight(res);
        float a = uChannels.a > 0.5 ? res.a : in4.a;
        r = vec4(vec3(uChannels.r > 0.5 ? sr.r : si.r, uChannels.g > 0.5 ? sr.g : si.g,
                      uChannels.b > 0.5 ? sr.b : si.b) * a, a);
    }
    if (uHasMask == 1) {
        float m = texture(uMask, vUv).a;
        if (uMaskInverted == 1)
            m = 1.0 - m;
        r = uMultiply == 1 ? r * m : mix(in4, r, m);
    }
    fragColor = mix(in4, r, uBlend);
}
)";

/// Color Corrector: compmath::applyCorrector() on the straight colour.
const char* const kCorrectorFragment = R"(
uniform sampler2D uTex;
uniform vec4 uLevels;   // in black, in white, levels gamma, (unused)
uniform vec4 uLgg;      // out black, out white, lift, gain
uniform vec2 uSat;      // gamma, saturation
vec3 straight(vec4 c) { return c.a > 0.0 ? c.rgb / c.a : vec3(0.0); }
void main()
{
    vec4 t = texture(uTex, vUv);
    if (t.a <= 0.0) {
        fragColor = vec4(0.0);
        return;
    }
    vec3 c = clamp((straight(t) - uLevels.x) / max(uLevels.y - uLevels.x, 1e-4), 0.0, 1.0);
    c = pow(c, vec3(1.0 / uLevels.z));
    c = uLgg.x + c * (uLgg.y - uLgg.x);
    c = uLgg.w * (c + uLgg.z * (1.0 - c));
    c = pow(max(c, vec3(0.0)), vec3(1.0 / uSat.x));
    float l = dot(c, vec3(0.2126, 0.7152, 0.0722));
    c = clamp(l + (c - l) * uSat.y, 0.0, 1.0);
    fragColor = vec4(c * t.a, t.a);
}
)";

/// Channel Booleans: each output channel from a source (compmath::applyChannels()).
const char* const kChannelsFragment = R"(
uniform sampler2D uTex;
uniform ivec4 uSources;
vec3 straight(vec4 c) { return c.a > 0.0 ? c.rgb / c.a : vec3(0.0); }
void main()
{
    vec4 t = texture(uTex, vUv);
    vec3 s = straight(t);
    float v[7] = float[7](s.r, s.g, s.b, t.a, dot(s, vec3(0.2126, 0.7152, 0.0722)), 0.0, 1.0);
    vec4 o = vec4(v[uSources.x], v[uSources.y], v[uSources.z], v[uSources.w]);
    fragColor = vec4(o.rgb * o.a, o.a);
}
)";

/// Luma Keyer: compmath::lumaKey() on the straight colour; the alpha is multiplied by the key.
const char* const kLumaKeyFragment = R"(
uniform sampler2D uTex;
uniform vec4 uKey;      // low, high, soft range, channel (0 R, 1 G, 2 B, 3 A, 4 luma)
uniform int uInvert;
vec3 straight(vec4 c) { return c.a > 0.0 ? c.rgb / c.a : vec3(0.0); }
void main()
{
    vec4 t = texture(uTex, vUv);
    vec3 s = straight(t);
    float v = uKey.w < 0.5 ? s.r : uKey.w < 1.5 ? s.g : uKey.w < 2.5 ? s.b
            : uKey.w < 3.5 ? t.a : dot(s, vec3(0.2126, 0.7152, 0.0722));
    float lo = uKey.z > 0.0 ? clamp((v - (uKey.x - uKey.z)) / uKey.z, 0.0, 1.0)
                            : (v >= uKey.x ? 1.0 : 0.0);
    float hi = uKey.z > 0.0 ? clamp(((uKey.y + uKey.z) - v) / uKey.z, 0.0, 1.0)
                            : (v <= uKey.y ? 1.0 : 0.0);
    float a = lo * hi;
    if (uInvert == 1)
        a = 1.0 - a;
    fragColor = t * a;
}
)";

/// Paint Mode: compmath::paintMask() of this mask (uTex) and the one plugged in (uSecond).
const char* const kPaintMaskFragment = R"(
uniform sampler2D uTex;
uniform sampler2D uSecond;
uniform int uMode;
vec4 paint(vec4 M, vec4 m)
{
    if (uMode == 1) return min(M + m, 1.0);
    if (uMode == 2) return max(M - m, 0.0);
    if (uMode == 3) return min(M, m);
    if (uMode == 4) return max(M, m);
    if (uMode == 5) return M * m;
    if (uMode == 6) return m;
    if (uMode == 7) return M + m * (1.0 - 2.0 * M);
    if (uMode == 8) return mix(M, m, vec4(greaterThan(m, vec4(0.0))));
    if (uMode == 9) return M;
    return m + M * (1.0 - m);
}
void main()
{
    fragColor = paint(texture(uSecond, vUv), texture(uTex, vUv));
}
)";

/// Fast Noise: fractal value noise in (x, y, time), cells of 1 / uScale frame widths, octaves
/// halving in size and amplitude; an integer hash keeps it identical on every GPU.
const char* const kNoiseFragment = R"(
uniform vec2 uSize;     // frame size (timeline px)
uniform vec2 uCentre;   // timeline px
uniform vec2 uRot;      // cos, sin
uniform float uScale;   // cells across the frame width
uniform int uDetail;
uniform vec2 uShape;    // contrast, brightness
uniform float uTime;
uniform uint uSeed;
uniform vec4 uColor1;   // premultiplied
uniform vec4 uColor2;
uint hash(uvec3 p)
{
    uint h = p.x * 0x8da6b343u ^ p.y * 0xd8163841u ^ p.z * 0xcb1ab31fu ^ uSeed * 0x165667b1u;
    h ^= h >> 15; h *= 0x2c1b3c6du; h ^= h >> 12; h *= 0x297a2d39u; h ^= h >> 15;
    return h;
}
float lattice(ivec3 p) { return float(hash(uvec3(p)) & 0xffffu) / 65535.0; }
float valueNoise(vec3 p)
{
    ivec3 i = ivec3(floor(p));
    vec3 f = fract(p);
    vec3 u = f * f * (3.0 - 2.0 * f);
    float a = mix(mix(lattice(i), lattice(i + ivec3(1, 0, 0)), u.x),
                  mix(lattice(i + ivec3(0, 1, 0)), lattice(i + ivec3(1, 1, 0)), u.x), u.y);
    float b = mix(mix(lattice(i + ivec3(0, 0, 1)), lattice(i + ivec3(1, 0, 1)), u.x),
                  mix(lattice(i + ivec3(0, 1, 1)), lattice(i + ivec3(1, 1, 1)), u.x), u.y);
    return mix(a, b, u.z);
}
void main()
{
    vec2 d = vUv * uSize - uCentre;
    vec2 q = vec2(uRot.x * d.x + uRot.y * d.y, -uRot.y * d.x + uRot.x * d.y) * (uScale / uSize.x);
    float sum = 0.0, amp = 1.0, norm = 0.0;
    for (int o = 0; o < uDetail; ++o) {
        sum += amp * valueNoise(vec3(q, uTime) + vec3(float(o) * 17.0));
        norm += amp;
        q *= 2.0;
        amp *= 0.5;
    }
    float v = clamp((sum / norm - 0.5) * uShape.x + 0.5 + uShape.y, 0.0, 1.0);
    fragColor = mix(uColor1, uColor2, v);
}
)";

bool build(GlKit& kit, GlProgram& program, const char* name, const char* source, QString* why)
{
    if (!program.build(kit.gl(), name, source, why))
        return false;
    GlFunctions* gl = kit.gl();
    gl->glUseProgram(program.id);
    gl->glUniform1i(program.uniform(gl, "uTex"), 0);
    gl->glUniform1i(program.uniform(gl, "uSecond"), 1);
    gl->glUniform1i(program.uniform(gl, "uMask"), 2);
    gl->glUseProgram(0);
    return true;
}

} // namespace

bool GlComposition::initialize(GlKit& kit, QString* why)
{
    GlFunctions* gl = kit.gl();
    const QByteArray merge = QByteArray(compmath::kBlendFunctionGlsl) + kMergeFragment;
    const QByteArray resample = QByteArray(compmath::kResampleGlsl) + kResampleFragment;
    if (!build(kit, m_merge, "comp.merge", merge.constData(), why)
        || !build(kit, m_mix, "comp.mix", kMixFragment, why)
        || !build(kit, m_common, "comp.common", kCommonFragment, why)
        || !build(kit, m_corrector, "comp.corrector", kCorrectorFragment, why)
        || !build(kit, m_channels, "comp.channels", kChannelsFragment, why)
        || !build(kit, m_lumaKey, "comp.lumakey", kLumaKeyFragment, why)
        || !build(kit, m_paintMask, "comp.paintmask", kPaintMaskFragment, why)
        || !build(kit, m_noise, "comp.noise", kNoiseFragment, why)
        || !build(kit, m_warp, "comp.warp", kWarpFragment, why)
        || !build(kit, m_resample, "comp.resample", resample.constData(), why)
        || !m_fx.initialize(kit, why) || !m_fxWarp.initialize(kit, why)
        || !m_puppet.initialize(kit, why)
        || !m_fxColor.initialize(kit, why)
        || !m_fxMatte.initialize(kit, why))
        return false;
    m_resampleInverse = m_resample.uniform(gl, "uInvMatrix");
    m_resampleEdges = m_resample.uniform(gl, "uEdges");
    m_resampleFilter = m_resample.uniform(gl, "uFilter");
    m_mergeOp = m_merge.uniform(gl, "uOp");
    m_mergeAlphaGain = m_merge.uniform(gl, "uAlphaGain");
    m_mergeSubAdd = m_merge.uniform(gl, "uSubAdd");
    m_mergeBurnIn = m_merge.uniform(gl, "uBurnIn");
    m_warpInverse = m_warp.uniform(gl, "uInvMatrix");
    m_mergeFgMatrix = m_merge.uniform(gl, "uFgMatrix");
    m_mergeMode = m_merge.uniform(gl, "uMode");
    m_mergeOpacity = m_merge.uniform(gl, "uOpacity");
    m_mergeHasFg = m_merge.uniform(gl, "uHasFg");
    m_mergeHasMask = m_merge.uniform(gl, "uHasMask");
    m_mixAmount = m_mix.uniform(gl, "uAmount");
    m_mixHasMask = m_mix.uniform(gl, "uHasMask");
    m_commonHasMask = m_common.uniform(gl, "uHasMask");
    m_commonBlend = m_common.uniform(gl, "uBlend");
    m_commonChannels = m_common.uniform(gl, "uChannels");
    m_commonInverted = m_common.uniform(gl, "uMaskInverted");
    m_commonMultiply = m_common.uniform(gl, "uMultiply");
    m_ccLevels = m_corrector.uniform(gl, "uLevels");
    m_ccLgg = m_corrector.uniform(gl, "uLgg");
    m_ccSat = m_corrector.uniform(gl, "uSat");
    m_chSources = m_channels.uniform(gl, "uSources");
    m_lkParams = m_lumaKey.uniform(gl, "uKey");
    m_lkInvert = m_lumaKey.uniform(gl, "uInvert");
    m_pmMode = m_paintMask.uniform(gl, "uMode");
    m_nSize = m_noise.uniform(gl, "uSize");
    m_nCentre = m_noise.uniform(gl, "uCentre");
    m_nRot = m_noise.uniform(gl, "uRot");
    m_nScale = m_noise.uniform(gl, "uScale");
    m_nDetail = m_noise.uniform(gl, "uDetail");
    m_nShape = m_noise.uniform(gl, "uShape");
    m_nTime = m_noise.uniform(gl, "uTime");
    m_nSeed = m_noise.uniform(gl, "uSeed");
    m_nColor1 = m_noise.uniform(gl, "uColor1");
    m_nColor2 = m_noise.uniform(gl, "uColor2");
    m_maskClip.masks.resize(1);
    m_stack.resize(kMaxDepth);
    m_sprites.resize(kMaxDepth);
    m_scenePictures.resize(kMaxDepth);
    for (auto& s : m_stack)
        s.reserve(16);
    return true;
}

void GlComposition::destroy(GlKit& kit)
{
    for (GlProgram* p : {&m_merge, &m_mix, &m_corrector, &m_channels, &m_noise, &m_warp, &m_resample})
        p->destroy(kit.gl());
    m_fx.destroy(kit);
    m_fxWarp.destroy(kit);
    m_puppet.destroy(kit);
    m_fxColor.destroy(kit);
    m_fxMatte.destroy(kit);
    m_stack.clear();
    m_sprites.clear();
    m_scenePictures.clear();
    m_kept.clear();
    m_scene3d.destroy(kit);
}

// ---- Evaluation ----

int GlComposition::slotOf(quint64 id) const
{
    const std::vector<Slot>& list = m_stack[size_t(m_depth)];
    for (size_t i = 0; i < list.size(); ++i) {
        if (list[i].id == id)
            return int(i);
    }
    return -1;
}

int GlComposition::inputOwner(const CompNode& node, const QString& port) const
{
    const auto it = node.inputs.constFind(port);
    if (it == node.inputs.constEnd() || !it->isConnected() || it->outputIndex != 0)
        return -1;
    const int s = slotOf(it->nodeId);
    return s < 0 ? -1 : m_stack[size_t(m_depth)][size_t(s)].owner;
}

GLuint GlComposition::textureOf(GlKit& kit, int owner) const
{
    if (owner < 0)
        return kit.transparentTexture();
    const Slot& s = m_stack[size_t(m_depth)][size_t(owner)];
    return s.target() ? s.target()->texture : kit.transparentTexture();
}

const RenderTarget* GlComposition::targetOf(int owner) const
{
    if (owner < 0)
        return nullptr;
    return m_stack[size_t(m_depth)][size_t(owner)].target();
}

void GlComposition::release(int owner)
{
    if (owner < 0)
        return;
    Slot& s = m_stack[size_t(m_depth)][size_t(owner)];
    if (--s.refs <= 0)
        s.own = PooledTarget(); // back to the pool: reused by the next node's pass
}

void GlComposition::alias(int index, int owner)
{
    std::vector<Slot>& list = m_stack[size_t(m_depth)];
    // The node's readers read the owner instead: its count grows by theirs.
    list[size_t(index)].owner = owner;
    if (owner >= 0 && owner != index)
        list[size_t(owner)].refs += list[size_t(index)].refs;
}

PooledTarget GlComposition::newTarget(GlKit& kit, const CompEval& ev, bool clear)
{
    PooledTarget t = kit.acquire(ev.size);
    kit.bindTarget(*t);
    if (clear)
        kit.clearTransparent();
    return t;
}

namespace {
struct CompHistory final : LayerHistory
{
    std::function<PooledTarget(int64_t)> at;
    PooledTarget layerAt(int64_t localFrame) override { return at(localFrame); }
};

/// Mask and fill pictures kept outside the composition: cached node pictures follow them.
quint64 storeGeneration()
{
    return magicmask::MagicMaskStore::instance().generation()
        + removal::FillStore::instance().generation();
}

/// True if the Common Controls skip the node (Blend 0 with Process When Blend Is 0.0 off).
bool commonSkips(const CompNode& n, int64_t frame)
{
    return NodeRegistry::instance().hasCommonControls(n.type)
        && compmath::commonParams(n, frame).skipped();
}
} // namespace

PooledTarget GlComposition::evaluate(GlKit& kit, const CompEval& ev, quint64 nodeId)
{
    // Re-entrant (a MediaIn of a nested clip may evaluate another composition): one slot
    // list per depth.
    if (m_depth + 1 >= kMaxDepth || !ev.comp) {
        return newTarget(kit, ev, true);
    }
    ++m_depth;
    std::vector<Slot>& list = m_stack[size_t(m_depth)];
    list.clear();
    m_sprites[size_t(m_depth)].clear();
    m_scenePictures[size_t(m_depth)].clear();
    const QVector<quint64> order = compops::evaluationOrder(*ev.comp, nodeId);
    for (quint64 id : order)
        list.push_back(Slot {id, {}, -1, 0});
    const CachePlan plan = planNodeCache(ev);
    // Reads: every connected input of every node in the pull (disabled nodes read only
    // their main input), plus the final read of the pulled node.
    for (quint64 id : order) {
        const int at = slotOf(id);
        if (!plan.needed[size_t(at)] || list[size_t(at)].kept)
            continue; // not drawn: it reads nothing
        const CompNode* n = ev.comp->node(id);
        const auto count = [&](const NodeLink& l) {
            const int s = slotOf(l.nodeId);
            if (s >= 0 && l.outputIndex == 0)
                ++list[size_t(s)].refs;
        };
        if (!n->enabled || commonSkips(*n, ev.compFrame)) {
            if (const NodeLink* main = compops::mainInputLink(*n))
                count(*main);
        } else if (compops::isTimeNode(n->type)) {
            // Its input is pulled by evaluate() again at another time, not read from here.
        } else {
            for (const NodeLink& l : n->inputs)
                count(l);
        }
    }
    PooledTarget result;
    if (!order.isEmpty()) {
        ++list.back().refs;
        for (int i = 0; i < int(order.size()); ++i) {
            if (list[size_t(i)].kept) {
                list[size_t(i)].owner = i;
                continue;
            }
            if (!plan.needed[size_t(i)])
                continue;
            evalNode(kit, ev, i);
            if (plan.store[size_t(i)])
                keepNodePicture(ev, plan.above[size_t(i)], i);
        }
        const Slot& last = list.back();
        if (last.owner >= 0) {
            Slot& s = list[size_t(last.owner)];
            if (s.own) {
                result = std::move(s.own);
            } else if (s.kept) {
                // The caller owns what it gets: an exact copy, the kept picture stays.
                result = mixPass(kit, ev, s.kept->texture, s.kept->texture, 0, 0.0f);
            }
        }
    }
    list.clear();
    --m_depth;
    if (!result)
        result = newTarget(kit, ev, true);
    return result;
}

namespace {
/// True if the node's own picture is the same on every frame for the same inputs: a node type
/// known to depend on nothing but its parameters, with none of them animated. None of these
/// types reads a file (LUT, picture, footage), so a file changed on disk cannot leave an old
/// picture; a type that does must keep the file's time stamp in Kept.
bool sameEveryFrame(const CompNode& n, const CompEval& ev)
{
    static const QSet<QString> types {nodetypes::MediaOut, nodetypes::Background, nodetypes::Text,
        nodetypes::FastNoise, nodetypes::Merge, nodetypes::Dissolve, nodetypes::Transform,
        nodetypes::Crop, nodetypes::Resize, nodetypes::Letterbox, nodetypes::ColorCorrector,
        nodetypes::ChannelBooleans, nodetypes::BrightnessContrast, nodetypes::AlphaMultiply,
        nodetypes::AlphaDivide, QStringLiteral("fx:gaussian_blur")};
    if (!types.contains(n.type) || n.path.isAnimated() || (n.type == nodetypes::Text && !ev.sources))
        return false;
    for (const AnimatedValue& v : n.params.values) {
        if (v.isAnimated() || !v.modifiers.isEmpty())
            return false;
    }
    // Seething noise moves with no keyframe.
    return n.type != nodetypes::FastNoise
        || compmath::noiseParams(n.params, ev.compFrame, ev.frame, ev.fps).time == 0.0;
}

constexpr int64_t kKeptBytes = int64_t(256) << 20;
} // namespace

GlComposition::CachePlan GlComposition::planNodeCache(const CompEval& ev)
{
    std::vector<Slot>& list = m_stack[size_t(m_depth)];
    const size_t count = list.size();
    CachePlan plan {std::vector<char>(count, 0), std::vector<char>(count, 0),
        std::vector<std::vector<const CompNode*>>(count)};
    if (count == 0 || !s_keep) {
        std::fill(plan.needed.begin(), plan.needed.end(), char(1));
        return plan;
    }
    std::vector<const CompNode*> nodes(count);
    std::vector<std::vector<int>> inputs(count);
    std::vector<char> still(count, 0), passes(count, 0), exposed(count, 0);
    for (size_t i = 0; i < count; ++i) {
        const CompNode& n = *ev.comp->node(list[i].id);
        nodes[i] = &n;
        passes[i] = !n.enabled || n.type == nodetypes::MediaOut || commonSkips(n, ev.compFrame);
        if (passes[i]) {
            const NodeLink* main = compops::mainInputLink(n);
            if (main && slotOf(main->nodeId) >= 0)
                inputs[i].push_back(slotOf(main->nodeId));
        } else if (!compops::isTimeNode(n.type)) {
            for (const NodeLink& l : n.inputs) {
                const int s = slotOf(l.nodeId);
                if (s >= 0)
                    inputs[i].push_back(s);
            }
        }
        still[i] = (passes[i] || sameEveryFrame(n, ev))
            && std::all_of(inputs[i].begin(), inputs[i].end(),
                [&](int s) { return size_t(s) < i && still[size_t(s)]; });
    }
    // Kept: the pictures that a changing node (or the caller) reads from a still branch.
    exposed[count - 1] = 1;
    for (size_t i = count; i-- > 0;) {
        for (int s : inputs[i]) {
            if (!still[i] || (passes[i] && exposed[i]))
                exposed[size_t(s)] = 1;
        }
    }
    const int fontGeneration = fonts::fontGeneration();
    plan.needed[count - 1] = 1;
    for (size_t i = count; i-- > 0;) {
        if (!plan.needed[i])
            continue;
        if (still[i] && exposed[i] && !passes[i]) {
            std::vector<char> up(count, 0);
            up[i] = 1;
            for (size_t j = i + 1; j-- > 0;) {
                if (!up[j])
                    continue;
                plan.above[i].push_back(nodes[j]);
                for (int s : inputs[j])
                    up[size_t(s)] = 1;
            }
            for (Kept& k : m_kept) {
                if (k.owner == ev.owner && k.node == nodes[i]->id && k.size == ev.size
                    && k.frame == ev.frame && k.scale == ev.scale && k.fps == ev.fps
                    && k.fonts == fontGeneration && k.stores == storeGeneration()
                    && k.format == k.target->format && k.format == GL_RGBA16F
                    && std::equal(k.nodes.begin(), k.nodes.end(), plan.above[i].begin(),
                        plan.above[i].end(),
                        [](const CompNode& a, const CompNode* b) { return a == *b; })) {
                    k.used = m_frame;
                    list[i].kept = k.target.get();
                    ++s_keptUses;
                    break;
                }
            }
            if (list[i].kept)
                continue; // nothing above it has to be drawn for this one
            plan.store[i] = 1;
        }
        for (int s : inputs[i])
            plan.needed[size_t(s)] = 1;
    }
    return plan;
}

void GlComposition::keepNodePicture(
    const CompEval& ev, const std::vector<const CompNode*>& above, int index)
{
    std::vector<Slot>& list = m_stack[size_t(m_depth)];
    const quint64 node = list[size_t(index)].id;
    if (list[size_t(index)].owner < 0)
        return;
    // A node that passed its input through (an identity effect) keeps that input's picture.
    Slot& slot = list[size_t(list[size_t(index)].owner)];
    if (!slot.own)
        return;
    const auto bytesOf = [](const Kept& k) { return targetBytes(k.size, k.target->format); };
    int64_t bytes = targetBytes(ev.size, slot.own->format);
    if (bytes > kKeptBytes)
        return;
    // A picture used in this frame may be referenced by a slot: it is neither replaced nor
    // evicted.
    for (auto it = m_kept.begin(); it != m_kept.end();) {
        if (it->owner == ev.owner && it->node == node && it->size == ev.size) {
            if (it->used == m_frame)
                return;
            it = m_kept.erase(it);
        } else {
            bytes += bytesOf(*it);
            ++it;
        }
    }
    while (bytes > kKeptBytes) {
        const auto oldest = std::min_element(m_kept.begin(), m_kept.end(),
            [](const Kept& a, const Kept& b) { return a.used < b.used; });
        if (oldest == m_kept.end() || oldest->used == m_frame)
            return;
        bytes -= bytesOf(*oldest);
        m_kept.erase(oldest);
    }
    Kept k {ev.owner, node, ev.size, ev.frame, ev.scale, ev.fps, fonts::fontGeneration(),
        slot.own->format, {}, std::move(slot.own), m_frame, storeGeneration()};
    for (const CompNode* n : above)
        k.nodes.push_back(*n);
    slot.kept = k.target.get();
    m_kept.push_back(std::move(k));
}

void GlComposition::trimNodeCache()
{
    ++m_frame;
    constexpr int64_t kIdleFrames = 120;
    std::erase_if(m_kept, [this](const Kept& k) { return m_frame - k.used > kIdleFrames; });
}

void GlComposition::evalNode(GlKit& kit, const CompEval& ev, int index)
{
    std::vector<Slot>& list = m_stack[size_t(m_depth)];
    const CompNode& n = *ev.comp->node(list[size_t(index)].id);
    const NodeDescriptor* d = NodeRegistry::instance().find(n.type);
    const auto releaseInputs = [&](bool onlyMain) {
        if (onlyMain) {
            if (d && !d->mainInput.isEmpty())
                release(inputOwner(n, d->mainInput));
            return;
        }
        for (auto it = n.inputs.constBegin(); it != n.inputs.constEnd(); ++it)
            release(inputOwner(n, it.key()));
    };
    if (d && (d->outputKind == PortKind::Particles || d->outputKind == PortKind::Scene3D)
        && n.type != nodetypes::MediaOut) {
        particleNode(kit, ev, index);
        return;
    }
    const int mainOwner = d && !d->mainInput.isEmpty() ? inputOwner(n, d->mainInput) : -1;
    if (!d || !n.enabled || n.type == nodetypes::MediaOut || commonSkips(n, ev.compFrame)) {
        if (!d && !m_warned.contains(n.type)) {
            m_warned.insert(n.type);
            qCWarning(lcRender) << "composition: unknown node type" << n.type;
        }
        // Pass-through: the node's image is its main input's (the alias takes over the read
        // this node would have made).
        alias(index, mainOwner);
        if (mainOwner >= 0)
            --list[size_t(mainOwner)].refs;
        return;
    }
    const int maskOwner = d->input(nodeports::Mask) ? inputOwner(n, nodeports::Mask) : -1;
    // Object Removal of the Magic Mask subject: the mask input says what to take out, it does
    // not limit where the effect works (spec 388).
    const bool subjectMask = d->effectId == QLatin1String(fxid::ObjectRemoval)
        && n.params.staticValue(fxkeys::RemovalMask, fxkeys::RemovalMaskShape).toString()
            == fxkeys::RemovalMaskMagic;
    PooledTarget out;
    bool handledMask = false;
    const bool common = NodeRegistry::instance().hasCommonControls(n.type);
    const compmath::CommonParams cp
        = common ? compmath::commonParams(n, ev.compFrame) : compmath::CommonParams();
    // The Common Controls pass (Blend, channels, mask options) does the mask work itself.
    const bool commonPass = common && (cp.needsPass() || (maskOwner >= 0 && cp.maskInverted));
    if (n.type == nodetypes::Loader) {
        out = loaderNode(kit, ev, n);
    } else if (compops::isTimeNode(n.type)) {
        out = timeNode(kit, ev, n);
    } else if (n.type == nodetypes::PRender) {
        out = particleRender(kit, ev, n);
    } else if (n.type == nodetypes::Renderer3D) {
        out = sceneRender(kit, ev, n);
    } else if (n.type == nodetypes::Paint) {
        out = paintNode(kit, ev, n, mainOwner);
    } else if (n.type == nodetypes::Saver) {
        // Passes its input through; the files are written only by a render of the composition
        // (CompSaverRun), never while a frame is drawn for playback.
    } else if (n.type == nodetypes::MediaIn) {
        out = newTarget(kit, ev, true);
        if (ev.sources)
            ev.sources->drawMediaIn(n, ev.compFrame, *out);
    } else if (n.type == nodetypes::Merge) {
        const int fg = inputOwner(n, nodeports::Foreground);
        out = merge(kit, ev, n, mainOwner, fg, commonPass ? -1 : maskOwner);
        handledMask = true;
    } else if (n.type == nodetypes::Tracker && inputOwner(n, nodeports::Foreground) >= 0) {
        // Foreground connected (spec 263): see CpuComposition.
        const QTransform track = compmath::trackerMatrix(n.params, ev.compFrame, ev.frame);
        out = merge(kit, ev, n, mainOwner, inputOwner(n, nodeports::Foreground),
            commonPass ? -1 : maskOwner, &track);
        handledMask = true;
    } else if (n.type == nodetypes::Dissolve) {
        const int fg = inputOwner(n, nodeports::Foreground);
        const float t = float(std::clamp(n.params.value(k::Mix, ev.compFrame, 0.0), 0.0, 1.0));
        out = mixPass(kit, ev, textureOf(kit, mainOwner), textureOf(kit, fg),
            maskOwner >= 0 && !commonPass ? textureOf(kit, maskOwner) : 0, t);
        handledMask = true;
    } else if (n.type == nodetypes::PlanarTracker
        && n.params.staticValue(k::TrackMode).toString() == trackmodes::ShapeMask) {
        out = uploadedImage(kit, ev, compmath::planarShapeMask(n.params, ev.compFrame, ev.size));
    } else if (n.type == nodetypes::Transform || n.type == nodetypes::Tracker
        || n.type == nodetypes::PlanarTracker || n.type == nodetypes::CornerPositioner) {
        out = transformNode(kit, ev, n, mainOwner);
    } else if (n.type == nodetypes::Crop || n.type == nodetypes::Resize
        || n.type == nodetypes::Letterbox) {
        out = rectNode(kit, ev, n, mainOwner);
    } else if (n.type == nodetypes::Background) {
        out = background(kit, ev, n);
    } else if (n.type == nodetypes::Text) {
        out = text(kit, ev, n);
    } else if (n.type == nodetypes::FastNoise) {
        out = noise(kit, ev, n);
    } else if (d->category == NodeCategory::Mask) {
        out = maskNode(kit, ev, n, mainOwner);
        handledMask = true; // the mask port of a mask node combines (union), see maskNode()
    } else if (n.type == nodetypes::ColorCorrector || n.type == nodetypes::ChannelBooleans
        || n.type == nodetypes::LumaKeyer || n.type == nodetypes::BrightnessContrast
        || n.type == nodetypes::AlphaMultiply || n.type == nodetypes::AlphaDivide
        || n.type == nodetypes::ChannelMapper || n.type == nodetypes::ColorCurves
        || n.type == nodetypes::HueCurves || n.type == nodetypes::CustomTool) {
        out = colorNode(kit, ev, n, mainOwner);
    } else if (n.type == nodetypes::SoftGlow || n.type == nodetypes::LightWrap
        || n.type == nodetypes::Displace || n.type == nodetypes::VectorDistort
        || n.type == nodetypes::GridWarp || n.type == nodetypes::Puppet
        || n.type == nodetypes::DeltaKeyer
        || n.type == nodetypes::UltraKeyer || n.type == nodetypes::MatteControl
        || n.type == nodetypes::VectorMotionBlur) {
        out = filterNode(kit, ev, n, mainOwner);
    } else if (!d->effectId.isEmpty()) {
        out = effectNode(kit, ev, n, mainOwner);
        handledMask = subjectMask;
    }
    if (!out) {
        // Identity (or nothing to do): pass the main input through.
        if (maskOwner >= 0)
            release(maskOwner);
        for (auto it = n.inputs.constBegin(); it != n.inputs.constEnd(); ++it) {
            if (it.key() != d->mainInput && it.key() != nodeports::Mask)
                release(inputOwner(n, it.key()));
        }
        alias(index, mainOwner);
        if (mainOwner >= 0)
            --list[size_t(mainOwner)].refs;
        return;
    }
    if (commonPass) {
        const GLuint input = d->mainInput.isEmpty() ? 0 : textureOf(kit, mainOwner);
        out = commonPassOf(kit, ev, cp, input, out->texture,
            maskOwner >= 0 && !subjectMask ? textureOf(kit, maskOwner) : 0);
    } else if (maskOwner >= 0 && !handledMask) {
        // "The effect applies only inside the mask": mix(input, effect, mask).
        const GLuint input = d->mainInput.isEmpty() ? 0 : textureOf(kit, mainOwner);
        out = mixPass(kit, ev, input, out->texture, textureOf(kit, maskOwner), 1.0f);
    }
    list[size_t(index)].own = std::move(out);
    list[size_t(index)].owner = index;
    if (!compops::isTimeNode(n.type))
        releaseInputs(false);
}

// ---- Passes ----

PooledTarget GlComposition::commonPassOf(GlKit& kit, const CompEval& ev,
    const compmath::CommonParams& c, GLuint in, GLuint result, GLuint mask)
{
    PooledTarget out = newTarget(kit, ev, false);
    kit.setBlendOver(false);
    GlFunctions* gl = kit.gl();
    gl->glUseProgram(m_common.id);
    kit.setFullscreen(m_common);
    gl->glUniform1f(m_commonBlend, c.blend);
    gl->glUniform4f(m_commonChannels, c.channels[0] ? 1.0f : 0.0f, c.channels[1] ? 1.0f : 0.0f,
        c.channels[2] ? 1.0f : 0.0f, c.channels[3] ? 1.0f : 0.0f);
    gl->glUniform1i(m_commonInverted, c.maskInverted ? 1 : 0);
    gl->glUniform1i(m_commonMultiply, c.multiplyByMask ? 1 : 0);
    gl->glUniform1i(m_commonHasMask, mask ? 1 : 0);
    kit.bindTexture(0, in ? in : kit.transparentTexture());
    kit.bindTexture(1, result);
    kit.bindTexture(2, mask ? mask : kit.transparentTexture());
    kit.drawQuad();
    return out;
}

PooledTarget GlComposition::mixPass(
    GlKit& kit, const CompEval& ev, GLuint a, GLuint b, GLuint mask, float amount)
{
    PooledTarget out = newTarget(kit, ev, false);
    kit.setBlendOver(false);
    GlFunctions* gl = kit.gl();
    gl->glUseProgram(m_mix.id);
    kit.setFullscreen(m_mix);
    gl->glUniform1f(m_mixAmount, amount);
    gl->glUniform1i(m_mixHasMask, mask ? 1 : 0);
    kit.bindTexture(0, a ? a : kit.transparentTexture());
    kit.bindTexture(1, b ? b : kit.transparentTexture());
    kit.bindTexture(2, mask ? mask : kit.transparentTexture());
    kit.drawQuad();
    return out;
}

PooledTarget GlComposition::resamplePass(GlKit& kit, const CompEval& ev, GLuint texture,
    const QTransform& inputToOutput, const compmath::Resampling& r, bool* invertible)
{
    const QTransform toUv = QTransform::fromScale(1.0 / ev.frame.width(), 1.0 / ev.frame.height());
    bool ok = false;
    const QTransform outToIn = (toUv.inverted() * inputToOutput * toUv).inverted(&ok);
    *invertible = ok;
    PooledTarget out = newTarget(kit, ev, true);
    if (!ok)
        return out; // collapsed: nothing visible
    kit.setBlendOver(false);
    GlFunctions* gl = kit.gl();
    gl->glUseProgram(m_resample.id);
    kit.setFullscreen(m_resample);
    kit.setMatrix(m_resampleInverse, outToIn);
    gl->glUniform1i(m_resampleEdges, r.edges);
    gl->glUniform1i(m_resampleFilter, r.filter);
    kit.bindTexture(0, texture);
    kit.drawQuad();
    return out;
}

PooledTarget GlComposition::blurredResample(GlKit& kit, const CompEval& ev, GLuint texture,
    const compmath::MotionBlurSamples& mb, const compmath::Resampling& rs,
    const std::function<QTransform(double)>& matrixAt)
{
    // Running weighted mean: acc = mix(acc, shot, w / (sum of the weights so far)).
    PooledTarget acc;
    float total = 0;
    for (size_t i = 0; i < mb.offsets.size(); ++i) {
        bool invertible = false;
        PooledTarget shot = resamplePass(
            kit, ev, texture, matrixAt(double(ev.compFrame) + mb.offsets[i]), rs, &invertible);
        total += mb.weights[i];
        if (!acc) {
            acc = std::move(shot);
            continue;
        }
        acc = mixPass(kit, ev, acc->texture, shot->texture, 0, mb.weights[i] / total);
    }
    return acc;
}

PooledTarget GlComposition::merge(GlKit& kit, const CompEval& ev, const CompNode& n, int bg,
    int fg, int mask, const QTransform* fgOverride)
{
    if (fg < 0)
        return {}; // nothing to put over the background: pass it through
    const ParamSet& p = n.params;
    // Output uv -> foreground uv: the inverse of foreground uv -> output uv.
    const QTransform toUv = QTransform::fromScale(1.0 / ev.frame.width(), 1.0 / ev.frame.height());
    const QTransform fgMatrix
        = fgOverride ? *fgOverride : compmath::mergeForegroundMatrix(p, ev.compFrame, ev.frame);
    const compmath::Resampling rs = fgOverride ? compmath::Resampling() : compmath::resampling(p);
    bool invertible = false;
    QTransform outToFg;
    GLuint fgTexture = textureOf(kit, fg);
    PooledTarget resampled; // the foreground already in output space (Edges / Filter Method)
    const compmath::MotionBlurSamples mb = fgOverride
        ? compmath::MotionBlurSamples()
        : compmath::motionBlurSamples(n, double(ev.compFrame));
    if (!mb.empty()) {
        resampled = blurredResample(kit, ev, fgTexture, mb, rs,
            [&](double t) { return compmath::mergeForegroundMatrix(p, t, ev.frame); });
        fgTexture = resampled->texture;
        outToFg = QTransform();
        invertible = true;
    } else if (rs.isDefault()) {
        outToFg = (toUv.inverted() * fgMatrix * toUv).inverted(&invertible);
    } else {
        resampled = resamplePass(kit, ev, fgTexture, fgMatrix, rs, &invertible);
        fgTexture = resampled->texture;
        outToFg = QTransform();
        invertible = true;
    }
    PooledTarget out = newTarget(kit, ev, false);
    kit.setBlendOver(false);
    GlFunctions* gl = kit.gl();
    gl->glUseProgram(m_merge.id);
    kit.setFullscreen(m_merge);
    kit.setMatrix(m_mergeFgMatrix, outToFg);
    const compmath::MergeParams mp = compmath::mergeParams(p, ev.compFrame);
    gl->glUniform1i(m_mergeMode, mp.mode);
    gl->glUniform1i(m_mergeOp, mp.operation);
    gl->glUniform1f(m_mergeOpacity, mp.opacity);
    gl->glUniform1f(m_mergeAlphaGain, mp.alphaGain);
    gl->glUniform1f(m_mergeSubAdd, mp.subAdd);
    gl->glUniform1f(m_mergeBurnIn, mp.burnIn);
    gl->glUniform1i(m_mergeHasFg, invertible ? 1 : 0);
    gl->glUniform1i(m_mergeHasMask, mask >= 0 ? 1 : 0);
    kit.bindTexture(0, textureOf(kit, bg));
    kit.bindTexture(1, fgTexture);
    kit.bindTexture(2, textureOf(kit, mask));
    kit.drawQuad();
    return out;
}

void GlComposition::blendLayers(GlKit& kit, GLuint background, GLuint layer, int mode)
{
    kit.setBlendOver(false);
    GlFunctions* gl = kit.gl();
    gl->glUseProgram(m_merge.id);
    kit.setFullscreen(m_merge);
    kit.setMatrix(m_mergeFgMatrix, QTransform());
    gl->glUniform1i(m_mergeMode, mode);
    gl->glUniform1i(m_mergeOp, 0);
    gl->glUniform1f(m_mergeAlphaGain, 1.0f);
    gl->glUniform1f(m_mergeSubAdd, 0.0f);
    gl->glUniform1f(m_mergeBurnIn, 0.0f);
    gl->glUniform1f(m_mergeOpacity, 1.0f);
    gl->glUniform1i(m_mergeHasFg, 1);
    gl->glUniform1i(m_mergeHasMask, 0);
    kit.bindTexture(0, background);
    kit.bindTexture(1, layer);
    kit.bindTexture(2, kit.transparentTexture());
    kit.drawQuad();
}

PooledTarget GlComposition::transformNode(
    GlKit& kit, const CompEval& ev, const CompNode& n, int input)
{
    if (input < 0)
        return {};
    QTransform m;
    if (n.type == nodetypes::PlanarTracker)
        m = compmath::planarMatrix(n.params, ev.compFrame, ev.frame);
    else if (n.type == nodetypes::CornerPositioner)
        m = compmath::cornerPositionerMatrix(n.params, ev.compFrame, ev.frame);
    else if (n.type == nodetypes::Tracker)
        m = compmath::trackerMatrix(n.params, ev.compFrame, ev.frame);
    else
        m = compmath::transformMatrix(n.params, ev.compFrame, ev.frame);
    const compmath::Resampling rs = n.type == nodetypes::Transform ? compmath::resampling(n.params)
                                                                   : compmath::Resampling();
    const compmath::MotionBlurSamples mb = n.type == nodetypes::Transform
        ? compmath::motionBlurSamples(n, double(ev.compFrame))
        : compmath::MotionBlurSamples();
    if (!mb.empty()) {
        return blurredResample(kit, ev, textureOf(kit, input), mb, rs,
            [&](double t) { return compmath::transformMatrix(n.params, t, ev.frame); });
    }
    if (m.isIdentity() && rs.isDefault())
        return {};
    if (!rs.isDefault()) {
        bool invertible = false;
        return resamplePass(kit, ev, textureOf(kit, input), m, rs, &invertible);
    }
    PooledTarget out = newTarget(kit, ev, true);
    kit.setBlendOver(false);
    if (!m.isAffine()) {
        // A corner pin in perspective: the quad blit would interpolate affinely, so look the
        // input up per output pixel through the inverse map instead.
        const QTransform toUv
            = QTransform::fromScale(1.0 / ev.frame.width(), 1.0 / ev.frame.height());
        bool invertible = false;
        const QTransform outToIn = (toUv.inverted() * m * toUv).inverted(&invertible);
        if (!invertible)
            return out; // collapsed quad: nothing visible
        GlFunctions* gl = kit.gl();
        gl->glUseProgram(m_warp.id);
        kit.setFullscreen(m_warp);
        kit.setMatrix(m_warpInverse, outToIn);
        kit.bindTexture(0, textureOf(kit, input));
        kit.drawQuad();
        return out;
    }
    // Unit quad -> timeline px -> transformed -> target px -> NDC.
    const QTransform quad = QTransform::fromScale(ev.frame.width(), ev.frame.height()) * m
        * QTransform::fromScale(ev.scale, ev.scale) * GlKit::pixelToNdc(ev.size);
    kit.blit(textureOf(kit, input), quad);
    return out;
}

PooledTarget GlComposition::rectNode(GlKit& kit, const CompEval& ev, const CompNode& n, int input)
{
    if (input < 0)
        return {};
    const QSizeF frame = ev.frame;
    const QRectF full(QPointF(0, 0), frame);
    const GLuint tex = textureOf(kit, input);
    const auto toTarget = [&](const QRectF& r) {
        return QRectF(
            r.x() * ev.scale, r.y() * ev.scale, r.width() * ev.scale, r.height() * ev.scale);
    };
    if (n.type == nodetypes::Crop) {
        const QRectF keep = compmath::cropRect(n.params, ev.compFrame, frame);
        if (keep == full)
            return {};
        PooledTarget out = newTarget(kit, ev, true);
        kit.setBlendOver(false);
        if (!keep.isEmpty()) {
            const QRectF crop(keep.x() / frame.width(), keep.y() / frame.height(),
                keep.width() / frame.width(), keep.height() / frame.height());
            kit.blit(tex, kFullscreenNdc, 1.0f, crop);
        }
        return out;
    }
    if (n.type == nodetypes::Resize) {
        const QRectF r = compmath::resizeRect(n.params, ev.compFrame, frame);
        if (r == full)
            return {};
        PooledTarget out = newTarget(kit, ev, true);
        kit.setBlendOver(false);
        kit.blit(tex, GlKit::quadToNdc(toTarget(r), ev.size));
        return out;
    }
    // Letterbox: the picture, then opaque bars outside the kept area.
    const QRectF keep = compmath::letterboxRect(n.params, ev.compFrame, frame);
    if (keep == full)
        return {};
    PooledTarget out = newTarget(kit, ev, false);
    kit.setBlendOver(false);
    kit.blit(tex, kFullscreenNdc);
    const std::array<float, 4> c = compmath::colorOf(n.params, k::Color, Qt::black);
    const QRectF bars[2] = {keep.width() < frame.width() ? QRectF(0, 0, keep.x(), frame.height())
                                                         : QRectF(0, 0, frame.width(), keep.y()),
        keep.width() < frame.width()
            ? QRectF(keep.right(), 0, frame.width() - keep.right(), frame.height())
            : QRectF(0, keep.bottom(), frame.width(), frame.height() - keep.bottom())};
    for (const QRectF& b : bars) {
        if (!b.isEmpty())
            kit.fill(GlKit::quadToNdc(toTarget(b), ev.size), c.data());
    }
    return out;
}

PooledTarget GlComposition::loaderNode(GlKit& kit, const CompEval& ev, const CompNode& n)
{
    return uploadedImage(kit, ev, CompLoader::picture(n.params, ev.compFrame, ev.size, ev.frame));
}

PooledTarget GlComposition::uploadedImage(GlKit& kit, const CompEval& ev, const QImage& image)
{
    PooledTarget out = newTarget(kit, ev, true);
    if (image.isNull())
        return out;
    GlFunctions* gl = kit.gl();
    GLuint texture = 0;
    gl->glGenTextures(1, &texture);
    kit.bindTexture(1, texture);
    gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    gl->glPixelStorei(GL_UNPACK_ROW_LENGTH, GLint(image.bytesPerLine() / 4));
    gl->glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, image.width(), image.height(), 0,
        bgraUploadFormat(gl), GL_UNSIGNED_BYTE, image.constBits());
    gl->glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
    kit.bindTarget(*out);
    kit.setBlendOver(false);
    kit.blit(texture, GlKit::quadToNdc(QRectF(QPointF(0, 0), QSizeF(ev.size)), ev.size));
    gl->glDeleteTextures(1, &texture);
    return out;
}

PooledTarget GlComposition::particleRender(GlKit& kit, const CompEval& ev, const CompNode& n)
{
    const QHash<quint64, QImage>& sprites = m_sprites[size_t(m_depth)];
    const QImage image = particles::renderNode(*ev.comp, n, ev.compFrame, ev.size,
        [&sprites](quint64 emitter) { return sprites.value(emitter); });
    return uploadedImage(kit, ev, image);
}

QImage GlComposition::readBack(GlKit& kit, int owner)
{
    const RenderTarget* t = owner >= 0 ? targetOf(owner) : nullptr;
    if (!t)
        return {};
    QImage image(t->size, QImage::Format_ARGB32_Premultiplied);
    GlFunctions* gl = kit.gl();
    gl->glBindFramebuffer(GL_READ_FRAMEBUFFER, t->fbo);
    gl->glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
    gl->glPixelStorei(GL_PACK_ALIGNMENT, 4);
    gl->glPixelStorei(GL_PACK_ROW_LENGTH, GLint(image.bytesPerLine() / 4));
    gl->glReadPixels(0, 0, t->size.width(), t->size.height(), bgraReadFormat(),
        GL_UNSIGNED_BYTE, image.bits());
    gl->glPixelStorei(GL_PACK_ROW_LENGTH, 0);
    if (glIsEs()) { // rows are padded to bytesPerLine: swap every row
        for (int y = 0; y < image.height(); ++y)
            fixBgraReadback(image.scanLine(y), image.width());
    }
    return image;
}

PooledTarget GlComposition::paintNode(GlKit& kit, const CompEval& ev, const CompNode& n, int mainOwner)
{
    const QVector<kk::paint::Stroke> strokes = kk::paint::strokesOf(n.params);
    const bool any = std::any_of(strokes.cbegin(), strokes.cend(), [&](const kk::paint::Stroke& s) {
        return s.visibleAt(ev.compFrame) && !s.points.isEmpty() && s.opacity > 0.0;
    });
    if (!any)
        return {}; // nothing to draw on this frame: the input passes through
    // The strokes are drawn by the same code as the CPU renderer, over the input read back.
    const QImage input = mainOwner >= 0 ? readBack(kit, mainOwner) : QImage();
    return uploadedImage(kit, ev, render::paint::drawStrokes(strokes, ev.compFrame, ev.size, input));
}

GLuint GlComposition::sceneTexture(quint64 key) const
{
    const RenderTarget* t = targetOf(m_scenePictures[size_t(m_depth)].value(key, -1));
    return t ? t->texture : 0;
}

QImage GlComposition::sceneImage(GlKit& kit, quint64 key)
{
    const auto read = m_sprites[size_t(m_depth)].constFind(key);
    if (read != m_sprites[size_t(m_depth)].constEnd())
        return *read;
    return readBack(kit, m_scenePictures[size_t(m_depth)].value(key, -1));
}

PooledTarget GlComposition::sceneRender(GlKit& kit, const CompEval& ev, const CompNode& n)
{
    const std::optional<scene3d::Drawing> d
        = scene3d::drawingOf(*ev.comp, n, ev.compFrame, ev.size, ev.frame, ev.scale, ev.fps);
    if (!d)
        return newTarget(kit, ev, true);
    PooledTarget out = m_scene3d.render(kit, d->scene, d->camera, ev.size, d->options,
        [this](quint64 key) { return sceneTexture(key); });
    if (out)
        return out;
    return uploadedImage(kit, ev,
        scene3d::rasterizeDrawing(*d, ev.size, [this, &kit](quint64 key) { return sceneImage(kit, key); }));
}

void GlComposition::paintOver(GlKit& kit, const RenderTarget& target, const QImage& image)
{
    GlFunctions* gl = kit.gl();
    GLuint texture = 0;
    gl->glGenTextures(1, &texture);
    kit.bindTexture(1, texture);
    gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    gl->glPixelStorei(GL_UNPACK_ROW_LENGTH, GLint(image.bytesPerLine() / 4));
    gl->glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, image.width(), image.height(), 0,
        bgraUploadFormat(gl), GL_UNSIGNED_BYTE, image.constBits());
    gl->glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
    kit.bindTarget(target);
    kit.setBlendOver(true);
    kit.blit(texture, GlKit::quadToNdc(QRectF(QPointF(0, 0), QSizeF(target.size)), target.size));
    kit.setBlendOver(false);
    gl->glDeleteTextures(1, &texture);
}

PooledTarget GlComposition::sceneView(GlKit& kit, const CompEval& ev, const CompNode& n)
{
    const scene3d::Orbit orbit = scene3d::viewerOrbit();
    const scene3d::Drawing d = scene3d::viewerDrawing(
        *ev.comp, n.id, ev.compFrame, ev.size, ev.frame, ev.scale, orbit, ev.fps);
    const PooledTarget drawn = m_scene3d.render(kit, d.scene, d.camera, ev.size, d.options,
        [this](quint64 key) { return sceneTexture(key); });
    if (!drawn) {
        return uploadedImage(kit, ev,
            scene3d::viewerNode(*ev.comp, n.id, ev.compFrame, ev.size, ev.frame, ev.scale, orbit,
                [this, &kit](quint64 key) { return sceneImage(kit, key); }, ev.fps));
    }
    PooledTarget out = uploadedImage(kit, ev, scene3d::viewerBackground(d, ev.size, orbit));
    kit.bindTarget(*out);
    kit.setBlendOver(true);
    kit.blit(drawn->texture, GlKit::quadToNdc(QRectF(QPointF(0, 0), QSizeF(ev.size)), ev.size));
    kit.setBlendOver(false);
    if (!d.scene.errors.isEmpty() || !d.scene.clouds.isEmpty()) {
        QImage over(ev.size, QImage::Format_ARGB32_Premultiplied);
        over.fill(Qt::transparent);
        QPainter p(&over);
        scene3d::paintViewerOverlay(p, d, ev.size);
        p.end();
        paintOver(kit, *out, over);
    }
    return out;
}

void GlComposition::particleNode(GlKit& kit, const CompEval& ev, int index)
{
    std::vector<Slot>& list = m_stack[size_t(m_depth)];
    const CompNode& n = *ev.comp->node(list[size_t(index)].id);
    if (n.type == nodetypes::PEmitter) {
        const int owner = inputOwner(n, nodeports::Sprite);
        const bool bitmap
            = n.params.staticValue(nodekeys::PStyle).toString() == particlestyles::Bitmap;
        if (owner >= 0 && bitmap) {
            const QImage image = readBack(kit, owner);
            if (!image.isNull())
                m_sprites[size_t(m_depth)].insert(n.id, image);
        }
        release(owner);
    } else if (scene3d::isSceneNode(n.type)) {
        // The pictures on planes and shapes stay until the evaluation ends, for GlScene3D to read
        // as textures (spec 371). When only the rasterizer draws they are read back here, right
        // after they were drawn, and their targets go back to the pool. Mesa's llvmpipe also
        // returned older contents when they were read later, after other targets were drawn.
        const bool keep = m_scene3d.isAvailable(kit);
        for (const scene3d::TextureSlot slot :
            {scene3d::ColourSlot, scene3d::RoughnessSlot, scene3d::NormalSlot}) {
            const quint64 key = scene3d::textureKey(n.id, slot);
            const int owner = inputOwner(n, scene3d::textureInput(key).second);
            if (owner < 0 || !targetOf(owner))
                continue;
            if (keep) {
                m_scenePictures[size_t(m_depth)].insert(key, owner);
            } else {
                m_sprites[size_t(m_depth)].insert(key, readBack(kit, owner));
                release(owner);
            }
        }
        if (index + 1 == int(list.size())) {
            // The node a viewer asked for: the orbit view of the scene.
            list[size_t(index)].own = sceneView(kit, ev, n);
            list[size_t(index)].owner = index;
            return;
        }
    }
    alias(index, -1);
}

PooledTarget GlComposition::timeNode(GlKit& kit, const CompEval& ev, const CompNode& n)
{
    const NodeLink* link = compops::mainInputLink(n);
    if (!link || link->outputIndex != 0)
        return newTarget(kit, ev, true);
    const double time = n.type == nodetypes::TimeSpeed
        ? timemath::speedSourceTime(n.params, ev.compFrame)
        : timemath::stretchSourceTime(n.params, ev.compFrame);
    const timemath::Taps t = timemath::taps(time, timemath::blends(n.params));
    const quint64 source = link->nodeId;
    const auto at = [&](int64_t frame) {
        CompEval sub = ev;
        sub.compFrame = frame;
        return evaluate(kit, sub, source);
    };
    PooledTarget a = at(t.from);
    if (t.single() || t.to == t.from)
        return a;
    PooledTarget b = at(t.to);
    return mixPass(kit, ev, a->texture, b->texture, 0, float(t.blend));
}

PooledTarget GlComposition::background(GlKit& kit, const CompEval& ev, const CompNode& n)
{
    if (!m_generators)
        return {};
    PooledTarget out = newTarget(kit, ev, false);
    m_generators->drawPattern(
        kit, compmath::backgroundFrame(n.params, ev.compFrame, ev.frame), ev.frame);
    return out;
}

PooledTarget GlComposition::text(GlKit& kit, const CompEval& ev, const CompNode& n)
{
    PooledTarget out = newTarget(kit, ev, true);
    QPointF offset;
    const TitleStyle style
        = compmath::textStyle(n.params, ev.compFrame, ev.size, ev.scale, ev.frame, &offset, &n.path);
    if (style.text.isEmpty() || !ev.sources)
        return out;
    QRectF rect;
    const GLuint tex = ev.sources->titleTexture(style, &rect);
    if (!tex)
        return out;
    kit.bindTarget(*out);
    kit.setBlendOver(false);
    kit.blit(tex, GlKit::quadToNdc(rect.translated(offset), ev.size));
    return out;
}

PooledTarget GlComposition::noise(GlKit& kit, const CompEval& ev, const CompNode& n)
{
    const compmath::NoiseParams np
        = compmath::noiseParams(n.params, ev.compFrame, ev.frame, ev.fps);
    PooledTarget out = newTarget(kit, ev, false);
    kit.setBlendOver(false);
    GlFunctions* gl = kit.gl();
    gl->glUseProgram(m_noise.id);
    kit.setFullscreen(m_noise);
    gl->glUniform2f(m_nSize, float(ev.frame.width()), float(ev.frame.height()));
    gl->glUniform2f(m_nCentre, float(np.centreX), float(np.centreY));
    gl->glUniform2f(m_nRot, float(np.cosA), float(np.sinA));
    gl->glUniform1f(m_nScale, float(np.scale));
    gl->glUniform1i(m_nDetail, np.detail);
    gl->glUniform2f(m_nShape, float(np.contrast), float(np.brightness));
    gl->glUniform1f(m_nTime, float(np.time));
    gl->glUniform1ui(m_nSeed, GLuint(np.seed));
    gl->glUniform4fv(m_nColor1, 1, np.color1.data());
    gl->glUniform4fv(m_nColor2, 1, np.color2.data());
    kit.drawQuad();
    return out;
}

PooledTarget GlComposition::maskNode(GlKit& kit, const CompEval& ev, const CompNode& n, int input)
{
    PooledTarget out = newTarget(kit, ev, false);
    kit.setBlendOver(false);
    const float white[4] = {1, 1, 1, 1};
    kit.fill(kFullscreenNdc, white);
    m_maskClip.masks[0] = compmath::maskOf(n, ev.compFrame, ev.frame);
    if (n.type == nodetypes::MagicMask) {
        out = uploadedImage(kit, ev,
            compmath::magicMaskImage(n, ev.compFrame, ev.size, ev.frame, ev.scale));
    } else if (m_masks && m_maskClip.masks[0].isRenderable()) {
        const MaskLayerGeometry geometry {ev.frame, ev.scale, 0.0};
        if (PooledTarget matte = m_masks->apply(kit, *out, geometry, m_maskClip, ev.compFrame))
            out = std::move(matte);
    } else {
        kit.bindTarget(*out);
        kit.clearTransparent();
    }
    if (input >= 0) {
        // The mask plugged in joins this one by the Paint Mode (Merge: the union).
        const int mode
            = std::max(0, paintmodes::index(n.params.staticValue(k::PaintMode).toString()));
        PooledTarget joined = newTarget(kit, ev, false);
        kit.setBlendOver(false);
        GlFunctions* gl = kit.gl();
        gl->glUseProgram(m_paintMask.id);
        kit.setFullscreen(m_paintMask);
        gl->glUniform1i(m_pmMode, mode);
        kit.bindTexture(0, out->texture);
        kit.bindTexture(1, textureOf(kit, input));
        kit.drawQuad();
        out = std::move(joined);
    }
    return out;
}

PooledTarget GlComposition::colorNode(GlKit& kit, const CompEval& ev, const CompNode& n, int input)
{
    if (input < 0)
        return {};
    GlFunctions* gl = kit.gl();
    const RenderTarget* inTarget = targetOf(input);
    if (!inTarget)
        return {};
    if (n.type == nodetypes::ColorCorrector) {
        const compmath::CorrectorParams c = compmath::correctorParams(n.params, ev.compFrame);
        if (c.isIdentity())
            return {};
        PooledTarget out = newTarget(kit, ev, false);
        kit.setBlendOver(false);
        gl->glUseProgram(m_corrector.id);
        kit.setFullscreen(m_corrector);
        gl->glUniform4f(m_ccLevels, c.inBlack, c.inWhite, c.levelGamma, 0.0f);
        gl->glUniform4f(m_ccLgg, c.outBlack, c.outWhite, c.lift, c.gain);
        gl->glUniform2f(m_ccSat, c.gamma, c.saturation);
        kit.bindTexture(0, textureOf(kit, input));
        kit.drawQuad();
        return out;
    }
    if (n.type == nodetypes::BrightnessContrast) {
        const compmath::BrightnessContrastParams b
            = compmath::brightnessContrastParams(n.params, ev.compFrame);
        return b.isIdentity() ? PooledTarget() : m_fxColor.brightnessContrast(kit, *inTarget, b);
    }
    if (n.type == nodetypes::AlphaMultiply || n.type == nodetypes::AlphaDivide)
        return m_fxColor.alpha(kit, *inTarget, n.type == nodetypes::AlphaDivide);
    if (n.type == nodetypes::ChannelMapper) {
        const compmath::ChannelMapperParams c = compmath::channelMapperParams(n.params, ev.compFrame);
        return c.isIdentity() ? PooledTarget() : m_fxColor.channelMapper(kit, *inTarget, c);
    }
    if (n.type == nodetypes::ColorCurves || n.type == nodetypes::HueCurves) {
        const compmath::CurvesNodeParams c = n.type == nodetypes::ColorCurves
            ? compmath::colorCurvesParams(n.params)
            : compmath::hueCurvesParams(n.params);
        return c.isIdentity() ? PooledTarget() : m_fxColor.curves(kit, *inTarget, c);
    }
    if (n.type == nodetypes::CustomTool) {
        const compmath::CustomToolParams c = compmath::customToolParams(n.params, ev.compFrame);
        if (c.isIdentity())
            return {};
        const RenderTarget* second = targetOf(inputOwner(n, nodeports::Image2));
        return m_fxColor.customTool(kit, *inTarget, second, c, n.params,
            double(ev.compFrame), ev.frame);
    }
    if (n.type == nodetypes::LumaKeyer) {
        const compmath::LumaKeyParams k = compmath::lumaKeyParams(n.params, ev.compFrame);
        PooledTarget out = newTarget(kit, ev, false);
        kit.setBlendOver(false);
        gl->glUseProgram(m_lumaKey.id);
        kit.setFullscreen(m_lumaKey);
        gl->glUniform4f(m_lkParams, k.low, k.high, k.soft, float(k.channel));
        gl->glUniform1i(m_lkInvert, k.invert ? 1 : 0);
        kit.bindTexture(0, textureOf(kit, input));
        kit.drawQuad();
        return out;
    }
    const std::array<int, 4> src = compmath::channelSources(n.params);
    if (src == std::array<int, 4> {0, 1, 2, 3})
        return {};
    PooledTarget out = newTarget(kit, ev, false);
    kit.setBlendOver(false);
    gl->glUseProgram(m_channels.id);
    kit.setFullscreen(m_channels);
    gl->glUniform4i(m_chSources, src[0], src[1], src[2], src[3]);
    kit.bindTexture(0, textureOf(kit, input));
    kit.drawQuad();
    return out;
}

PooledTarget GlComposition::filterNode(
    GlKit& kit, const CompEval& ev, const CompNode& n, int input)
{
    const RenderTarget* in = targetOf(input);
    if (!in)
        return {};
    if (n.type == nodetypes::SoftGlow) {
        const compmath::SoftGlowParams g = compmath::softGlowParams(n.params, ev.compFrame);
        return m_fx.softGlow(kit, *in, g, ev.scale);
    }
    if (n.type == nodetypes::DeltaKeyer || n.type == nodetypes::UltraKeyer
        || n.type == nodetypes::MatteControl) {
        const RenderTarget* garbage = targetOf(inputOwner(n, nodeports::GarbageMatte));
        const RenderTarget* solid = targetOf(inputOwner(n, nodeports::SolidMatte));
        if (n.type == nodetypes::MatteControl) {
            const RenderTarget* matteFg = targetOf(inputOwner(n, nodeports::Foreground));
            return m_fxMatte.matteControl(kit, m_fx, *in, matteFg, garbage, solid,
                compmath::matteControlParams(n.params, ev.compFrame), ev.scale);
        }
        const RenderTarget* plate = targetOf(inputOwner(n, nodeports::CleanPlate));
        return m_fxMatte.keyer(kit, m_fx, *in, plate, garbage, solid,
            compmath::keyerParams(n.params, ev.compFrame,
                n.type == nodetypes::UltraKeyer ? compmath::UltraKind : compmath::DeltaKind),
            ev.scale);
    }
    if (n.type == nodetypes::VectorMotionBlur) {
        const RenderTarget* map = targetOf(inputOwner(n, nodeports::Map));
        if (!map)
            return {};
        return m_fxWarp.vectorMotionBlur(
            kit, *in, *map, compmath::vectorBlurParams(n.params, ev.compFrame), ev.scale);
    }
    if (n.type == nodetypes::Puppet) {
        return m_puppet.draw(kit, *in,
            compmath::puppetWarp(n.params, double(ev.compFrame), ev.frame), ev.scale);
    }
    if (n.type == nodetypes::GridWarp) {
        return m_fxWarp.gridWarp(kit, *in,
            compmath::gridWarpParams(n.params, ev.compFrame, ev.scale, in->size.width(),
                in->size.height()));
    }
    if (n.type == nodetypes::Displace || n.type == nodetypes::VectorDistort) {
        const RenderTarget* map = targetOf(inputOwner(n, nodeports::Map));
        if (!map)
            return {};
        if (n.type == nodetypes::Displace) {
            return m_fxWarp.displace(
                kit, *in, *map, compmath::displaceParams(n.params, ev.compFrame), ev.scale);
        }
        return m_fxWarp.vectorDistort(
            kit, *in, *map, compmath::vectorDistortParams(n.params, ev.compFrame), ev.scale);
    }
    const RenderTarget* bg = targetOf(inputOwner(n, nodeports::Background));
    if (!bg)
        return {};
    return m_fx.lightWrap(kit, *in, *bg, compmath::lightWrapParams(n.params, ev.compFrame), ev.scale);
}

PooledTarget GlComposition::effectNode(GlKit& kit, const CompEval& ev, const CompNode& n, int input)
{
    if (input < 0 || !m_effects)
        return {};
    GlEffect* effect = m_effects(n.type.mid(nodetypes::EffectPrefix.size()));
    if (!effect) {
        if (!m_warned.contains(n.type)) {
            m_warned.insert(n.type);
            qCWarning(lcRender) << "composition: no GPU implementation for" << n.type;
        }
        return {};
    }
    if (effect->isIdentity(n.params, ev.compFrame))
        return {};
    const Slot& s = m_stack[size_t(m_depth)][size_t(input)];
    if (!s.target())
        return {};
    EffectInput in;
    in.layer = s.target();
    in.scale = ev.scale;
    in.localFrame = ev.compFrame;
    in.params = &n.params;
    // Node ids repeat from one composition to the next: the owning clip keeps their state apart
    // (a Shadertoy node's buffers, #46).
    in.instance = (quint64(1) << 63) | ((ev.owner & 0x3fffffff) << 32) | (quint64(n.id) & 0xffffffff);
    in.fps = ev.fps;
    if (effect->wantsChannels()) {
        for (int i = 1; i <= 3; ++i)
            in.channels[i - 1] = targetOf(inputOwner(n, nodeports::iChannel(i)));
    }
    // Effects that read other frames (Object Removal, Echo): the node's input drawn again at
    // that frame, like the Time Speed node does.
    CompHistory history;
    if (const NodeLink* link = compops::mainInputLink(n); link && link->outputIndex == 0) {
        const quint64 source = link->nodeId;
        history.at = [this, &kit, &ev, source](int64_t frame) {
            CompEval sub = ev;
            sub.compFrame = std::max<int64_t>(0, frame);
            return evaluate(kit, sub, source);
        };
        in.history = &history;
    }
    in.sourceSeconds = ev.fps > 0.0 ? double(ev.compFrame) / ev.fps : 0.0;
    if (ev.comp)
        in.magicMask = compmath::magicMaskInput(*ev.comp, n);
    return effect->apply(kit, in);
}

} // namespace kk::render
