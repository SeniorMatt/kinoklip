// SPDX-License-Identifier: GPL-3.0-or-later
// GlDepthEffects — the pixels of Depth Map, Rack Focus and Relight (spec 382). The depth map is
// made by the AI model in the background (matting/DepthMap.h). While the map of a frame is not
// ready, or the model is not there, the layer is left as it is (an export waits for the map).
#include "core/VideoEffectKeys.h"
#include "matting/DepthMap.h"
#include "render/GlEffectBase.h"

#include <algorithm>
#include <cmath>
#include <string>

namespace kk::render {

namespace {

using namespace fx;
namespace k = fxkeys;

double val(const ParamSet& p, const QString& key, int64_t f, double fallback)
{
    return p.value(key, f, fallback);
}

/// A depth effect: the map of the frame as a texture (unit 1, red, row 0 = top, 1 = nearest).
class DepthEffect : public PassEffect
{
public:
    void destroy(GlKit& kit) override
    {
        if (m_texture)
            kit.gl()->glDeleteTextures(1, &m_texture);
        m_texture = 0;
        m_uploaded.reset();
        PassEffect::destroy(kit);
    }

protected:
    bool fetchDepth(GlKit& kit, const EffectInput& in)
    {
        if (in.mediaPath.isEmpty())
            return false;
        const ParamSet& p = *in.params;
        const auto map = matting::depthMap(in.mediaPath, in.sourceSeconds, in.fps,
            std::clamp(val(p, k::DepthSteady, in.localFrame, 50), 0.0, 100.0) / 100.0,
            choiceParam(p, k::DepthQuality, fxchoice::DepthPreview) == fxchoice::DepthFull,
            in.waitForAi);
        if (!map || map->isNull())
            return false;
        upload(kit, map);
        return true;
    }

    GLuint m_texture = 0;
    std::shared_ptr<const QImage> m_uploaded;

private:
    void upload(GlKit& kit, const std::shared_ptr<const QImage>& map)
    {
        if (m_uploaded == map && m_texture)
            return;
        GlFunctions* gl = kit.gl();
        if (!m_texture) {
            gl->glGenTextures(1, &m_texture);
            gl->glBindTexture(GL_TEXTURE_2D, m_texture);
            gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        }
        gl->glBindTexture(GL_TEXTURE_2D, m_texture);
        gl->glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        gl->glPixelStorei(GL_UNPACK_ROW_LENGTH, GLint(map->bytesPerLine()));
        gl->glTexImage2D(GL_TEXTURE_2D, 0, GL_R8, map->width(), map->height(), 0, GL_RED,
            GL_UNSIGNED_BYTE, map->constBits());
        gl->glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
        gl->glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
        gl->glBindTexture(GL_TEXTURE_2D, 0);
        m_uploaded = map;
    }
};

// ---- depth_map ----

const char* const kMapShader = R"(
uniform sampler2D uTex;
uniform sampler2D uSecond;  // depth
uniform vec4 uContent;      // content rectangle of the layer in uv
uniform int uMode;          // 0 map, 1 mask, 2 keep the range
uniform vec2 uRange;        // near and far limit, distance 0..1
uniform float uSoft;
uniform int uInvert;
void main()
{
    vec4 c = texture(uTex, vUv);
    vec2 t = (vUv - uContent.xy) / (uContent.zw - uContent.xy);
    float depth = texture(uSecond, clamp(t, vec2(0.0), vec2(1.0))).r;
    if (uMode == 0) {
        fragColor = vec4(vec3(depth) * c.a, c.a);
        return;
    }
    float d = 1.0 - depth;
    float h = uSoft * 0.5 + 0.0005;
    // A range that reaches an end of the scale has no soft edge there.
    float a = uRange.x <= 0.0 ? 1.0 : smoothstep(uRange.x - h, uRange.x + h, d);
    float b = uRange.y >= 1.0 ? 1.0 : 1.0 - smoothstep(uRange.y - h, uRange.y + h, d);
    float m = a * b;
    if (uInvert != 0)
        m = 1.0 - m;
    fragColor = uMode == 1 ? vec4(vec3(m) * c.a, c.a) : c * m;
}
)";

class DepthMapEffect final : public DepthEffect
{
public:
    bool initialize(GlKit& kit, QString* why) override
    {
        if (!build(kit, "depth_map", kMapShader, why))
            return false;
        m_content = uniform(kit, "uContent");
        m_mode = uniform(kit, "uMode");
        m_range = uniform(kit, "uRange");
        m_soft = uniform(kit, "uSoft");
        m_invert = uniform(kit, "uInvert");
        return true;
    }

    PooledTarget apply(GlKit& kit, const EffectInput& in) override
    {
        if (!fetchDepth(kit, in))
            return {};
        const ParamSet& p = *in.params;
        const QString output = choiceParam(p, k::DepthOutput, fxchoice::DepthShowMap);
        const LayerGeometry g = layerGeometry(in);
        PooledTarget out = begin(kit, *in.layer);
        GlFunctions* gl = kit.gl();
        gl->glUniform4f(m_content, g.x0, g.y0, g.x1, g.y1);
        gl->glUniform1i(m_mode,
            output == fxchoice::DepthShowMask ? 1
                : output == fxchoice::DepthCut ? 2
                                               : 0);
        gl->glUniform2f(m_range, float(val(p, k::DepthNear, in.localFrame, 0) / 100.0),
            float(val(p, k::DepthFar, in.localFrame, 50) / 100.0));
        gl->glUniform1f(m_soft, float(val(p, k::DepthSoftness, in.localFrame, 10) / 100.0));
        gl->glUniform1i(m_invert, boolParam(p, k::DepthInvert, false) ? 1 : 0);
        draw(kit, *in.layer, m_texture);
        return out;
    }

private:
    GLint m_content = -1, m_mode = -1, m_range = -1, m_soft = -1, m_invert = -1;
};

// ---- rack_focus ----

// Pass 1: how far out of focus every pixel is (r, 0..1 of the largest blur) and its distance (g).
// The map is coarser than the picture: each pixel takes the depth of the neighbours that have its
// own colour, so the edge of the blur follows the edge in the picture and not the map's.
const char* const kCocShader = R"(
uniform sampler2D uTex;
uniform sampler2D uSecond;  // depth
uniform vec4 uContent;
uniform vec2 uStep;         // one depth texel in content units
uniform float uFocus;       // distance 0..1
uniform float uHalf;        // half the depth of field
void main()
{
    vec2 size = uContent.zw - uContent.xy;
    vec2 t = (vUv - uContent.xy) / size;
    vec3 own = straight(texture(uTex, vUv));
    float sum = 0.0;
    float wsum = 0.0;
    for (int y = -1; y <= 1; ++y) {
        for (int x = -1; x <= 1; ++x) {
            vec2 o = vec2(float(x), float(y)) * uStep;
            vec3 diff = straight(texture(uTex, vUv + o * size)) - own;
            float w = exp(-dot(diff, diff) * 40.0) / (1.0 + float(x * x + y * y));
            sum += w * texture(uSecond, clamp(t + o, vec2(0.0), vec2(1.0))).r;
            wsum += w;
        }
    }
    float d = 1.0 - sum / wsum;
    float coc = clamp((abs(d - uFocus) - uHalf) / 0.35, 0.0, 1.0);
    fragColor = vec4(coc, d, 0.0, 1.0);
}
)";

// Pass 2: scatter-as-gather over a spiral. A sample reaches the pixel if its own blur is as wide
// as the way to it; one behind the pixel is held to the pixel's blur, so a sharp subject gets no
// background over it and leaves no halo of itself in the blurred background. A sample that does
// not reach counts as the colour gathered so far.
const char* const kGatherShader = R"(
uniform sampler2D uTex;
uniform sampler2D uSecond;  // coc, distance
uniform vec2 uTexel;
uniform float uRadius;      // largest blur in layer pixels
uniform vec2 uBoost;        // highlight weight, threshold
uniform int uBlades;        // 0 = round
uniform int uTaps;
void main()
{
    vec2 own = texture(uSecond, vUv).rg;
    float ownRadius = own.r * uRadius;
    vec4 sum = texture(uTex, vUv);
    float wsum = 1.0;
    for (int i = 0; i < uTaps; ++i) {
        float unit = sqrt((float(i) + 0.5) / float(uTaps));
        float a = float(i) * 2.39996323;
        float shape = 1.0;
        if (uBlades > 0) {
            float sector = 6.28318531 / float(uBlades);
            shape = cos(sector * 0.5) / cos(mod(a, sector) - sector * 0.5);
        }
        vec2 at = vUv + vec2(cos(a), sin(a)) * unit * uRadius * shape * uTexel;
        vec2 other = textureLod(uSecond, at, 0.0).rg;
        float reach = other.r * uRadius;
        if (other.g > own.g + 0.02)
            reach = min(reach, ownRadius * 2.0);
        float m = smoothstep(-0.5, 0.5, reach - unit * uRadius);
        vec4 s = textureLod(uTex, at, 0.0);
        float w = 1.0 + uBoost.x * m * smoothstep(uBoost.y, 1.0, luma(straight(s)));
        sum += mix(sum / wsum, s, m) * w;
        wsum += w;
    }
    fragColor = sum / wsum;
}
)";

// Pass 3: fills the gaps between the spiral's samples where the picture is blurred.
const char* const kSmoothShader = R"(
uniform sampler2D uTex;
uniform sampler2D uSecond;  // coc, distance
uniform vec2 uTexel;
uniform float uSpacing;     // half the distance between samples at the largest blur, pixels
void main()
{
    float r = texture(uSecond, vUv).r * uSpacing;
    vec4 sum = vec4(0.0);
    for (int y = -1; y <= 1; ++y)
        for (int x = -1; x <= 1; ++x)
            sum += texture(uTex, vUv + vec2(float(x), float(y)) * r * uTexel)
                * float((2 - abs(x)) * (2 - abs(y)));
    fragColor = sum / 16.0;
}
)";

class RackFocus final : public DepthEffect
{
public:
    bool initialize(GlKit& kit, QString* why) override
    {
        if (!build(kit, "rack_focus", kGatherShader, why, true)
            || !m_coc.build(kit.gl(), "rack_focus_coc",
                (std::string(kGlslCommon) + kCocShader).c_str(), why)
            || !m_smooth.build(kit.gl(), "rack_focus_smooth", kSmoothShader, why))
            return false;
        GlFunctions* gl = kit.gl();
        m_texel = uniform(kit, "uTexel");
        m_radius = uniform(kit, "uRadius");
        m_boost = uniform(kit, "uBoost");
        m_blades = uniform(kit, "uBlades");
        m_taps = uniform(kit, "uTaps");
        gl->glUseProgram(m_coc.id);
        gl->glUniform1i(m_coc.uniform(gl, "uTex"), 0);
        gl->glUniform1i(m_coc.uniform(gl, "uSecond"), 1);
        m_content = m_coc.uniform(gl, "uContent");
        m_step = m_coc.uniform(gl, "uStep");
        m_focus = m_coc.uniform(gl, "uFocus");
        m_half = m_coc.uniform(gl, "uHalf");
        gl->glUseProgram(m_smooth.id);
        gl->glUniform1i(m_smooth.uniform(gl, "uTex"), 0);
        gl->glUniform1i(m_smooth.uniform(gl, "uSecond"), 1);
        m_smoothTexel = m_smooth.uniform(gl, "uTexel");
        m_spacing = m_smooth.uniform(gl, "uSpacing");
        gl->glUseProgram(0);
        return true;
    }

    void destroy(GlKit& kit) override
    {
        m_coc.destroy(kit.gl());
        m_smooth.destroy(kit.gl());
        DepthEffect::destroy(kit);
    }

    bool isIdentity(const ParamSet& p, int64_t f) const override
    {
        return val(p, k::FocusBlur, f, 20) <= 0.0;
    }

    PooledTarget apply(GlKit& kit, const EffectInput& in) override
    {
        const ParamSet& p = *in.params;
        const double radius = val(p, k::FocusBlur, in.localFrame, 20) * in.scale;
        if (radius < kMinRadiusPx || !fetchDepth(kit, in))
            return {};
        GlFunctions* gl = kit.gl();
        const LayerGeometry g = layerGeometry(in);
        const QSize size = in.layer->size;

        PooledTarget coc = kit.acquire(size, in.layer->format);
        kit.bindTarget(*coc);
        kit.setBlendOver(false);
        gl->glUseProgram(m_coc.id);
        kit.setFullscreen(m_coc);
        gl->glUniform4f(m_content, g.x0, g.y0, g.x1, g.y1);
        gl->glUniform2f(m_step, 1.f / float(std::max(1, m_uploaded->width())),
            1.f / float(std::max(1, m_uploaded->height())));
        gl->glUniform1f(m_focus, float(val(p, k::FocusDistance, in.localFrame, 20) / 100.0));
        gl->glUniform1f(m_half, float(val(p, k::FocusDepth, in.localFrame, 15) / 200.0));
        draw(kit, *in.layer, m_texture);

        const int taps = std::clamp(int(radius * radius * 0.4), 48, 220);
        const QString aperture = choiceParam(p, k::FocusAperture, fxchoice::ApertureRound);
        PooledTarget disc = begin(kit, *in.layer);
        gl->glUniform2f(m_texel, 1.f / float(size.width()), 1.f / float(size.height()));
        gl->glUniform1f(m_radius, float(radius));
        gl->glUniform2f(m_boost, float(8.0 * val(p, k::FocusHighlights, in.localFrame, 40) / 100.0),
            float(std::clamp(val(p, k::FocusThreshold, in.localFrame, 75) / 100.0, 0.0, 0.99)));
        gl->glUniform1i(m_blades,
            aperture == fxchoice::ApertureSix       ? 6
                : aperture == fxchoice::ApertureEight ? 8
                                                      : 0);
        gl->glUniform1i(m_taps, taps);
        draw(kit, *in.layer, coc->texture);

        PooledTarget out = kit.acquire(size, in.layer->format);
        kit.bindTarget(*out);
        kit.setBlendOver(false);
        gl->glUseProgram(m_smooth.id);
        kit.setFullscreen(m_smooth);
        gl->glUniform2f(m_smoothTexel, 1.f / float(size.width()), 1.f / float(size.height()));
        // Samples of the spiral lie about sqrt(area / taps) apart.
        gl->glUniform1f(m_spacing, float(radius * std::sqrt(3.14159265 / taps) * 0.5));
        draw(kit, *disc, coc->texture);
        return out;
    }

private:
    GlProgram m_coc, m_smooth;
    GLint m_texel = -1, m_radius = -1, m_boost = -1, m_blades = -1, m_taps = -1;
    GLint m_content = -1, m_step = -1, m_focus = -1, m_half = -1;
    GLint m_smoothTexel = -1, m_spacing = -1;
};

// ---- relight ----

const char* const kRelightShader = R"(
uniform sampler2D uTex;
uniform sampler2D uSecond;  // depth
uniform vec4 uContent;
uniform vec2 uStep;         // two depth texels in content units
uniform float uAspect;      // content width / height
uniform vec3 uLight;        // position: x, y in content units, z = height above the picture plane
uniform vec3 uColor;
uniform float uStrength;
uniform float uReach;
uniform float uRelief;
uniform int uOpen;
float depthAt(vec2 t) { return texture(uSecond, clamp(t, vec2(0.0), vec2(1.0))).r; }
void main()
{
    vec4 c = texture(uTex, vUv);
    if (c.a <= 0.0) {
        fragColor = vec4(0.0);
        return;
    }
    vec2 t = (vUv - uContent.xy) / (uContent.zw - uContent.xy);
    // Slope of the nearness, per unit of picture height. A silhouette is a step, not a slope:
    // without this the background beside a person turns away from the light and gets a dark rim.
    float d0 = depthAt(t);
    float jump = 0.0;
    for (int i = 1; i <= 2; ++i) {
        vec2 s = uStep * float(i);
        jump = max(jump, max(abs(depthAt(t + vec2(s.x, 0.0)) - d0), abs(depthAt(t - vec2(s.x, 0.0)) - d0)));
        jump = max(jump, max(abs(depthAt(t + vec2(0.0, s.y)) - d0), abs(depthAt(t - vec2(0.0, s.y)) - d0)));
    }
    float flatten = 1.0 - smoothstep(0.05, 0.15, jump);
    float dx = flatten * (depthAt(t + vec2(uStep.x, 0.0)) - depthAt(t - vec2(uStep.x, 0.0)))
        / (2.0 * uStep.x * uAspect);
    float dy = flatten * (depthAt(t + vec2(0.0, uStep.y)) - depthAt(t - vec2(0.0, uStep.y)))
        / (2.0 * uStep.y);
    vec3 n = normalize(vec3(-dx * uRelief, -dy * uRelief, 1.0));
    vec3 here = vec3(t.x * uAspect, t.y, depthAt(t) * 0.5);
    vec3 way = vec3(uLight.x * uAspect, uLight.y, uLight.z) - here;
    float dist = length(way);
    float lit = max(dot(n, way / max(dist, 1e-4)), 0.0) / (1.0 + (dist * dist) / (uReach * uReach));
    vec3 rgb = straight(c);
    rgb += rgb * uColor * (uStrength * lit * 2.0);
    fragColor = vec4((uOpen != 0 ? rgb : clamp(rgb, 0.0, 1.0)) * c.a, c.a);
}
)";

class Relight final : public DepthEffect
{
public:
    bool initialize(GlKit& kit, QString* why) override
    {
        if (!build(kit, "relight", kRelightShader, why, true))
            return false;
        m_content = uniform(kit, "uContent");
        m_step = uniform(kit, "uStep");
        m_aspect = uniform(kit, "uAspect");
        m_light = uniform(kit, "uLight");
        m_color = uniform(kit, "uColor");
        m_strength = uniform(kit, "uStrength");
        m_reach = uniform(kit, "uReach");
        m_relief = uniform(kit, "uRelief");
        m_open = uniform(kit, "uOpen");
        return true;
    }

    bool isIdentity(const ParamSet& p, int64_t f) const override
    {
        return val(p, k::LightStrength, f, 80) <= 0.0;
    }

    PooledTarget apply(GlKit& kit, const EffectInput& in) override
    {
        if (!fetchDepth(kit, in))
            return {};
        const ParamSet& p = *in.params;
        const int64_t f = in.localFrame;
        const LayerGeometry g = layerGeometry(in);
        const double w = std::max(1.0, double(g.width) * (g.x1 - g.x0));
        const double h = std::max(1.0, double(g.height) * (g.y1 - g.y0));
        const fxmath::Rgb color
            = colorParam(p, k::LightColor, fxmath::Rgb {1.f, 236.f / 255.f, 200.f / 255.f});
        PooledTarget out = begin(kit, *in.layer);
        GlFunctions* gl = kit.gl();
        gl->glUniform4f(m_content, g.x0, g.y0, g.x1, g.y1);
        gl->glUniform2f(m_step, 2.f / float(std::max(1, m_uploaded->width())),
            2.f / float(std::max(1, m_uploaded->height())));
        gl->glUniform1f(m_aspect, float(w / h));
        // Light Distance: negative is in front of the nearest points, positive is deeper.
        gl->glUniform3f(m_light, float(val(p, k::LightX, f, 25) / 100.0),
            float(val(p, k::LightY, f, 25) / 100.0),
            float(0.5 - val(p, k::LightDistance, f, -30) / 100.0));
        gl->glUniform3f(m_color, color.r, color.g, color.b);
        gl->glUniform1f(m_strength, float(val(p, k::LightStrength, f, 80) / 100.0));
        gl->glUniform1f(m_reach, float(std::max(5.0, val(p, k::LightReach, f, 80)) / 100.0));
        gl->glUniform1f(m_relief, float(val(p, k::LightRelief, f, 50) / 100.0));
        gl->glUniform1i(m_open, in.extended ? 1 : 0);
        draw(kit, *in.layer, m_texture);
        return out;
    }

private:
    GLint m_content = -1, m_step = -1, m_aspect = -1, m_light = -1, m_color = -1;
    GLint m_strength = -1, m_reach = -1, m_relief = -1, m_open = -1;
};

const GlEffectFactory kTable[] = {
    {fxid::DepthMap, &make<DepthMapEffect>},
    {fxid::RackFocus, &make<RackFocus>},
    {fxid::Relight, &make<Relight>},
};

} // namespace

std::span<const GlEffectFactory> depthGlEffects()
{
    return kTable;
}

} // namespace kk::render
