// SPDX-License-Identifier: GPL-3.0-or-later
// GlDistortEffects — Lens Distortion, Ripple, Wave (Distort) and Feathered Crop (Transform)
// on the GPU: one pass each, a coordinate remap (or an alpha ramp) per pixel.
#include "core/LensWarp.h"
#include "core/VideoEffectKeys.h"
#include "render/GlEffectBase.h"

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

/// Seconds since the clip start (animated waves).
double seconds(const EffectInput& in)
{
    return in.fps > 0 ? double(in.localFrame) / in.fps : 0.0;
}

// ---- lens_distortion ----

class LensDistortion final : public PassEffect
{
public:
    bool initialize(GlKit& kit, QString* why) override
    {
        if (!build(kit, "lens_distortion", R"(
uniform sampler2D uTex;
uniform vec2 uCentre;   // uv
uniform vec2 uSize;     // layer px
uniform float uNorm;    // content half diagonal, px
uniform vec3 uK;        // r^2 coefficient per channel (positive = barrel)
uniform int uSplit;     // 1 = the channels have their own coefficient
uniform float uInvZoom;
uniform int uEdge;      // 0 black (transparent), 1 reflect, 2 wrap around, 3 replicate
uniform vec4 uContent;  // content rectangle in uv (x0, y0, x1, y1)
vec2 source(float k, vec2 p, float r2)
{
    return uCentre + p * (1.0 + k * r2) * uInvZoom / uSize;
}
// uv inside the content rectangle by the edge rule; w = 0 where the picture is missing (black)
vec2 edge(vec2 uv, out float w)
{
    w = 1.0;
    vec2 lo = uContent.xy, hi = uContent.zw, span = hi - lo;
    if (uEdge == 0) {
        if (any(lessThan(uv, lo)) || any(greaterThan(uv, hi)))
            w = 0.0;
        return uv;
    }
    if (uEdge == 1) {
        vec2 q = mod(uv - lo, 2.0 * span);
        q = mix(q, 2.0 * span - q, step(span, q));
        return lo + q;
    }
    if (uEdge == 2)
        return lo + mod(uv - lo, span);
    return clamp(uv, lo, hi);
}
void main()
{
    vec2 p = (vUv - uCentre) * uSize;
    float r2 = dot(p, p) / (uNorm * uNorm);
    float w;
    if (uSplit == 0) {
        vec2 uv = edge(source(uK.g, p, r2), w);
        fragColor = w > 0.0 ? texture(uTex, uv) : vec4(0.0);
        return;
    }
    // Chromatic aberration: each channel is read where its own distortion puts it.
    float wr, wg, wb;
    vec4 r = texture(uTex, edge(source(uK.r, p, r2), wr));
    vec4 g = texture(uTex, edge(source(uK.g, p, r2), wg));
    vec4 b = texture(uTex, edge(source(uK.b, p, r2), wb));
    fragColor = vec4(r.r * wr, g.g * wg, b.b * wb, max(max(r.a * wr, g.a * wg), b.a * wb));
}
)",
                why))
            return false;
        m_centre = uniform(kit, "uCentre");
        m_size = uniform(kit, "uSize");
        m_norm = uniform(kit, "uNorm");
        m_k = uniform(kit, "uK");
        m_split = uniform(kit, "uSplit");
        m_invZoom = uniform(kit, "uInvZoom");
        m_edge = uniform(kit, "uEdge");
        m_content = uniform(kit, "uContent");
        return true;
    }
    bool isIdentity(const ParamSet& p, int64_t f) const override
    {
        const double d = val(p, k::Distortion, f, 30);
        const bool gang = p.statics.value(k::Gang, true).toBool();
        const bool flat = gang
            || (val(p, k::RedDistortion, f, 30) == 0.0 && val(p, k::BlueDistortion, f, 30) == 0.0);
        return d == 0.0 && flat && val(p, k::Zoom, f, 100) == 100.0;
    }
    PooledTarget apply(GlKit& kit, const EffectInput& in) override
    {
        const LayerGeometry g = layerGeometry(in);
        float u = 0, v = 0;
        g.centre(in, val(*in.params, k::CenterX, in.localFrame, 0),
            val(*in.params, k::CenterY, in.localFrame, 0), &u, &v);
        const double norm = 0.5 * std::hypot((g.x1 - g.x0) * g.width, (g.y1 - g.y0) * g.height);
        PooledTarget out = begin(kit, *in.layer);
        GlFunctions* gl = kit.gl();
        gl->glUniform2f(m_centre, u, v);
        gl->glUniform2f(m_size, g.width, g.height);
        gl->glUniform1f(m_norm, float(std::max(1.0, norm)));
        // Distortion ±100 → ±0.5 relative displacement at the corners (Fine Adjustment: a tenth).
        const ParamSet& p = *in.params;
        const double scale = p.statics.value(k::FineAdjustment, false).toBool() ? 0.1 : 1.0;
        const double green = val(p, k::Distortion, in.localFrame, 30) * scale;
        const bool gang = p.statics.value(k::Gang, true).toBool();
        const double red = gang ? green : val(p, k::RedDistortion, in.localFrame, 30) * scale;
        const double blue = gang ? green : val(p, k::BlueDistortion, in.localFrame, 30) * scale;
        gl->glUniform3f(m_k, float(red / 200.0), float(green / 200.0), float(blue / 200.0));
        gl->glUniform1i(m_split, gang ? 0 : 1);
        gl->glUniform1f(
            m_invZoom, float(100.0 / std::max(1.0, val(p, k::Zoom, in.localFrame, 100))));
        const QString edge = p.statics.value(k::EdgeBehavior, fxchoice::EdgeBlack).toString();
        gl->glUniform1i(m_edge, edge == fxchoice::EdgeReflect ? 1
                : edge == fxchoice::EdgeWrap                  ? 2
                : edge == fxchoice::EdgeReplicate             ? 3
                                                              : 0);
        gl->glUniform4f(m_content, g.x0, g.y0, g.x1, g.y1);
        draw(kit, *in.layer);
        return out;
    }

private:
    GLint m_centre = -1, m_size = -1, m_norm = -1, m_k = -1, m_split = -1, m_invZoom = -1,
          m_edge = -1, m_content = -1;
};

// ---- lens_correction: lens profiles and the clip's Lens Correction ----

/// The geometry is a table over the radius (core/LensWarp.h); the shader only looks it up.
class LensCorrection final : public PassEffect
{
public:
    bool initialize(GlKit& kit, QString* why) override
    {
        if (!build(kit, "lens_correction", R"(
uniform sampler2D uTex;
uniform sampler2D uSecond; // N x 1: red, green, blue factor and gain over the radius
uniform vec2 uCentre;      // optical centre, uv
uniform vec2 uSize;        // layer px
uniform float uScale;      // table entries per layer px of radius
uniform vec4 uContent;     // content rectangle in uv (x0, y0, x1, y1)
uniform int uExtended;     // values above 1.0 are kept
vec4 sampleAt(vec2 uv)
{
    vec2 half_ = 0.5 / uSize;
    if (any(lessThan(uv, uContent.xy - half_)) || any(greaterThan(uv, uContent.zw + half_)))
        return vec4(0.0);
    return texture(uTex, clamp(uv, uContent.xy + half_, uContent.zw - half_));
}
void main()
{
    vec2 p = (vUv - uCentre) * uSize;
    int n = textureSize(uSecond, 0).x;
    float t = min(length(p) * uScale, float(n - 1));
    int i = min(int(t), n - 2);
    vec4 k = mix(texelFetch(uSecond, ivec2(i, 0), 0), texelFetch(uSecond, ivec2(i + 1, 0), 0),
        t - float(i));
    vec4 r = sampleAt(uCentre + p * k.r / uSize);
    vec4 g = sampleAt(uCentre + p * k.g / uSize);
    vec4 b = sampleAt(uCentre + p * k.b / uSize);
    vec3 c = vec3(r.r, g.g, b.b);
    vec3 v = c * k.a;
    if (k.a > 1.0 && uExtended == 0)
        v = max(c, min(v, vec3(r.a, g.a, b.a)));
    fragColor = vec4(v, max(max(r.a, g.a), b.a));
}
)",
                why))
            return false;
        m_centre = uniform(kit, "uCentre");
        m_size = uniform(kit, "uSize");
        m_scale = uniform(kit, "uScale");
        m_content = uniform(kit, "uContent");
        m_extended = uniform(kit, "uExtended");
        GlFunctions* gl = kit.gl();
        gl->glGenTextures(1, &m_table);
        gl->glBindTexture(GL_TEXTURE_2D, m_table);
        gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        gl->glBindTexture(GL_TEXTURE_2D, 0);
        return true;
    }
    void destroy(GlKit& kit) override
    {
        kit.gl()->glDeleteTextures(1, &m_table);
        m_table = 0;
        PassEffect::destroy(kit);
    }
    bool isIdentity(const ParamSet& p, int64_t f) const override
    {
        return lens::isNeutral(settings(p, f));
    }
    PooledTarget apply(GlKit& kit, const EffectInput& in) override
    {
        const LayerGeometry g = layerGeometry(in);
        const QSizeF content((g.x1 - g.x0) * g.width, (g.y1 - g.y0) * g.height);
        const lens::Warp warp = lens::makeWarp(settings(*in.params, in.localFrame), content);
        if (warp.identity || warp.table.empty())
            return {};
        GlFunctions* gl = kit.gl();
        gl->glBindTexture(GL_TEXTURE_2D, m_table);
        gl->glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA32F, lens::kTableSize, 1, 0, GL_RGBA, GL_FLOAT,
            warp.table.data());
        gl->glBindTexture(GL_TEXTURE_2D, 0);
        PooledTarget out = begin(kit, *in.layer);
        gl->glUniform2f(m_centre, float(0.5 * (g.x0 + g.x1) + warp.centreX / g.width),
            float(0.5 * (g.y0 + g.y1) + warp.centreY / g.height));
        gl->glUniform2f(m_size, g.width, g.height);
        gl->glUniform1f(m_scale,
            float((lens::kTableSize - 1) / (warp.halfDiagonal * warp.maxRadius)));
        gl->glUniform4f(m_content, g.x0, g.y0, g.x1, g.y1);
        gl->glUniform1i(m_extended, in.extended ? 1 : 0);
        draw(kit, *in.layer, m_table);
        return out;
    }

private:
    /// The clip's Lens Correction arrives as its transform, the effect as its own parameters.
    static lens::Settings settings(const ParamSet& p, int64_t f)
    {
        return p.statics.contains(k::LensModel)
            ? lens::settingsFrom(p, f, lens::Database::instance())
            : lens::manualSettings(p, f);
    }

    GLuint m_table = 0;
    GLint m_centre = -1, m_size = -1, m_scale = -1, m_content = -1, m_extended = -1;
};

// ---- ripple / wave: one displacement shader ----

const char* const kWaveFragment = R"(
uniform sampler2D uTex;
uniform int uRadial;      // 1 = ripple (rings around uCentre), 0 = straight wave
uniform vec2 uCentre;     // uv
uniform vec2 uSize;       // layer px
uniform vec2 uDir;        // wave: direction of travel (unit)
uniform float uAmplitude; // px
uniform float uWavelength;// px
uniform float uPhase;     // radians (phase parameter + speed · time)
void main()
{
    const float kTau = 6.28318530718;
    vec2 p = (vUv - uCentre) * uSize;
    vec2 offset;
    if (uRadial == 1) {
        float r = length(p);
        vec2 n = r > 1e-4 ? p / r : vec2(0.0);
        offset = n * uAmplitude * sin(kTau * r / uWavelength - uPhase);
    } else {
        float s = dot(p, uDir);
        offset = vec2(-uDir.y, uDir.x) * uAmplitude * sin(kTau * s / uWavelength - uPhase);
    }
    fragColor = texture(uTex, vUv + offset / uSize);
}
)";

class WaveEffect final : public PassEffect
{
public:
    explicit WaveEffect(bool radial)
        : m_radial(radial)
    { }
    bool initialize(GlKit& kit, QString* why) override
    {
        if (!build(kit, m_radial ? "ripple" : "wave", kWaveFragment, why))
            return false;
        m_radialLoc = uniform(kit, "uRadial");
        m_centre = uniform(kit, "uCentre");
        m_size = uniform(kit, "uSize");
        m_dir = uniform(kit, "uDir");
        m_amplitude = uniform(kit, "uAmplitude");
        m_wavelength = uniform(kit, "uWavelength");
        m_phase = uniform(kit, "uPhase");
        return true;
    }
    bool isIdentity(const ParamSet& p, int64_t f) const override
    {
        return val(p, k::Amplitude, f, 10) <= 0.0;
    }
    PooledTarget apply(GlKit& kit, const EffectInput& in) override
    {
        const ParamSet& p = *in.params;
        const LayerGeometry g = layerGeometry(in);
        float u = 0, v = 0;
        if (m_radial)
            g.centre(in, val(p, k::CenterX, in.localFrame, 0), val(p, k::CenterY, in.localFrame, 0),
                &u, &v);
        else
            g.centre(in, 0, 0, &u, &v);
        const double amplitude = val(p, k::Amplitude, in.localFrame, 10) * in.scale;
        if (amplitude < 0.05)
            return {};
        const double defLength = m_radial ? 60 : 120;
        const double wavelength
            = std::max(1.0, val(p, k::Wavelength, in.localFrame, defLength) * in.scale);
        constexpr double kTau = 2.0 * std::numbers::pi;
        const double phase = val(p, k::Phase, in.localFrame, 0) * std::numbers::pi / 180.0
            + kTau * val(p, k::Speed, in.localFrame, 1) * seconds(in);
        const double a = val(p, k::Angle, in.localFrame, 0) * std::numbers::pi / 180.0;
        PooledTarget out = begin(kit, *in.layer);
        GlFunctions* gl = kit.gl();
        gl->glUniform1i(m_radialLoc, m_radial ? 1 : 0);
        gl->glUniform2f(m_centre, u, v);
        gl->glUniform2f(m_size, g.width, g.height);
        gl->glUniform2f(m_dir, float(std::cos(a)), float(-std::sin(a)));
        gl->glUniform1f(m_amplitude, float(amplitude));
        gl->glUniform1f(m_wavelength, float(wavelength));
        gl->glUniform1f(m_phase, float(std::fmod(phase, kTau)));
        draw(kit, *in.layer);
        return out;
    }

private:
    bool m_radial;
    GLint m_radialLoc = -1, m_centre = -1, m_size = -1, m_dir = -1, m_amplitude = -1,
          m_wavelength = -1, m_phase = -1;
};

// ---- feathered_crop ----

class FeatheredCrop final : public PassEffect
{
public:
    bool initialize(GlKit& kit, QString* why) override
    {
        if (!build(kit, "feathered_crop", R"(
uniform sampler2D uTex;
uniform vec4 uCrop;    // kept rectangle in uv (x0, y0, x1, y1)
uniform vec2 uFeather; // feather width in uv (>= one pixel)
float ramp(float d, float f) { return smoothstep(0.0, 1.0, clamp(d / f, 0.0, 1.0)); }
void main()
{
    float m = ramp(vUv.x - uCrop.x, uFeather.x) * ramp(uCrop.z - vUv.x, uFeather.x)
            * ramp(vUv.y - uCrop.y, uFeather.y) * ramp(uCrop.w - vUv.y, uFeather.y);
    fragColor = texture(uTex, vUv) * m;
}
)",
                why))
            return false;
        m_crop = uniform(kit, "uCrop");
        m_feather = uniform(kit, "uFeather");
        return true;
    }
    bool isIdentity(const ParamSet& p, int64_t f) const override
    {
        for (const QString* key : {&k::Left, &k::Right, &k::Top, &k::Bottom, &k::Feather}) {
            if (val(p, *key, f, *key == k::Feather ? 20 : 0) > 0.0)
                return false;
        }
        return true;
    }
    PooledTarget apply(GlKit& kit, const EffectInput& in) override
    {
        const ParamSet& p = *in.params;
        const LayerGeometry g = layerGeometry(in);
        auto pct = [&](const QString& key) {
            return std::clamp(val(p, key, in.localFrame, 0) / 100.0, 0.0, 1.0);
        };
        const double cw = g.x1 - g.x0, ch = g.y1 - g.y0;
        // The feather runs inwards from the crop line; at least one layer pixel (antialiasing).
        const double feather = std::max(1.0, val(p, k::Feather, in.localFrame, 20) * in.scale);
        PooledTarget out = begin(kit, *in.layer);
        GlFunctions* gl = kit.gl();
        gl->glUniform4f(m_crop, float(g.x0 + pct(k::Left) * cw), float(g.y0 + pct(k::Top) * ch),
            float(g.x1 - pct(k::Right) * cw), float(g.y1 - pct(k::Bottom) * ch));
        gl->glUniform2f(m_feather, float(feather / g.width), float(feather / g.height));
        draw(kit, *in.layer);
        return out;
    }

private:
    GLint m_crop = -1, m_feather = -1;
};

const GlEffectFactory kDistortTable[] = {
    {fxid::LensDistortion, &make<LensDistortion>},
    {fxid::LensCorrection, &make<LensCorrection>},
    {fxid::Ripple, [] { return std::unique_ptr<GlEffect>(std::make_unique<WaveEffect>(true)); }},
    {fxid::Wave, [] { return std::unique_ptr<GlEffect>(std::make_unique<WaveEffect>(false)); }},
    {fxid::FeatheredCrop, &make<FeatheredCrop>},
};

} // namespace

std::span<const GlEffectFactory> distortGlEffects()
{
    return kDistortTable;
}

} // namespace kk::render
