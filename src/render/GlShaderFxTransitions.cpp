// SPDX-License-Identifier: GPL-3.0-or-later
// GlShaderFxTransitions — the Shader FX transitions of GitHub issue 51 (spec 271): Lens Flare
// Wipe, Ripple Dissolve, Light Leak and Data Glitch. Written from the maths of each look (a
// travelling edge with a light source on it; radial sine waves that bend both pictures; screen-
// blended coloured noise; per-strip random shifts with split colour channels). Not taken from
// gl-transitions or Shadertoy. One shader, `uKind` picks the picture. Every kind starts as the
// outgoing picture and ends as the incoming one: the strength of the effect is zero at both ends.
#include "core/TransitionKeys.h"
#include "render/GlShaderTransition.h"

#include <cmath>
#include <numbers>

namespace kk::render {

namespace {

namespace k = tkeys;

const char* const kShaderFxFamily = R"(
uniform sampler2D uA;
uniform sampler2D uB;
uniform float uProgress;
uniform int uKind;
uniform float uAspect;
uniform vec2 uCenter;     // offset in uv units
uniform float uAngle;     // radians
uniform float uStrength;  // 0..n
uniform float uSize;
uniform float uSoft;
uniform float uCount;
uniform vec3 uColor;

const float PI = 3.14159265;

vec4 A(vec2 uv) { return texture(uA, clamp(uv, 0.0, 1.0)); }
vec4 B(vec2 uv) { return texture(uB, clamp(uv, 0.0, 1.0)); }
float hash1(float n) { return fract(sin(n * 12.9898 + 78.233) * 43758.5453); }
float hash2(vec2 p) { return fract(sin(dot(p, vec2(127.1, 311.7))) * 43758.5453); }
float vnoise(vec2 p)
{
    vec2 i = floor(p);
    vec2 f = fract(p);
    f = f * f * (3.0 - 2.0 * f);
    return mix(mix(hash2(i), hash2(i + vec2(1.0, 0.0)), f.x),
        mix(hash2(i + vec2(0.0, 1.0)), hash2(i + vec2(1.0, 1.0)), f.x), f.y);
}
float fbm(vec2 p) { return 0.5 * vnoise(p) + 0.3 * vnoise(p * 2.03 + 7.1) + 0.2 * vnoise(p * 4.1 + 3.7); }
// Light added to a premultiplied picture: the alpha rises with it.
vec4 addLight(vec4 m, vec3 light)
{
    float a = clamp(m.a + max(light.r, max(light.g, light.b)), 0.0, 1.0);
    return vec4(min(m.rgb + light, vec3(a)), a);
}

void main()
{
    float t = uProgress;
    vec2 uv = vUv;
    float bell = max(sin(PI * t), 0.0);
    vec2 sq = vec2(uAspect, 1.0); // uv -> square units

    if (uKind == 0) {
        // Lens flare wipe: the edge runs across the frame along uAngle, B behind it; a flare
        // sits on the edge: core, a bar of light, a horizontal streak and ghosts through the
        // frame centre.
        vec2 dir = vec2(cos(uAngle), sin(uAngle));
        float L = abs(dir.x) * uAspect + abs(dir.y);
        vec2 p = (uv - 0.5) * sq;
        float s = dot(p, dir) / L + 0.5;
        float e = mix(-0.2, 1.2, t);
        float w = 0.01 + 0.12 * uSoft;
        float m = 1.0 - smoothstep(e - w, e + w, s);
        vec4 base = mix(A(uv), B(uv), m);
        vec2 perp = vec2(-dir.y, dir.x);
        vec2 f = (dir * (e - 0.5) * L + perp * uCenter.y * 1.0);       // flare, square units
        vec2 d = p - f;
        float r = length(d) / uSize;
        float env = smoothstep(0.0, 0.15, t) * (1.0 - smoothstep(0.85, 1.0, t));
        float core = exp(-r * r * 90.0) + 0.25 / (1.0 + r * r * 220.0);
        float bar = exp(-pow((s - e) * L / (0.05 * uSize), 2.0)) * 0.35;
        float streak = exp(-abs(d.y) / (0.012 * uSize)) * exp(-abs(d.x) / (0.7 * uSize)) * 0.7;
        vec3 light = uColor * (core + bar + streak);
        vec2 axis = -f; // from the flare to the frame centre
        vec3 tints[3] = vec3[3](vec3(0.4, 0.8, 1.0), vec3(1.0, 0.55, 0.3), vec3(0.6, 1.0, 0.6));
        float pos[3] = float[3](0.5, 1.0, 1.6);
        float rad[3] = float[3](0.10, 0.06, 0.14);
        for (int i = 0; i < 3; ++i) {
            vec2 g = f + axis * pos[i];
            float gd = length(p - g) / (rad[i] * uSize);
            light += tints[i] * uColor * (smoothstep(1.0, 0.7, gd) * 0.18 + exp(-gd * gd * 5.0) * 0.1);
        }
        fragColor = addLight(base, light * env * uStrength);
    } else if (uKind == 1) {
        // Ripple dissolve: B grows from a centre as a ripple; both pictures are bent by waves
        // that run outwards, strongest around the front.
        vec2 c = vec2(0.5) + uCenter;
        vec2 p = (uv - c) * sq;
        float r = length(p);
        float far = length(max(c, 1.0 - c) * sq);
        float w = 0.08 + 0.2 * uSoft;
        float R = mix(-(w + 0.06), far + w + 0.06, t);
        float front = r - R;
        float band = exp(-front * front / 0.06);
        float phase = 6.2831853 * uCount * (r - R);
        float lively = sqrt(bell) * (0.5 + 0.5 * bell);
        float disp = uStrength * 0.03 * sin(phase) * band * lively;
        vec2 radial = r > 1e-4 ? p / r : vec2(0.0);
        vec2 uvd = uv + radial * disp / sq;
        float m = 1.0 - smoothstep(-w, w, front);
        vec4 col = mix(A(uvd), B(uvd), m);
        // Light on the slope of the waves.
        float shade = 1.0 + uStrength * 0.18 * cos(phase) * band * lively;
        fragColor = vec4(col.rgb * shade, col.a);
    } else if (uKind == 2) {
        // Light leak: warm coloured light sweeps in along uAngle, covers the cut at its peak
        // (screen blended) and drains away.
        vec2 dir = vec2(cos(uAngle), sin(uAngle));
        vec2 p = (uv - 0.5) * sq;
        float s = dot(p, dir);
        float travel = mix(-1.1, 1.1, t) * uSize;
        float front = 1.0 - smoothstep(0.0, 1.4 * uSize, abs(s - travel * 0.6));
        float big = max(sin(PI * t), 0.0);
        float n1 = fbm(p / uSize * 1.6 + vec2(t * 1.3, -t * 0.7));
        float n2 = fbm(p / uSize * 2.4 + vec2(-t * 0.9, t * 1.1) + 11.0);
        float field = clamp(smoothstep(0.15, 0.85, 0.35 + 0.8 * n1) * (0.35 + 0.65 * front) + 0.5 * big * big, 0.0, 1.0);
        vec3 c1 = uColor;
        vec3 c2 = mix(uColor, vec3(1.0, 0.22, 0.45), 0.65);
        vec3 c3 = mix(uColor, vec3(1.0, 0.92, 0.55), 0.7);
        vec3 col = mix(mix(c1, c2, smoothstep(0.3, 0.7, n2)), c3, smoothstep(0.55, 1.0, n1 * field + 0.2 * big));
        vec3 light = col * field * pow(big, 1.15) * uStrength * 1.15;
        vec4 m = mix(A(uv), B(uv), smoothstep(0.42, 0.58, t));
        vec3 screen = m.rgb + light - m.rgb * light;
        float a = clamp(m.a + max(light.r, max(light.g, light.b)), 0.0, 1.0);
        fragColor = vec4(min(screen, vec3(a)), a);
    } else {
        // Data glitch: horizontal strips jump sideways, blocks repeat from elsewhere, the
        // colour channels part. Each strip switches to B at its own moment.
        float steps = floor(t * 14.0);
        float n = floor(uCount * (0.6 + 0.8 * hash1(steps + 3.0)));
        float strip = floor(uv.y * n);
        float hs = hash2(vec2(strip, steps));
        float amount = uStrength * bell;
        float shift = (hash2(vec2(strip, steps + 41.0)) < 0.55 ? (hs - 0.5) * 0.4 : 0.0) * amount;
        vec2 cell = floor(uv * vec2(uAspect, 1.0) * 9.0);
        float hb = hash2(cell + steps * 7.0);
        vec2 jump = hb < 0.12 * amount ? (vec2(hash1(hb * 91.0), hash1(hb * 17.0)) - 0.5) * 0.35 : vec2(0.0);
        float thr = 0.12 + 0.76 * hash2(vec2(strip, 5.0));
        float split = 0.012 * amount;
        vec3 rgb;
        float alpha = 0.0;
        for (int ch = 0; ch < 3; ++ch) {
            vec2 u = uv + vec2(shift + float(ch - 1) * split, 0.0) + jump;
            bool useB = t > thr + float(ch) * 0.025;
            vec4 c = useB ? B(u) : A(u);
            rgb[ch] = c[ch];
            alpha += c.a / 3.0;
        }
        rgb *= 1.0 + 0.12 * (hash2(vec2(floor(uv.y * 240.0), steps)) - 0.5) * amount;
        fragColor = vec4(min(rgb, vec3(alpha)), alpha);
    }
}
)";

enum Kind {
    LensFlareWipe = 0,
    RippleDissolve,
    LightLeak,
    DataGlitch
};

double percent(const TransitionInput& in, const QString& key, double def, double max)
{
    return std::clamp(numberParam(in, key, def), 0.0, max) / 100.0;
}

using Setter = std::function<void(GlKit&, const GlProgram&, const TransitionInput&)>;

std::unique_ptr<GlTransition> make(const char* id, int kind, Setter extra)
{
    return std::make_unique<ShaderTransition>(id, kShaderFxFamily,
        [kind, extra = std::move(extra)](
            GlKit& kit, const GlProgram& program, const TransitionInput& in) {
            setInt(kit, program, "uKind", kind);
            setFloat(kit, program, "uAspect", double(in.size.width()) / double(in.size.height()));
            setVec2(kit, program, "uCenter", 0, 0);
            setFloat(kit, program, "uAngle", 0);
            setFloat(kit, program, "uStrength", 1);
            setFloat(kit, program, "uSize", 1);
            setFloat(kit, program, "uSoft", 0.2);
            setFloat(kit, program, "uCount", 6);
            kit.gl()->glUniform3f(program.uniform(kit.gl(), "uColor"), 1.f, 1.f, 1.f);
            if (extra)
                extra(kit, program, in);
        });
}

void setTint(GlKit& kit, const GlProgram& program, const TransitionInput& in, const QColor& def)
{
    const QColor c = staticColor(*in.params, k::Color, def);
    kit.gl()->glUniform3f(
        program.uniform(kit.gl(), "uColor"), float(c.redF()), float(c.greenF()), float(c.blueF()));
}

void add(std::vector<GlTransitionFactory>& out, const char* id, int kind, Setter extra)
{
    out.push_back({QLatin1String(id), [=] { return make(id, kind, extra); }});
}

} // namespace

void appendShaderFxTransitions(std::vector<GlTransitionFactory>& out)
{
    add(out, "lens_flare_wipe", LensFlareWipe,
        [](GlKit& kit, const GlProgram& program, const TransitionInput& in) {
            setFloat(
                kit, program, "uAngle", numberParam(in, k::Angle, 0) * std::numbers::pi / 180.0);
            setFloat(kit, program, "uStrength", percent(in, k::Strength, 100, 300));
            setFloat(kit, program, "uSize", std::max(0.1, percent(in, k::Size, 100, 300)));
            setFloat(kit, program, "uSoft", percent(in, k::Softness, 20, 100));
            setVec2(kit, program, "uCenter", 0, numberParam(in, k::OffsetY, 0) / 100.0);
            setTint(kit, program, in, QColor(255, 220, 170));
        });
    add(out, "ripple_dissolve", RippleDissolve,
        [](GlKit& kit, const GlProgram& program, const TransitionInput& in) {
            setFloat(kit, program, "uStrength", percent(in, k::Strength, 60, 100));
            setFloat(kit, program, "uCount", std::clamp(numberParam(in, k::Count, 6), 1.0, 30.0));
            setFloat(kit, program, "uSoft", percent(in, k::Softness, 40, 100));
            setVec2(kit, program, "uCenter", numberParam(in, k::OffsetX, 0) / 100.0,
                numberParam(in, k::OffsetY, 0) / 100.0);
        });
    add(out, "light_leak", LightLeak,
        [](GlKit& kit, const GlProgram& program, const TransitionInput& in) {
            setFloat(
                kit, program, "uAngle", numberParam(in, k::Angle, 20) * std::numbers::pi / 180.0);
            setFloat(kit, program, "uStrength", percent(in, k::Strength, 100, 200));
            setFloat(kit, program, "uSize", std::max(0.1, percent(in, k::Size, 100, 400)));
            setTint(kit, program, in, QColor(255, 140, 50));
        });
    add(out, "data_glitch", DataGlitch,
        [](GlKit& kit, const GlProgram& program, const TransitionInput& in) {
            setFloat(kit, program, "uStrength", percent(in, k::Strength, 70, 100));
            setFloat(kit, program, "uCount", std::clamp(numberParam(in, k::Count, 18), 4.0, 80.0));
        });
}

} // namespace kk::render
