// SPDX-License-Identifier: GPL-3.0-or-later
// GlBlurEffects — Box, Directional, Radial (spin) and Zoom blur on the GPU.
//
// Cost is bounded for every parameter value: the box blur uses GlKit::boxBlur() (separable,
// downscaled for large radii); the path blurs average kPathTaps bilinear samples along a
// line, an arc or a ray. When the samples would be more than kMaxTapSpacingPx apart, the
// blur runs as two passes: the first averages over 1/kPathTaps of the path, the second over
// the whole path with kPathTaps samples, which together equal a continuous average over the
// path (a box convolved with a comb of the box's width). So at most 2 × 24 taps per pixel.
// Repeat Edge Pixels (default) keeps every sample inside the clip; switched off, the layer
// gets a margin (contentPaddingPx()) and the blur spreads beyond the clip's shape.
#include "core/VideoEffectKeys.h"
#include "render/GlEffectBase.h"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace kk::render {

namespace {

using namespace fx;
namespace k = fxkeys;

/// Samples per path-blur pass.
constexpr int kPathTaps = 24;
/// Above this distance between neighbouring samples (layer px) the two-pass path is used.
constexpr double kMaxTapSpacingPx = 1.5;
/// Largest zoom blur amount (100 % would sample the centre point only).
constexpr double kMaxZoomAmount = 0.95;

// ---- box_blur ----

class BoxBlur final : public GlEffect
{
public:
    bool initialize(GlKit&, QString*) override { return true; } // uses GlKit::boxBlur
    void destroy(GlKit&) override { }
    bool isIdentity(const ParamSet& p, int64_t f) const override
    {
        return p.value(k::Radius, f, 5.0) <= 0.0;
    }
    PooledTarget apply(GlKit& kit, const EffectInput& in) override
    {
        const double radius = in.params->value(k::Radius, in.localFrame, 5.0) * in.scale;
        if (radius < 0.25)
            return {};
        return kit.boxBlur(*in.layer, radius);
    }
};

// ---- directional / radial / zoom: one path-sampling shader ----

const char* const kPathBlurFragment = R"(
uniform sampler2D uTex;
uniform int uKind;        // 0 = line, 1 = arc (spin), 2 = ray (zoom)
uniform int uTaps;
uniform vec2 uSpan;       // line: whole path in uv (centred on the pixel)
uniform float uAngle;     // arc: whole angle in radians (negative = clockwise)
uniform float uBias;      // arc: -0.5 = centred on the pixel, 0 = one-sided
uniform float uLogScale;  // ray: log of the smallest scale (one-sided towards the centre)
uniform vec2 uCentre;     // arc / ray centre in uv
uniform vec2 uSize;       // layer size in pixels (keeps arcs round)
uniform int uClamp;       // 1 = Repeat Edge Pixels: samples stay inside the content
uniform vec4 uRect;       // content rectangle (uv), half a texel inside
uniform float uExcl;      // ray: radius (layer px) inside which the blur fades out
vec4 at(vec2 uv) { return texture(uTex, uClamp == 1 ? clamp(uv, uRect.xy, uRect.zw) : uv); }
void main()
{
    vec4 sum = vec4(0.0);
    vec2 p = (vUv - uCentre) * uSize;
    for (int i = 0; i < uTaps; ++i) {
        float t = (float(i) + 0.5) / float(uTaps);
        vec2 uv;
        if (uKind == 0) {
            uv = vUv + uSpan * (t - 0.5);
        } else if (uKind == 1) {
            float a = uAngle * (t + uBias);
            float c = cos(a);
            float s = sin(a);
            uv = uCentre + vec2(c * p.x - s * p.y, s * p.x + c * p.y) / uSize;
        } else {
            float w = uExcl > 0.0 ? smoothstep(uExcl, uExcl * 1.5 + 1.0, length(p)) : 1.0;
            uv = uCentre + p * exp(uLogScale * t * w) / uSize;
        }
        sum += at(uv);
    }
    fragColor = sum / float(uTaps);
}
)";

/// Base of the three path blurs. Subclasses describe the path (pathLengthPx() for the
/// spacing test, setPath() for the uniforms of one pass with a fraction of the path).
class PathBlur : public PassEffect
{
public:
    bool initialize(GlKit& kit, QString* why) override
    {
        if (!build(kit, "path_blur", kPathBlurFragment, why))
            return false;
        m_kind = uniform(kit, "uKind");
        m_taps = uniform(kit, "uTaps");
        m_span = uniform(kit, "uSpan");
        m_angle = uniform(kit, "uAngle");
        m_bias = uniform(kit, "uBias");
        m_excl = uniform(kit, "uExcl");
        m_logScale = uniform(kit, "uLogScale");
        m_centre = uniform(kit, "uCentre");
        m_size = uniform(kit, "uSize");
        m_clamp = uniform(kit, "uClamp");
        m_rect = uniform(kit, "uRect");
        return true;
    }

    double contentPaddingPx(const ParamSet& p, int64_t f, QSizeF content) const override
    {
        // Repeat Edge Pixels keeps the blur inside the clip; otherwise the margin the blur
        // spreads into (timeline px).
        if (boolParam(p, k::RepeatEdges, true))
            return 0.0;
        return extentPx(p, f, content) + 1.0;
    }

    PooledTarget apply(GlKit& kit, const EffectInput& in) override
    {
        const double lengthPx = pathLengthPx(in);
        if (lengthPx < kMinRadiusPx)
            return {};
        const bool twoPass = lengthPx / kPathTaps > kMaxTapSpacingPx;
        PooledTarget first;
        const RenderTarget* src = in.layer;
        if (twoPass) {
            first = pass(kit, in, *src, 1.0 / kPathTaps);
            src = first.get();
        }
        return pass(kit, in, *src, 1.0);
    }

protected:
    /// Longest distance a sample travels along the path (layer px).
    [[nodiscard]] virtual double pathLengthPx(const EffectInput& in) const = 0;
    /// Sets uKind and the path uniforms for @p fraction of the full path.
    virtual void setPath(GlKit& kit, const EffectInput& in, double fraction) = 0;

    /// How far the blur reaches beyond the content (timeline px) for content of @p content.
    [[nodiscard]] virtual double extentPx(const ParamSet& p, int64_t f, QSizeF content) const = 0;

    PooledTarget pass(GlKit& kit, const EffectInput& in, const RenderTarget& src, double fraction)
    {
        PooledTarget out = begin(kit, src);
        kit.gl()->glUniform1i(m_taps, kPathTaps);
        kit.gl()->glUniform2f(m_size, float(src.size.width()), float(src.size.height()));
        const LayerGeometry g = layerGeometry(in);
        const float hx = 0.5f / g.width, hy = 0.5f / g.height;
        kit.gl()->glUniform1i(m_clamp, boolParam(*in.params, k::RepeatEdges, true) ? 1 : 0);
        kit.gl()->glUniform4f(m_rect, g.x0 + hx, g.y0 + hy, g.x1 - hx, g.y1 - hy);
        setPath(kit, in, fraction);
        draw(kit, src);
        return out;
    }

    /// Farthest content corner from uv centre (@p u, @p v), in layer pixels.
    static double maxRadiusPx(const EffectInput& in, float u, float v)
    {
        const double w = in.layer->size.width(), h = in.layer->size.height();
        const double dx = std::max(u, 1.f - u) * w, dy = std::max(v, 1.f - v) * h;
        return std::hypot(dx, dy);
    }

    GLint m_bias = -1, m_excl = -1;
    GLint m_kind = -1, m_taps = -1, m_span = -1, m_angle = -1, m_logScale = -1, m_centre = -1,
          m_size = -1, m_clamp = -1, m_rect = -1;
};

class DirectionalBlur final : public PathBlur
{
public:
    bool isIdentity(const ParamSet& p, int64_t f) const override
    {
        return p.value(k::Length, f, 20.0) <= 0.0;
    }

protected:
    double pathLengthPx(const EffectInput& in) const override
    {
        return in.params->value(k::Length, in.localFrame, 20.0) * in.scale;
    }
    double extentPx(const ParamSet& p, int64_t f, QSizeF) const override
    {
        return 0.5 * std::max(0.0, p.value(k::Length, f, 20.0)); // the path is centred
    }
    void setPath(GlKit& kit, const EffectInput& in, double fraction) override
    {
        const double length = pathLengthPx(in) * fraction;
        const double a = in.params->value(k::Angle, in.localFrame, 0.0) * std::numbers::pi / 180;
        // Angle 0 = horizontal, positive counter-clockwise on screen (y down → −sin).
        kit.gl()->glUniform1i(m_kind, 0);
        kit.gl()->glUniform2f(m_span, float(std::cos(a) * length / in.layer->size.width()),
            float(-std::sin(a) * length / in.layer->size.height()));
    }
};

class RadialBlur final : public PathBlur
{
public:
    bool isIdentity(const ParamSet& p, int64_t f) const override
    {
        return p.value(k::Angle, f, 10.0) <= 0.0;
    }

protected:
    double pathLengthPx(const EffectInput& in) const override
    {
        float u = 0, v = 0;
        centre(in, &u, &v);
        return angle(in) * maxRadiusPx(in, u, v);
    }
    double extentPx(const ParamSet& p, int64_t f, QSizeF content) const override
    {
        // Turned about the centre, the corners sweep out to the farthest corner's distance.
        const double dx = 0.5 * content.width() + std::abs(p.value(k::CenterX, f, 0.0));
        const double dy = 0.5 * content.height() + std::abs(p.value(k::CenterY, f, 0.0));
        return std::hypot(dx, dy) - 0.5 * std::min(content.width(), content.height());
    }
    void setPath(GlKit& kit, const EffectInput& in, double fraction) override
    {
        float u = 0, v = 0;
        centre(in, &u, &v);
        kit.gl()->glUniform1i(m_kind, 1);
        // Symmetric: the arc is centred on the pixel; one-sided: it starts at the pixel and goes
        // clockwise (negative angle on screen: y is down) or anti-clockwise.
        const QString side = in.params->statics.value(k::Symmetry, fxchoice::Symmetric).toString();
        const double sign = side == fxchoice::Clockwise ? -1.0 : 1.0;
        kit.gl()->glUniform1f(m_bias, side == fxchoice::Symmetric ? -0.5f : 0.f);
        kit.gl()->glUniform1f(m_angle, float(sign * angle(in) * fraction));
        kit.gl()->glUniform2f(m_centre, u, v);
    }

private:
    static double angle(const EffectInput& in)
    {
        return in.params->value(k::Angle, in.localFrame, 10.0) * std::numbers::pi / 180.0;
    }
    static void centre(const EffectInput& in, float* u, float* v)
    {
        layerGeometry(in).centre(in, in.params->value(k::CenterX, in.localFrame, 0.0),
            in.params->value(k::CenterY, in.localFrame, 0.0), u, v);
    }
};

class ZoomBlur final : public PathBlur
{
public:
    bool isIdentity(const ParamSet& p, int64_t f) const override
    {
        return p.value(k::Amount, f, 20.0) == 0.0;
    }

protected:
    double pathLengthPx(const EffectInput& in) const override
    {
        float u = 0, v = 0;
        centre(in, &u, &v);
        return std::abs(amount(in)) * maxRadiusPx(in, u, v);
    }
    double extentPx(const ParamSet& p, int64_t f, QSizeF content) const override
    {
        // A pixel at distance r averages towards the centre down to r (1 - amount): the
        // streaks reach r = R / (1 - amount); capped at R (the layer at most doubles).
        const double a = std::clamp(std::abs(p.value(k::Amount, f, 20.0)) / 100.0, 0.0, kMaxZoomAmount);
        const double radius
            = std::hypot(0.5 * content.width() + std::abs(p.value(k::CenterX, f, 0.0)),
                0.5 * content.height() + std::abs(p.value(k::CenterY, f, 0.0)));
        return std::min(radius, radius * a / (1.0 - a));
    }
    void setPath(GlKit& kit, const EffectInput& in, double fraction) override
    {
        float u = 0, v = 0;
        centre(in, &u, &v);
        kit.gl()->glUniform1i(m_kind, 2);
        // A positive amount streaks towards the centre (the image shrinks), a negative one
        // streaks outwards (it grows).
        const double a = amount(in);
        const double log = a >= 0.0 ? std::log(1.0 - a) : -std::log(1.0 + a);
        kit.gl()->glUniform1f(m_logScale, float(log * fraction));
        const double exclusion
            = std::clamp(in.params->value(k::CenterExclusion, in.localFrame, 0.0) / 100.0, 0.0, 1.0);
        kit.gl()->glUniform1f(m_excl, float(exclusion * maxRadiusPx(in, u, v)));
        kit.gl()->glUniform2f(m_centre, u, v);
    }

private:
    static double amount(const EffectInput& in)
    {
        return std::clamp(in.params->value(k::Amount, in.localFrame, 20.0) / 100.0,
            -kMaxZoomAmount, kMaxZoomAmount);
    }
    static void centre(const EffectInput& in, float* u, float* v)
    {
        layerGeometry(in).centre(in, in.params->value(k::CenterX, in.localFrame, 0.0),
            in.params->value(k::CenterY, in.localFrame, 0.0), u, v);
    }
};

const GlEffectFactory kBlurTable[] = {
    {fxid::BoxBlur, &make<BoxBlur>},
    {fxid::DirectionalBlur, &make<DirectionalBlur>},
    {fxid::RadialBlur, &make<RadialBlur>},
    {fxid::ZoomBlur, &make<ZoomBlur>},
};

} // namespace

std::span<const GlEffectFactory> blurGlEffects()
{
    return kBlurTable;
}

} // namespace kk::render
