// SPDX-License-Identifier: GPL-3.0-or-later
// GlStylizeEffects — Glow, Film Grain, Chromatic Aberration, Edge Detect, Emboss and Stroke
// on the GPU. Costs: glow = 2 passes + a Gaussian blur (bounded, see GlKit); stroke = the
// exact distance field (2 passes of up to width taps per pixel) + 1 pass; the others are one pass.
#include "core/VideoEffectKeys.h"
#include "render/GlEffectBase.h"

#include <QColor>

#include <algorithm>
#include <cmath>
#include <numbers>

namespace kk::render {

namespace {

using namespace fx;
namespace k = fxkeys;

double val(const ParamSet& p, const QString& key, int64_t f, double fallback)
{
    return p.value(key, f, fallback);
}

// ---- glow ----

class Glow final : public GlEffect
{
public:
    bool initialize(GlKit& kit, QString* why) override
    {
        GlFunctions* gl = kit.gl();
        // Bright pass: the premultiplied picture where its luma is above the threshold (a
        // soft knee of ±0.1 around it).
        if (!m_bright.build(gl, "glow_bright",
                (std::string(kGlslCommon) + R"(
uniform sampler2D uTex;
uniform float uThreshold;
void main()
{
    vec4 t = texture(uTex, vUv);
    fragColor = t * smoothstep(uThreshold - 0.1, uThreshold + 0.1, luma(straight(t)));
}
)")
                    .c_str(),
                why))
            return false;
        // Same bright pass at half size: averages the 4 thresholded texels of each 2x2 block,
        // exactly what bright pass + 2x2 box downsample give, in one pass and without the
        // full-size intermediate (the downsample-while-filtering trick of Blender's glare and
        // Kdenlive/MLT's glow, which also threshold at reduced size).
        if (!m_brightHalf.build(gl, "glow_bright_half",
                (std::string(kGlslCommon) + R"(
uniform sampler2D uTex;
uniform float uThreshold;
uniform vec2 uHalfTexel; // half a source texel in uv
vec4 bright(vec2 uv)
{
    vec4 t = texture(uTex, uv);
    return t * smoothstep(uThreshold - 0.1, uThreshold + 0.1, luma(straight(t)));
}
void main()
{
    vec2 h = uHalfTexel;
    fragColor = 0.25 * (bright(vUv + vec2(-h.x, -h.y)) + bright(vUv + vec2(h.x, -h.y))
                        + bright(vUv + vec2(-h.x, h.y)) + bright(vUv + vec2(h.x, h.y)));
}
)")
                    .c_str(),
                why))
            return false;
        m_thresholdHalf = m_brightHalf.uniform(gl, "uThreshold");
        m_halfTexel = m_brightHalf.uniform(gl, "uHalfTexel");
        gl->glUseProgram(m_brightHalf.id);
        gl->glUniform1i(m_brightHalf.uniform(gl, "uTex"), 0);
        gl->glUseProgram(0);
        // Combine: add the tinted, blurred light; outside the clip's alpha it adds coverage.
        if (!m_combine.build(gl, "glow_combine", R"(
uniform sampler2D uTex;
uniform sampler2D uSecond;
uniform vec3 uTint; // colour × intensity
void main()
{
    vec4 s = texture(uTex, vUv);
    vec3 g = texture(uSecond, vUv).rgb * uTint;
    float a = s.a + (1.0 - s.a) * clamp(max(g.r, max(g.g, g.b)), 0.0, 1.0);
    fragColor = vec4(min(s.rgb + g, vec3(a)), a);
}
)",
                why))
            return false;
        m_threshold = m_bright.uniform(gl, "uThreshold");
        m_tint = m_combine.uniform(gl, "uTint");
        gl->glUseProgram(m_bright.id);
        gl->glUniform1i(m_bright.uniform(gl, "uTex"), 0);
        gl->glUseProgram(m_combine.id);
        gl->glUniform1i(m_combine.uniform(gl, "uTex"), 0);
        gl->glUniform1i(m_combine.uniform(gl, "uSecond"), 1);
        gl->glUseProgram(0);
        return true;
    }
    void destroy(GlKit& kit) override
    {
        m_bright.destroy(kit.gl());
        m_brightHalf.destroy(kit.gl());
        m_combine.destroy(kit.gl());
    }
    double paddingPx(const ParamSet& p, int64_t f) const override
    {
        return 3.0 * kSigmaPerRadius * val(p, k::Radius, f, 20) + 1.0; // visible extent 3σ
    }
    bool isIdentity(const ParamSet& p, int64_t f) const override
    {
        return val(p, k::Intensity, f, 100) <= 0.0;
    }
    PooledTarget apply(GlKit& kit, const EffectInput& in) override
    {
        const ParamSet& p = *in.params;
        GlFunctions* gl = kit.gl();
        const float threshold = float(val(p, k::Threshold, in.localFrame, 70) / 100.0);
        const double sigma = val(p, k::Radius, in.localFrame, 20) * in.scale * kSigmaPerRadius;
        PooledTarget bright, blurred;
        if (!GlKit::blursDirect(sigma) && in.layer->size.width() > 16
            && in.layer->size.height() > 16) {
            const QSize full = in.layer->size;
            bright = kit.acquire(QSize((full.width() + 1) / 2, (full.height() + 1) / 2),
                in.layer->format);
            kit.bindTarget(*bright);
            kit.setBlendOver(false);
            gl->glUseProgram(m_brightHalf.id);
            kit.setFullscreen(m_brightHalf);
            gl->glUniform1f(m_thresholdHalf, threshold);
            gl->glUniform2f(m_halfTexel, 0.5f / float(full.width()), 0.5f / float(full.height()));
            kit.bindTexture(0, in.layer->texture);
            kit.drawQuad();
            blurred = kit.gaussianBlurFromHalf(*bright, sigma * 0.5, QSize()); // sampled by uv
        } else {
            bright = kit.acquire(in.layer->size, in.layer->format);
            kit.bindTarget(*bright);
            kit.setBlendOver(false);
            gl->glUseProgram(m_bright.id);
            kit.setFullscreen(m_bright);
            gl->glUniform1f(m_threshold, threshold);
            kit.bindTexture(0, in.layer->texture);
            kit.drawQuad();
            blurred = kit.gaussianBlur(*bright, sigma);
        }
        const RenderTarget& light = blurred ? *blurred : *bright;

        const fxmath::Rgb tint = colorParam(p, k::Color, {1.f, 1.f, 1.f});
        const float intensity
            = float(std::max(0.0, val(p, k::Intensity, in.localFrame, 100)) / 100.0);
        PooledTarget out = kit.acquire(in.layer->size, in.layer->format);
        kit.bindTarget(*out);
        kit.setBlendOver(false);
        gl->glUseProgram(m_combine.id);
        kit.setFullscreen(m_combine);
        gl->glUniform3f(m_tint, tint.r * intensity, tint.g * intensity, tint.b * intensity);
        kit.bindTexture(0, in.layer->texture);
        kit.bindTexture(1, light.texture);
        kit.drawQuad();
        return out;
    }

private:
    GlProgram m_bright, m_brightHalf, m_combine;
    GLint m_threshold = -1, m_tint = -1, m_thresholdHalf = -1, m_halfTexel = -1;
};

// ---- film_grain ----

// Value noise from an integer hash (the twin of fxmath::grainNoise()), added to the straight
// colour. Pixel (x, y) = floor(gl_FragCoord.xy): framebuffer row 0 is the picture's top.
const char* const kGrainFragment = R"(
uniform sampler2D uTex;
uniform float uCell;    // grain size in layer pixels
uniform float uAmount;  // noise scale
uniform uvec3 uSeed;    // per channel
uniform int uMono;

uint hash(uint x)
{
    x ^= x >> 16;
    x *= 0x7feb352du;
    x ^= x >> 15;
    x *= 0x846ca68bu;
    x ^= x >> 16;
    return x;
}
float lattice(ivec2 p, uint seed)
{
    uint h = hash(uint(p.x) + hash(uint(p.y) + hash(seed)));
    return float(h & 0xffffffu) / 16777215.0 - 0.5;
}
float grain(vec2 px, uint seed)
{
    vec2 g = px / uCell;
    vec2 f = floor(g);
    ivec2 i = ivec2(f);
    vec2 t = g - f;
    t = t * t * (3.0 - 2.0 * t);
    float a = lattice(i, seed);
    float b = lattice(i + ivec2(1, 0), seed);
    float c = lattice(i + ivec2(0, 1), seed);
    float d = lattice(i + ivec2(1, 1), seed);
    return mix(mix(a, b, t.x), mix(c, d, t.x), t.y);
}
void main()
{
    vec4 t = texture(uTex, vUv);
    if (t.a <= 0.0) {
        fragColor = vec4(0.0);
        return;
    }
    vec2 px = floor(gl_FragCoord.xy);
    vec3 n;
    n.r = grain(px, uSeed.r);
    n.g = uMono == 1 ? n.r : grain(px, uSeed.g);
    n.b = uMono == 1 ? n.r : grain(px, uSeed.b);
    fragColor = vec4(clamp(straight(t) + n * uAmount, 0.0, 1.0) * t.a, t.a);
}
)";

class FilmGrain final : public PassEffect
{
public:
    bool initialize(GlKit& kit, QString* why) override
    {
        if (!build(kit, "film_grain", kGrainFragment, why, true))
            return false;
        m_cell = uniform(kit, "uCell");
        m_amount = uniform(kit, "uAmount");
        m_seed = uniform(kit, "uSeed");
        m_mono = uniform(kit, "uMono");
        return true;
    }
    bool isIdentity(const ParamSet& p, int64_t f) const override
    {
        return val(p, k::Amount, f, 30) <= 0.0;
    }
    PooledTarget apply(GlKit& kit, const EffectInput& in) override
    {
        constexpr float kGrainScale = 0.4f; // noise scale at Amount 100 % (as fxmath)
        const ParamSet& p = *in.params;
        const bool animated = boolParam(p, k::Animated, true);
        const auto base = uint32_t(animated ? std::max<int64_t>(0, in.localFrame) * 3 : 0);
        PooledTarget out = begin(kit, *in.layer);
        GlFunctions* gl = kit.gl();
        gl->glUniform1f(
            m_cell, float(std::max(0.5, val(p, k::Size, in.localFrame, 1.5) * in.scale)));
        gl->glUniform1f(
            m_amount, float(val(p, k::Amount, in.localFrame, 30) / 100.0) * kGrainScale);
        gl->glUniform3ui(m_seed, base, base + 1, base + 2);
        gl->glUniform1i(m_mono, boolParam(p, k::Monochrome, true) ? 1 : 0);
        draw(kit, *in.layer);
        return out;
    }

private:
    GLint m_cell = -1, m_amount = -1, m_seed = -1, m_mono = -1;
};

// ---- chromatic_aberration ----

class ChromaticAberration final : public PassEffect
{
public:
    bool initialize(GlKit& kit, QString* why) override
    {
        if (!build(kit, "chromatic_aberration", R"(
uniform sampler2D uTex;
uniform vec2 uCentre;
uniform float uK; // relative scale difference of the red / blue samples
void main()
{
    vec2 d = vUv - uCentre;
    vec4 r = texture(uTex, uCentre + d * (1.0 - uK));
    vec4 g = texture(uTex, vUv);
    vec4 b = texture(uTex, uCentre + d * (1.0 + uK));
    fragColor = vec4(r.r, g.g, b.b, max(g.a, max(r.a, b.a)));
}
)",
                why))
            return false;
        m_centre = uniform(kit, "uCentre");
        m_k = uniform(kit, "uK");
        return true;
    }
    bool isIdentity(const ParamSet& p, int64_t f) const override
    {
        return val(p, k::Amount, f, 5) == 0.0;
    }
    PooledTarget apply(GlKit& kit, const EffectInput& in) override
    {
        const LayerGeometry g = layerGeometry(in);
        float u = 0, v = 0;
        g.centre(in, 0, 0, &u, &v);
        // Amount = colour shift (timeline px) at the content corners.
        const double halfDiagonal
            = 0.5 * std::hypot((g.x1 - g.x0) * g.width, (g.y1 - g.y0) * g.height);
        const double kk
            = val(*in.params, k::Amount, in.localFrame, 5) * in.scale / std::max(1.0, halfDiagonal);
        PooledTarget out = begin(kit, *in.layer);
        kit.gl()->glUniform2f(m_centre, u, v);
        kit.gl()->glUniform1f(m_k, float(kk));
        draw(kit, *in.layer);
        return out;
    }

private:
    GLint m_centre = -1, m_k = -1;
};

// ---- edge_detect ----

class EdgeDetect final : public PassEffect
{
public:
    bool initialize(GlKit& kit, QString* why) override
    {
        if (!build(kit, "edge_detect", R"(
uniform sampler2D uTex;
uniform vec2 uTexel;
uniform float uStrength;
uniform float uAmount;
uniform int uInvert;
float L(float x, float y) { return luma(texture(uTex, vUv + vec2(x, y) * uTexel).rgb); }
void main()
{
    // Sobel gradient of the (premultiplied) luma: alpha edges count as edges too.
    float gx = -L(-1.0, -1.0) - 2.0 * L(-1.0, 0.0) - L(-1.0, 1.0)
             + L(1.0, -1.0) + 2.0 * L(1.0, 0.0) + L(1.0, 1.0);
    float gy = -L(-1.0, -1.0) - 2.0 * L(0.0, -1.0) - L(1.0, -1.0)
             + L(-1.0, 1.0) + 2.0 * L(0.0, 1.0) + L(1.0, 1.0);
    float e = clamp(length(vec2(gx, gy)) * uStrength, 0.0, 1.0);
    if (uInvert == 1)
        e = 1.0 - e;
    vec4 c = texture(uTex, vUv);
    fragColor = vec4(mix(c.rgb, vec3(e) * c.a, uAmount), c.a);
}
)",
                why, true))
            return false;
        m_texel = uniform(kit, "uTexel");
        m_strength = uniform(kit, "uStrength");
        m_amount = uniform(kit, "uAmount");
        m_invert = uniform(kit, "uInvert");
        return true;
    }
    bool isIdentity(const ParamSet& p, int64_t f) const override
    {
        return val(p, k::Amount, f, 100) <= 0.0;
    }
    PooledTarget apply(GlKit& kit, const EffectInput& in) override
    {
        const ParamSet& p = *in.params;
        PooledTarget out = begin(kit, *in.layer);
        GlFunctions* gl = kit.gl();
        gl->glUniform2f(
            m_texel, 1.0f / float(in.layer->size.width()), 1.0f / float(in.layer->size.height()));
        gl->glUniform1f(m_strength, float(val(p, k::Strength, in.localFrame, 100) / 100.0));
        gl->glUniform1f(
            m_amount, float(std::clamp(val(p, k::Amount, in.localFrame, 100) / 100.0, 0.0, 1.0)));
        gl->glUniform1i(m_invert, boolParam(p, k::Invert, false) ? 1 : 0);
        draw(kit, *in.layer);
        return out;
    }

private:
    GLint m_texel = -1, m_strength = -1, m_amount = -1, m_invert = -1;
};

// ---- emboss ----

class Emboss final : public PassEffect
{
public:
    bool initialize(GlKit& kit, QString* why) override
    {
        if (!build(kit, "emboss", R"(
uniform sampler2D uTex;
uniform vec2 uOffset; // towards the light, in uv
uniform float uAmount;
void main()
{
    vec4 c = texture(uTex, vUv);
    float v = 0.5 + 2.0 * (luma(texture(uTex, vUv + uOffset).rgb) - luma(texture(uTex, vUv - uOffset).rgb));
    fragColor = vec4(mix(c.rgb, vec3(clamp(v, 0.0, 1.0)) * c.a, uAmount), c.a);
}
)",
                why, true))
            return false;
        m_offset = uniform(kit, "uOffset");
        m_amount = uniform(kit, "uAmount");
        return true;
    }
    bool isIdentity(const ParamSet& p, int64_t f) const override
    {
        return val(p, k::Amount, f, 100) <= 0.0;
    }
    PooledTarget apply(GlKit& kit, const EffectInput& in) override
    {
        const ParamSet& p = *in.params;
        const double a = val(p, k::Angle, in.localFrame, 135) * std::numbers::pi / 180.0;
        const double h = std::max(0.5, val(p, k::Height, in.localFrame, 2) * in.scale);
        PooledTarget out = begin(kit, *in.layer);
        // Light direction (math convention, y up) → y-down uv.
        kit.gl()->glUniform2f(m_offset, float(std::cos(a) * h / in.layer->size.width()),
            float(-std::sin(a) * h / in.layer->size.height()));
        kit.gl()->glUniform1f(
            m_amount, float(std::clamp(val(p, k::Amount, in.localFrame, 100) / 100.0, 0.0, 1.0)));
        draw(kit, *in.layer);
        return out;
    }

private:
    GLint m_offset = -1, m_amount = -1;
};

// ---- stroke ----

// A round stroke from an exact Euclidean distance field (two separable passes, each window
// bounded by the largest stroke radius), instead of the square structuring element the first
// version used (it turned a circle into a rounded square, issue 47). Pass 1 finds, per row, the
// nearest seed pixel left or right (dx); pass 2 searches the column for the best (dx, dy) and
// stores (dx, dy, distance). The last pass draws the stroke: radius moved by edge noise, solid
// or gradient colour.
const char* const kStrokeRowFragment = R"(
uniform sampler2D uTex;
uniform vec2 uStep;   // one pixel along x
uniform int uRadius;  // window, pixels
uniform int uInside;  // 1: seeds are the transparent pixels
void main()
{
    float found = 30000.0;
    for (int i = 0; i <= uRadius; ++i) {
        float ap = texture(uTex, vUv + uStep * float(i)).a;
        float am = texture(uTex, vUv - uStep * float(i)).a;
        // How much of the pixel belongs to the seed set; the pixel's coverage places the edge
        // inside it, so the distance is sub-pixel and the stroke's edge is smooth.
        float sp = uInside == 1 ? 1.0 - ap : ap;
        float sm = uInside == 1 ? 1.0 - am : am;
        if (sp >= 0.5 || sm >= 0.5) {
            float dp = sp >= 0.5 ? max(float(i) + 0.5 - sp, 0.0) : 30000.0;
            float dm = sm >= 0.5 ? max(float(i) + 0.5 - sm, 0.0) : 30000.0;
            found = dp <= dm ? dp : -dm;
            break;
        }
    }
    fragColor = vec4(found, 0.0, 0.0, 0.0);
}
)";

const char* const kStrokeColumnFragment = R"(
uniform sampler2D uTex;   // pass 1
uniform vec2 uStep;       // one pixel along y
uniform int uRadius;
void main()
{
    float best = 1.0e9;
    float bdx = 30000.0;
    float bdy = 0.0;
    for (int j = 0; j <= uRadius; ++j) {
        if (float(j * j) >= best)
            break;
        for (int s = 0; s < 2; ++s) {
            if (j == 0 && s == 1)
                break;
            float dy = s == 0 ? float(j) : -float(j);
            float dx = texture(uTex, vUv + uStep * dy).r;
            float d2 = dx * dx + dy * dy;
            if (d2 < best) {
                best = d2;
                bdx = dx;
                bdy = dy;
            }
        }
    }
    fragColor = vec4(bdx, bdy, best >= 1.0e8 ? 30000.0 : sqrt(best), 0.0);
}
)";

const char* const kStrokeFragment = R"(
uniform sampler2D uTex;
uniform sampler2D uSecond;   // (dx, dy, distance) to the nearest seed
uniform vec4 uColor;         // straight colour, opacity in .a
uniform int uInside;
uniform float uRadius;       // stroke width, layer pixels
uniform int uGradient;       // 0 solid, 1 gradient
uniform int uDirection;      // 0 across, 1 along, 2 linear
uniform vec3 uRamp[4];
uniform int uStops;
uniform float uOffset;
uniform vec2 uLinear;        // direction (layer px, y down)
uniform vec4 uBox;           // content centre xy, half extent xy (layer px)
uniform float uNoiseAmount;  // 0..1
uniform float uNoiseCell;
uniform float uTime;         // seconds x speed
uniform int uDetail;
uniform float uSeed;

float hash31(vec3 p)
{
    p = fract(p * 0.1031 + uSeed * 0.0137);
    p += dot(p, p.zyx + 31.32);
    return fract((p.x + p.y) * p.z);
}
float vnoise(vec3 p)
{
    vec3 i = floor(p);
    vec3 f = fract(p);
    f = f * f * (3.0 - 2.0 * f);
    float a = mix(mix(hash31(i), hash31(i + vec3(1, 0, 0)), f.x),
        mix(hash31(i + vec3(0, 1, 0)), hash31(i + vec3(1, 1, 0)), f.x), f.y);
    float b = mix(mix(hash31(i + vec3(0, 0, 1)), hash31(i + vec3(1, 0, 1)), f.x),
        mix(hash31(i + vec3(0, 1, 1)), hash31(i + vec3(1, 1, 1)), f.x), f.y);
    return mix(a, b, f.z);
}
// Fractal value noise in 0..1; the field rises with time (flames) and morphs.
float edgeNoise(vec2 px)
{
    vec3 p = vec3(px / uNoiseCell, uTime * 0.5);
    p.y += uTime;
    float sum = 0.0, amp = 0.5, norm = 0.0;
    for (int o = 0; o < 4; ++o) {
        if (o >= uDetail)
            break;
        sum += amp * vnoise(p);
        norm += amp;
        p = p * 2.0 + vec3(17.0, 3.0, 5.0);
        amp *= 0.5;
    }
    return sum / norm;
}
vec3 ramp(float t)
{
    float f = clamp(t, 0.0, 1.0) * float(uStops - 1);
    int i = min(int(floor(f)), uStops - 2);
    return mix(uRamp[i], uRamp[i + 1], f - float(i));
}
void main()
{
    vec4 s = texture(uTex, vUv);
    vec4 q = texture(uSecond, vUv);
    vec2 px = gl_FragCoord.xy;
    float n = uNoiseAmount > 0.0 ? edgeNoise(px) : 0.5;
    float r = max(uRadius * (1.0 + uNoiseAmount * (2.0 * n - 1.0)), 0.0);
    float cov = clamp(r + 0.5 - q.b, 0.0, 1.0);
    vec3 rgb = uColor.rgb;
    if (uGradient == 1) {
        float t;
        if (uDirection == 0) {
            t = q.b / max(r, 1.0e-3);
        } else if (uDirection == 1) {
            vec2 e = px + q.rg - uBox.xy;
            float a = atan(e.y, e.x) / 6.2831853 + 0.5;
            t = abs(2.0 * fract(a + uOffset) - 1.0);
        } else {
            t = 0.5 + dot(px - uBox.xy, uLinear) / max(2.0 * dot(uBox.zw, abs(uLinear)), 1.0);
        }
        if (uDirection != 1)
            t += uOffset;
        rgb = ramp(t);
    }
    float k = cov * uColor.a;
    if (uInside == 1) {
        float band = s.a * k;
        fragColor = vec4(rgb * band, band) + s * (1.0 - band);
    } else {
        fragColor = s + vec4(rgb * k, k) * (1.0 - s.a);
    }
}
)";

class Stroke final : public PassEffect
{
public:
    bool initialize(GlKit& kit, QString* why) override
    {
        if (!build(kit, "stroke", kStrokeFragment, why))
            return false;
        GlFunctions* gl = kit.gl();
        if (!m_rows.build(gl, "stroke_rows", kStrokeRowFragment, why)
            || !m_cols.build(gl, "stroke_cols", kStrokeColumnFragment, why))
            return false;
        for (GlProgram* pr : {&m_rows, &m_cols}) {
            gl->glUseProgram(pr->id);
            gl->glUniform1i(pr->uniform(gl, "uTex"), 0);
        }
        gl->glUseProgram(0);
        m_rowStep = m_rows.uniform(gl, "uStep");
        m_rowRadius = m_rows.uniform(gl, "uRadius");
        m_rowInside = m_rows.uniform(gl, "uInside");
        m_colStep = m_cols.uniform(gl, "uStep");
        m_colRadius = m_cols.uniform(gl, "uRadius");
        m_color = uniform(kit, "uColor");
        m_inside = uniform(kit, "uInside");
        m_radius = uniform(kit, "uRadius");
        m_gradient = uniform(kit, "uGradient");
        m_direction = uniform(kit, "uDirection");
        m_ramp = uniform(kit, "uRamp");
        m_stops = uniform(kit, "uStops");
        m_offset = uniform(kit, "uOffset");
        m_linear = uniform(kit, "uLinear");
        m_box = uniform(kit, "uBox");
        m_noiseAmount = uniform(kit, "uNoiseAmount");
        m_noiseCell = uniform(kit, "uNoiseCell");
        m_time = uniform(kit, "uTime");
        m_detail = uniform(kit, "uDetail");
        m_seed = uniform(kit, "uSeed");
        return true;
    }
    void destroy(GlKit& kit) override
    {
        PassEffect::destroy(kit);
        m_rows.destroy(kit.gl());
        m_cols.destroy(kit.gl());
    }
    double paddingPx(const ParamSet& p, int64_t f) const override
    {
        // Outside: room for the stroke (and the noise pushing its edge out). Inside: one
        // transparent pixel so the distance sees the edge of a full-frame clip.
        return inside(p) ? 1.0 : maxRadius(p, f) + 1.0;
    }
    bool isIdentity(const ParamSet& p, int64_t f) const override
    {
        return val(p, k::Width, f, 4) <= 0.0 || val(p, k::Opacity, f, 100) <= 0.0;
    }
    PooledTarget apply(GlKit& kit, const EffectInput& in) override
    {
        const ParamSet& p = *in.params;
        const int64_t f = in.localFrame;
        const bool in_ = inside(p);
        GlFunctions* gl = kit.gl();
        const double width = val(p, k::Width, f, 4) * in.scale;
        const int window = int(std::ceil(maxRadius(p, f) * in.scale)) + 1;
        const QSize size = in.layer->size;

        PooledTarget rows = kit.acquire(size);
        kit.bindTarget(*rows);
        kit.setBlendOver(false);
        gl->glUseProgram(m_rows.id);
        kit.setFullscreen(m_rows);
        gl->glUniform2f(m_rowStep, 1.0f / float(size.width()), 0.0f);
        gl->glUniform1i(m_rowRadius, window);
        gl->glUniform1i(m_rowInside, in_ ? 1 : 0);
        kit.bindTexture(0, in.layer->texture);
        kit.drawQuad();

        PooledTarget field = kit.acquire(size);
        kit.bindTarget(*field);
        kit.setBlendOver(false);
        gl->glUseProgram(m_cols.id);
        kit.setFullscreen(m_cols);
        gl->glUniform2f(m_colStep, 0.0f, 1.0f / float(size.height()));
        gl->glUniform1i(m_colRadius, window);
        kit.bindTexture(0, rows->texture);
        kit.drawQuad();

        const fxmath::Rgb c = colorParam(p, k::Color, {1.f, 1.f, 1.f});
        PooledTarget out = begin(kit, *in.layer);
        gl->glUniform4f(m_color, c.r, c.g, c.b,
            float(std::clamp(val(p, k::Opacity, f, 100) / 100.0, 0.0, 1.0)));
        gl->glUniform1i(m_inside, in_ ? 1 : 0);
        gl->glUniform1f(m_radius, float(width));
        const bool gradient
            = choiceParam(p, k::StrokeColorMode, fxchoice::StrokeSolid) == fxchoice::StrokeGradient;
        gl->glUniform1i(m_gradient, gradient ? 1 : 0);
        const QString dir = choiceParam(p, k::StrokeGradientDirection, fxchoice::StrokeAcross);
        gl->glUniform1i(m_direction,
            dir == fxchoice::StrokeAlong ? 1 : dir == fxchoice::StrokeLinear ? 2 : 0);
        const fxmath::Rgb ramp[4] = {c, colorParam(p, k::StrokeColor2, {1.f, 0.67f, 0.f}),
            colorParam(p, k::StrokeColor3, {0.9f, 0.16f, 0.f}),
            colorParam(p, k::StrokeColor4, {0.24f, 0.f, 0.f})};
        float rampData[12];
        for (int i = 0; i < 4; ++i) {
            rampData[i * 3] = ramp[i].r;
            rampData[i * 3 + 1] = ramp[i].g;
            rampData[i * 3 + 2] = ramp[i].b;
        }
        gl->glUniform3fv(m_ramp, 4, rampData);
        gl->glUniform1i(m_stops, std::clamp(int(val(p, k::StrokeStops, f, 3)), 2, 4));
        gl->glUniform1f(m_offset, float(val(p, k::StrokeGradientOffset, f, 0) / 100.0));
        const double a = val(p, k::StrokeGradientAngle, f, 90) * std::numbers::pi / 180.0;
        gl->glUniform2f(m_linear, float(std::cos(a)), float(-std::sin(a)));
        gl->glUniform4f(m_box, float(size.width() * 0.5), float(size.height() * 0.5),
            float(size.width() * 0.5 - in.paddingPx), float(size.height() * 0.5 - in.paddingPx));
        gl->glUniform1f(m_noiseAmount, float(noiseAmount(p, f)));
        gl->glUniform1f(m_noiseCell,
            float(std::max(1.0, val(p, k::StrokeNoiseSize, f, 40) * in.scale)));
        gl->glUniform1f(m_time,
            float(double(f) / std::max(1.0, in.fps) * val(p, k::StrokeNoiseSpeed, f, 1)));
        gl->glUniform1i(m_detail, std::clamp(int(val(p, k::StrokeNoiseDetail, f, 2)), 1, 4));
        gl->glUniform1f(m_seed, float(val(p, k::StrokeNoiseSeed, f, 0)));
        draw(kit, *in.layer, field->texture);
        return out;
    }

private:
    static bool inside(const ParamSet& p)
    {
        return choiceParam(p, k::Position, fxchoice::Outside) == fxchoice::Inside;
    }
    static double noiseAmount(const ParamSet& p, int64_t f)
    {
        return std::clamp(val(p, k::StrokeNoiseAmount, f, 0) / 100.0, 0.0, 1.0);
    }
    /// Largest radius the noise can give the stroke (timeline pixels).
    static double maxRadius(const ParamSet& p, int64_t f)
    {
        return val(p, k::Width, f, 4) * (1.0 + noiseAmount(p, f));
    }
    GlProgram m_rows, m_cols;
    GLint m_rowStep = -1, m_rowRadius = -1, m_rowInside = -1, m_colStep = -1, m_colRadius = -1;
    GLint m_color = -1, m_inside = -1, m_radius = -1, m_gradient = -1, m_direction = -1,
          m_ramp = -1, m_stops = -1, m_offset = -1, m_linear = -1, m_box = -1,
          m_noiseAmount = -1, m_noiseCell = -1, m_time = -1, m_detail = -1, m_seed = -1;
};

const GlEffectFactory kStylizeTable[] = {
    {fxid::Glow, &make<Glow>},
    {fxid::FilmGrain, &make<FilmGrain>},
    {fxid::ChromaticAberration, &make<ChromaticAberration>},
    {fxid::EdgeDetect, &make<EdgeDetect>},
    {fxid::Emboss, &make<Emboss>},
    {fxid::Stroke, &make<Stroke>},
};

} // namespace

std::span<const GlEffectFactory> stylizeGlEffects()
{
    return kStylizeTable;
}

} // namespace kk::render
