// SPDX-License-Identifier: GPL-3.0-or-later
// GlShaderFxEffects — the Shader FX effects of GitHub issue 51 (spec 271): Anamorphic Flare and
// Lens Water Drops. The shaders are written from the maths (an exponential-decay maximum filter
// built from doubling-stride passes; a hash-placed field of spherical-cap lenses); no
// Shadertoy code, which is CC BY-NC-SA, was read or copied. Both effects add / replace light
// like Bloom does: the added colour is premultiplied and the alpha rises with it.
//
// Anamorphic Flare: bright pass at half resolution (4 taps, threshold + knee), a small blur for
// the streak's thickness, then log2(length) passes of  out = max(in, e^(-s/L) * (in(x - s) and
// in(x + s)))  with strides s = 1, 2, 4, ... which together give exactly
// max over d of in(x - d) * e^(-|d|/L): a clean exponential streak, no gaps, 3 taps a pass.
// Lens Water Drops: one pass; cells of the Size pitch hold a drop with some probability, a
// third of them slide down and leave a trail; a second, finer grid adds mist drops.
#include "core/VideoEffectKeys.h"
#include "render/GlShaderEffect.h"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace kk::render {

namespace {

using namespace fx;
namespace k = fxkeys;

// ---- Anamorphic Flare ----

const char* const kBrightHalf = R"(
uniform sampler2D uTex;
uniform vec2 uThreshold; // threshold, knee
void main()
{
    vec2 tx = 0.5 / vec2(textureSize(uTex, 0));
    vec4 sum = vec4(0.0);
    for (int i = 0; i < 4; ++i) {
        vec2 o = vec2((i & 1) == 0 ? -tx.x : tx.x, (i & 2) == 0 ? -tx.y : tx.y);
        vec4 t = texture(uTex, vUv + o);
        sum += t * smoothstep(uThreshold.x - uThreshold.y, uThreshold.x + uThreshold.y,
                              luma(straight(t)));
    }
    fragColor = sum * 0.25;
}
)";

const char* const kStreak = R"(
uniform sampler2D uTex;
uniform vec2 uStep;   // uv of one stride
uniform float uDecay; // e^(-stride / length)
void main()
{
    vec4 c = texture(uTex, vUv);
    vec4 side = max(texture(uTex, vUv - uStep), texture(uTex, vUv + uStep));
    fragColor = max(c, side * uDecay);
}
)";

const char* const kFlareCombine = R"(
uniform sampler2D uTex;
uniform sampler2D uSecond; // the streaks
uniform sampler2D uThird;  // the bright points the streaks grow from
uniform vec3 uTint;        // tint x intensity
uniform float uIntensity;
uniform float uGhosts;     // 0 = none
void main()
{
    vec4 s = texture(uTex, vUv);
    float l = pow(luma(texture(uSecond, vUv).rgb), 1.35);
    // Blue body, white-hot where the streak is strongest.
    vec3 g = max(uTint * l + vec3(0.55 * l * l) * uIntensity, vec3(0.0));
    // Ghosts: faint copies of the bright points mirrored through the middle of the picture at
    // three scales, each a little bluer or warmer than the last (the reflections between the
    // elements of an anamorphic lens).
    if (uGhosts > 0.0) {
        vec2 d = vUv - vec2(0.5);
        vec3 acc = vec3(0.0);
        for (int i = 0; i < 3; ++i) {
            float f = 0.45 + 0.55 * float(i);
            vec3 hue = mix(uTint / max(uIntensity, 1e-3), vec3(1.0, 0.75, 0.5), 0.35 * float(i));
            acc += texture(uThird, vec2(0.5) - d * f).rgb * hue / (1.0 + float(i));
        }
        g += acc * uGhosts * uIntensity * 0.6;
    }
    float a = s.a + (1.0 - s.a) * clamp(max(g.r, max(g.g, g.b)), 0.0, 1.0);
    fragColor = vec4(min(s.rgb + g, vec3(a)), a);
}
)";

class AnamorphicFlare final : public GlEffect
{
public:
    bool initialize(GlKit& kit, QString* why) override
    {
        GlFunctions* gl = kit.gl();
        const std::string bright = std::string(kGlslCommon) + kBrightHalf;
        const std::string combine = std::string(kGlslCommon) + kFlareCombine;
        if (!m_bright.build(gl, "anamorphic_bright", bright.c_str(), why)
            || !m_streak.build(gl, "anamorphic_streak", kStreak, why)
            || !m_combine.build(gl, "anamorphic_combine", combine.c_str(), why))
            return false;
        m_threshold = m_bright.uniform(gl, "uThreshold");
        m_step = m_streak.uniform(gl, "uStep");
        m_decay = m_streak.uniform(gl, "uDecay");
        m_tint = m_combine.uniform(gl, "uTint");
        m_intensity = m_combine.uniform(gl, "uIntensity");
        m_ghosts = m_combine.uniform(gl, "uGhosts");
        gl->glUseProgram(m_bright.id);
        gl->glUniform1i(m_bright.uniform(gl, "uTex"), 0);
        gl->glUseProgram(m_streak.id);
        gl->glUniform1i(m_streak.uniform(gl, "uTex"), 0);
        gl->glUseProgram(m_combine.id);
        gl->glUniform1i(m_combine.uniform(gl, "uTex"), 0);
        gl->glUniform1i(m_combine.uniform(gl, "uSecond"), 1);
        gl->glUniform1i(m_combine.uniform(gl, "uThird"), 2);
        gl->glUseProgram(0);
        return true;
    }
    void destroy(GlKit& kit) override
    {
        m_bright.destroy(kit.gl());
        m_streak.destroy(kit.gl());
        m_combine.destroy(kit.gl());
    }
    bool isIdentity(const ParamSet& p, int64_t f) const override
    {
        return p.value(k::Intensity, f, 70) <= 0.0 || p.value(k::Length, f, 600) <= 0.0;
    }
    PooledTarget apply(GlKit& kit, const EffectInput& in) override
    {
        const ParamSet& p = *in.params;
        const int64_t f = in.localFrame;
        GlFunctions* gl = kit.gl();
        const QSize half(
            std::max(1, in.layer->size.width() / 2), std::max(1, in.layer->size.height() / 2));

        PooledTarget streak = kit.acquire(half, in.layer->format);
        kit.bindTarget(*streak);
        kit.setBlendOver(false);
        gl->glUseProgram(m_bright.id);
        kit.setFullscreen(m_bright);
        gl->glUniform2f(
            m_threshold, float(std::clamp(p.value(k::Threshold, f, 90) / 100.0, 0.0, 1.0)), 0.04f);
        kit.bindTexture(0, in.layer->texture);
        kit.drawQuad();

        const double thickness = std::max(0.0, p.value(k::Thickness, f, 4)) * in.scale * 0.2;
        if (thickness >= 0.4) {
            if (PooledTarget soft = kit.gaussianBlur(*streak, thickness))
                streak = std::move(soft);
        }

        // The bright points stay for the ghosts; the streaks grow from a copy.
        const double ghosts = std::clamp(p.value(k::Ghosts, f, 0) / 100.0, 0.0, 2.0);
        PooledTarget points;
        if (ghosts > 0.0) {
            points = std::move(streak);
            streak = kit.acquire(half, in.layer->format);
            kit.bindTarget(*streak);
            kit.setBlendOver(false);
            gl->glUseProgram(m_streak.id);
            kit.setFullscreen(m_streak);
            gl->glUniform2f(m_step, 0.f, 0.f); // zero stride: a plain copy
            gl->glUniform1f(m_decay, 1.f);
            kit.bindTexture(0, points->texture);
            kit.drawQuad();
        }

        // Exponential length in half-resolution pixels.
        const double length = std::max(0.5, p.value(k::Length, f, 600) * in.scale * 0.5);
        gl->glUseProgram(m_streak.id);
        for (double stride = 1.0; stride < 4.0 * length && stride < 2048.0; stride *= 2.0) {
            PooledTarget next = kit.acquire(half, in.layer->format);
            kit.bindTarget(*next);
            kit.setBlendOver(false);
            gl->glUseProgram(m_streak.id);
            kit.setFullscreen(m_streak);
            gl->glUniform2f(m_step, float(stride / half.width()), 0.f);
            gl->glUniform1f(m_decay, float(std::exp(-stride / length)));
            kit.bindTexture(0, streak->texture);
            kit.drawQuad();
            streak = std::move(next);
        }

        const float intensity = float(std::max(0.0, p.value(k::Intensity, f, 70)) / 100.0);
        const fxmath::Rgb tint = colorParam(p, k::Color, {0.29f, 0.55f, 1.f});
        PooledTarget out = kit.acquire(in.layer->size, in.layer->format);
        kit.bindTarget(*out);
        kit.setBlendOver(false);
        gl->glUseProgram(m_combine.id);
        kit.setFullscreen(m_combine);
        gl->glUniform3f(m_tint, tint.r * intensity, tint.g * intensity, tint.b * intensity);
        gl->glUniform1f(m_intensity, intensity);
        kit.bindTexture(0, in.layer->texture);
        gl->glUniform1f(m_ghosts, float(ghosts));
        kit.bindTexture(1, streak->texture);
        kit.bindTexture(2, points ? points->texture : streak->texture);
        kit.drawQuad();
        gl->glActiveTexture(GL_TEXTURE0);
        return out;
    }

private:
    GlProgram m_bright, m_streak, m_combine;
    GLint m_threshold = -1, m_step = -1, m_decay = -1, m_tint = -1, m_intensity = -1, m_ghosts = -1;
};

std::unique_ptr<GlEffect> makeAnamorphic()
{
    return std::make_unique<AnamorphicFlare>();
}

// ---- Lens Reflections (rewritten for issue 51: small lights now reflect) ----

// Ghosts: soft copies of the isolated bright lights, mirrored through the lens centre at
// several scales. `uSecond` is the bright map blurred by Softness, `uThird` the same blurred
// widely: their difference keeps lights and drops broad bright areas.
const char* const kReflections = R"(
uniform sampler2D uTex;
uniform sampler2D uSecond;
uniform sampler2D uThird;
uniform vec4 uP;   // reflections, -, intensity, spread
uniform vec4 uQ;   // tint rgb, colour variation
uniform vec2 uC;   // lens centre, uv
uniform vec4 uR;   // cos, sin of the axis rotation, aspect (width / height), falloff
uniform float uA;  // chromatic aberration: spread of the red / blue copies (fraction of f)
vec3 light(vec2 uv)
{
    vec2 e = smoothstep(vec2(0.0), vec2(0.08), min(uv, 1.0 - uv));
    return max(texture(uSecond, uv).rgb - 2.0 * texture(uThird, uv).rgb, 0.0) * e.x * e.y;
}
void main()
{
    vec4 t = texture(uTex, vUv);
    int n = int(uP.x);
    vec3 acc = vec3(0.0);
    for (int k = 1; k <= 8; ++k) {
        if (k > n)
            break;
        // A light at L is reflected to C - (L - C) * f: this pixel looks back at that light.
        float f = max(uP.w * float(k) / float(n), 0.05);
        vec2 d = (vUv - uC) * vec2(uR.z, 1.0);
        d = vec2(uR.x * d.x - uR.y * d.y, uR.y * d.x + uR.x * d.y) / vec2(uR.z, 1.0);
        vec3 b = vec3(light(uC - d / (f * (1.0 + uA))).r, light(uC - d / f).g,
                      light(uC - d / (f * (1.0 - uA))).b);
        vec3 hue = 0.5 + 0.5 * cos(6.2831853 * (vec3(0.0, 0.33, 0.67) + float(k) * 0.17));
        acc += b * mix(vec3(1.0), hue, uQ.w) / (1.0 + uR.w * float(k));
    }
    vec3 add = acc * uQ.rgb * uP.z * 2.5;
    float a = clamp(t.a + max(add.r, max(add.g, add.b)), 0.0, 1.0);
    fragColor = vec4(min(t.rgb + add, vec3(a)), a);
}
)";

class LensReflections final : public GlEffect
{
public:
    bool initialize(GlKit& kit, QString* why) override
    {
        GlFunctions* gl = kit.gl();
        const std::string bright = std::string(kGlslCommon) + kBrightHalf;
        const std::string ghosts = std::string(kGlslCommon) + kReflections;
        if (!m_bright.build(gl, "reflections_bright", bright.c_str(), why)
            || !m_ghosts.build(gl, "lens_reflections", ghosts.c_str(), why))
            return false;
        m_threshold = m_bright.uniform(gl, "uThreshold");
        m_p = m_ghosts.uniform(gl, "uP");
        m_q = m_ghosts.uniform(gl, "uQ");
        m_c = m_ghosts.uniform(gl, "uC");
        m_r = m_ghosts.uniform(gl, "uR");
        m_a = m_ghosts.uniform(gl, "uA");
        gl->glUseProgram(m_bright.id);
        gl->glUniform1i(m_bright.uniform(gl, "uTex"), 0);
        gl->glUseProgram(m_ghosts.id);
        gl->glUniform1i(m_ghosts.uniform(gl, "uTex"), 0);
        gl->glUniform1i(m_ghosts.uniform(gl, "uSecond"), 1);
        gl->glUniform1i(m_ghosts.uniform(gl, "uThird"), 2);
        gl->glUseProgram(0);
        return true;
    }
    void destroy(GlKit& kit) override
    {
        m_bright.destroy(kit.gl());
        m_ghosts.destroy(kit.gl());
    }
    bool isIdentity(const ParamSet& p, int64_t f) const override
    {
        return p.value(k::Intensity, f, 80) <= 0.0;
    }
    PooledTarget apply(GlKit& kit, const EffectInput& in) override
    {
        const ParamSet& p = *in.params;
        const int64_t f = in.localFrame;
        GlFunctions* gl = kit.gl();
        const QSize half(
            std::max(1, in.layer->size.width() / 2), std::max(1, in.layer->size.height() / 2));
        PooledTarget bright = kit.acquire(half, in.layer->format);
        kit.bindTarget(*bright);
        kit.setBlendOver(false);
        gl->glUseProgram(m_bright.id);
        kit.setFullscreen(m_bright);
        gl->glUniform2f(
            m_threshold, float(std::clamp(p.value(k::Threshold, f, 70) / 100.0, 0.0, 0.99)), 0.12f);
        kit.bindTexture(0, in.layer->texture);
        kit.drawQuad();
        const double sigma = std::max(kMinRadiusPx, p.value(k::Softness, f, 12) * in.scale)
            * kSigmaPerRadius * 0.5;
        PooledTarget soft = kit.gaussianBlur(*bright, std::max(sigma, 0.6));
        PooledTarget wide = kit.gaussianBlur(*bright, std::max(sigma * 6.0, 12.0));
        const RenderTarget& softT = soft ? *soft : *bright;
        const RenderTarget& wideT = wide ? *wide : *bright;

        const fxmath::Rgb tint = colorParam(p, k::Color, {1.f, 0.85f, 0.69f});
        const double w = in.layer->size.width(), h = in.layer->size.height();
        const double a = p.value(k::Rotation, f, 0) * std::numbers::pi / 180.0;
        PooledTarget out = kit.acquire(in.layer->size, in.layer->format);
        kit.bindTarget(*out);
        kit.setBlendOver(false);
        gl->glUseProgram(m_ghosts.id);
        kit.setFullscreen(m_ghosts);
        gl->glUniform4f(m_p, float(std::clamp(p.value(k::Ghosts, f, 4), 1.0, 8.0)), 0.f,
            float(p.value(k::Intensity, f, 80) / 100.0),
            float(p.value(k::Distance, f, 100) / 100.0));
        gl->glUniform4f(m_q, tint.r, tint.g, tint.b,
            float(std::clamp(p.value(k::ColorVariation, f, 60) / 100.0, 0.0, 1.0)));
        gl->glUniform2f(m_c, float(0.5 + p.value(k::CenterX, f, 0) * in.scale / w),
            float(0.5 + p.value(k::CenterY, f, 0) * in.scale / h));
        gl->glUniform4f(m_r, float(std::cos(a)), float(std::sin(a)), float(w / std::max(h, 1.0)),
            float(p.value(k::ReflectionFalloff, f, 50) / 100.0));
        gl->glUniform1f(
            m_a, float(std::clamp(p.value(k::Aberration, f, 25) / 100.0, 0.0, 1.0) * 0.08));
        kit.bindTexture(0, in.layer->texture);
        kit.bindTexture(1, softT.texture);
        kit.bindTexture(2, wideT.texture);
        kit.drawQuad();
        kit.bindTexture(2, 0);
        gl->glActiveTexture(GL_TEXTURE0);
        return out;
    }

private:
    GlProgram m_bright, m_ghosts;
    GLint m_threshold = -1, m_p = -1, m_q = -1, m_c = -1, m_r = -1, m_a = -1;
};

std::unique_ptr<GlEffect> makeLensReflections()
{
    return std::make_unique<LensReflections>();
}

// ---- Lens Water Drops ----

const char* const kWaterDrops = R"(
uniform sampler2D uTex;
uniform sampler2D uSecond;  // the picture out of focus
uniform vec4 uP;  // amount 0..1, pitch px, size variation 0..1, refraction
uniform vec4 uQ;  // time s, slide (0 / 1), speed, trails 0..1
uniform vec3 uS;  // layer width, height px, seed

// Nearest drop of one grid: best (distance / radius), its centre and radius, and the strength
// of a wet trail at q.
void dropGrid(vec2 q, float pitch, float density, bool slide, uint salt, inout float best,
              inout vec2 bc, inout float br, inout float trail)
{
    ivec2 c0 = ivec2(floor(q / pitch));
    uint seed = uint(uS.z) * 7u + salt;
    int dyLo = slide ? -3 : -1;
    for (int dy = dyLo; dy <= 1; ++dy) {
        for (int dx = -1; dx <= 1; ++dx) {
            ivec2 cell = c0 + ivec2(dx, dy);
            if (hash2(cell, seed) > density)
                continue;
            vec2 centre = (vec2(cell) + vec2(0.22 + 0.56 * hash2(cell, seed + 1u),
                                              0.22 + 0.56 * hash2(cell, seed + 2u))) * pitch;
            float r = pitch * 0.30 * mix(1.0, 0.3 + 0.7 * hash2(cell, seed + 3u), uP.z);
            float run = 0.0;
            if (slide && hash2(cell, seed + 4u) < 0.45) {
                float phase = fract(uQ.x * uQ.z * (0.05 + 0.10 * hash2(cell, seed + 5u))
                                    + hash2(cell, seed + 6u));
                run = phase * pitch * 2.4;
                centre.y += run;
                r *= smoothstep(0.0, 0.1, phase) * (1.0 - smoothstep(0.85, 1.0, phase));
                // The wet track behind the drop: narrow where it started, wider at the drop.
                float along = (q.y - (centre.y - run)) / max(run, 1.0);
                float w = r * 0.30 * smoothstep(0.0, 1.0, along);
                float across = abs(q.x - centre.x);
                if (q.y < centre.y && along > 0.0 && across < w)
                    trail = max(trail, uQ.w * (1.0 - across / max(w, 1e-3)));
            }
            if (r < 0.75)
                continue;
            float dn = length(q - centre) / r;
            if (dn < best) {
                best = dn;
                bc = centre;
                br = r;
            }
        }
    }
}

void main()
{
    vec2 q = vUv * uS.xy;
    float best = 1e3;
    vec2 bc = vec2(0.0);
    float br = 1.0;
    float trail = 0.0;
    dropGrid(q, uP.y, uP.x, uQ.y > 0.5, 0u, best, bc, br, trail);
    dropGrid(q, uP.y * 0.36, uP.x * 0.8, false, 101u, best, bc, br, trail);

    vec4 base = texture(uTex, vUv);
    // Out of focus around the drops (haze up to one radius from the rim), sharp in a trail.
    float wet = smoothstep(2.4, 1.0, best) * (1.0 - trail);
    vec4 outc = mix(base, texture(uSecond, vUv), wet);
    outc.rgb *= 1.0 + 0.10 * trail * outc.a;

    if (best < 1.0 + 1.0 / br) {
        vec2 d = (q - bc) / br;
        float dn = min(best, 1.0);
        float z = sqrt(max(1.0 - dn * dn, 0.0));
        // The drop is a small lens: it shows the picture upside down, more magnified in the
        // middle, with a hint of colour split.
        float kk = (0.6 + 0.4 * dn) * uP.w;
        vec2 src = bc - (q - bc) * kk;
        vec2 ca = (q - bc) * 0.03 * dn;
        vec4 refr;
        refr.r = texture(uTex, (src + ca) / uS.xy).r;
        refr.g = texture(uTex, src / uS.xy).g;
        refr.b = texture(uTex, (src - ca) / uS.xy).b;
        refr.a = texture(uTex, src / uS.xy).a;
        float rim = smoothstep(0.78, 1.0, dn);
        vec3 col = refr.rgb * (1.0 - 0.45 * rim);
        vec3 n = normalize(vec3(d * 0.9, z + 0.15));
        float spec = pow(max(dot(n, normalize(vec3(-0.45, -0.65, 0.62))), 0.0), 40.0) * 0.9;
        float glow = smoothstep(0.35, 0.95, dn) * max(d.y, 0.0) * 0.22;
        col += (spec + glow) * refr.a;
        float cover = clamp(br * (1.0 - best) + 0.5, 0.0, 1.0);
        outc = mix(outc, vec4(min(col, vec3(refr.a)), refr.a), cover);
    }
    fragColor = outc;
}
)";

std::unique_ptr<GlEffect> makeWaterDrops()
{
    return std::make_unique<ShaderEffect>(
        ShaderEffect::Spec {"lens_water_drops", kWaterDrops, {"uP", "uQ", "uS"},
            [](GlKit& kit, const GLint* loc, const EffectInput& in) {
                const double size = std::max(4.0, pv(in, k::Size, 70) * in.scale);
                kit.gl()->glUniform4f(loc[0],
                    float(std::clamp(pv(in, k::Amount, 55) / 100.0, 0.0, 1.0)), float(size),
                    float(std::clamp(pv(in, k::SizeVariation, 60) / 100.0, 0.0, 1.0)),
                    float(std::max(0.0, pv(in, k::Refraction, 100) / 100.0)));
                const bool slide = fxmath::boolParam(*in.params, k::Slide, true);
                kit.gl()->glUniform4f(loc[1], float(double(in.localFrame) / std::max(1.0, in.fps)),
                    slide ? 1.f : 0.f, float(std::max(0.0, pv(in, k::Speed, 100) / 100.0)),
                    float(std::clamp(pv(in, k::Trails, 60) / 100.0, 0.0, 1.0)));
                const double seed = pv(in, k::Seed, 1);
                kit.gl()->glUniform3f(loc[2], float(in.layer->size.width()),
                    float(in.layer->size.height()), float(std::max(0.0, std::floor(seed))));
            },
            [](const ParamSet& p, int64_t f) { return p.value(k::Amount, f, 55) <= 0.0; },
            [](const ParamSet& p, int64_t f, double s) {
                return p.value(k::Blur, f, 8) * s * kSigmaPerRadius;
            }});
}

const GlEffectFactory kTable[] = {
    {fxid::AnamorphicFlare, &makeAnamorphic},
    {fxid::LensWaterDrops, &makeWaterDrops},
    {fxid::LensReflections, &makeLensReflections},
};

} // namespace

std::span<const GlEffectFactory> shaderFxGlEffects()
{
    return kTable;
}

} // namespace kk::render
