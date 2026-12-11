// SPDX-License-Identifier: GPL-3.0-or-later
// NoiseTexture — the maths of the Noise Texture generator (spec 271): value, Perlin, simplex and
// Worley noise with fractal octaves. The CPU functions are the reference the GLSL twin
// (kGlslNoiseTexture) is tested against. Written from the published maths of the four noises
// (lattice interpolation, Perlin's gradient noise, the simplex grid skew of 1/3 and 1/6,
// Worley's nearest feature point); no code of anyone else is used.
#pragma once

#include <cstdint>

namespace kk::render::noisetex {

/// Stored choice values of the generator's Type parameter, in the order of Type.
inline constexpr char kValue[] = "value";
inline constexpr char kPerlin[] = "perlin";
inline constexpr char kSimplex[] = "simplex";
inline constexpr char kWorley[] = "worley";

enum class Type : int {
    Value = 0,
    Perlin = 1,
    Simplex = 2,
    Worley = 3
};

/// 0 .. 1 noise of @p type at timeline pixel (@p x, @p y): @p octaves layers (each twice the
/// frequency and @p gain times the weight of the one before) of features @p scalePx wide, at
/// position @p evolution of the time axis.
[[nodiscard]] float fractal(Type type, float x, float y, float scalePx, int octaves, float gain,
    float evolution, uint32_t seed);

/// GLSL twin of fractal(): `float noiseTexture(int type, vec2 p, float scalePx, int octaves,
/// float gain, float evolution, uint seed)`. Needs GLSL of testpattern::kGlslNoise first.
inline constexpr char kGlslNoiseTexture[] = R"(
const vec3 kNtGrad[12] = vec3[12](vec3(1.0, 1.0, 0.0), vec3(-1.0, 1.0, 0.0), vec3(1.0, -1.0, 0.0),
    vec3(-1.0, -1.0, 0.0), vec3(1.0, 0.0, 1.0), vec3(-1.0, 0.0, 1.0), vec3(1.0, 0.0, -1.0),
    vec3(-1.0, 0.0, -1.0), vec3(0.0, 1.0, 1.0), vec3(0.0, -1.0, 1.0), vec3(0.0, 1.0, -1.0),
    vec3(0.0, -1.0, -1.0));
vec3 ntGrad(ivec3 i, uint seed)
{
    uint h = noiseHash(uint(i.x), uint(i.y), seed ^ (uint(i.z) * 0x9e3779b9u));
    return kNtGrad[h % 12u];
}
float ntPerlin(vec3 p, uint seed)
{
    vec3 fl = floor(p);
    ivec3 i = ivec3(fl);
    vec3 f = p - fl;
    vec3 t = f * f * f * (f * (f * 6.0 - 15.0) + 10.0);
    float v[8];
    for (int c = 0; c < 8; ++c) {
        ivec3 o = ivec3(c & 1, (c >> 1) & 1, (c >> 2) & 1);
        v[c] = dot(ntGrad(i + o, seed), f - vec3(o));
    }
    float x0 = mix(mix(v[0], v[1], t.x), mix(v[2], v[3], t.x), t.y);
    float x1 = mix(mix(v[4], v[5], t.x), mix(v[6], v[7], t.x), t.y);
    return clamp(0.5 + 0.8 * mix(x0, x1, t.z), 0.0, 1.0);
}
float ntCorner(vec3 d, ivec3 i, uint seed)
{
    float t = 0.6 - dot(d, d);
    if (t <= 0.0)
        return 0.0;
    t *= t;
    return t * t * dot(ntGrad(i, seed), d);
}
float ntSimplex(vec3 p, uint seed)
{
    const float F3 = 0.3333333333, G3 = 0.1666666667;
    float s = (p.x + p.y + p.z) * F3;
    ivec3 i = ivec3(floor(p + s));
    float tt = float(i.x + i.y + i.z) * G3;
    vec3 d0 = p - (vec3(i) - tt);
    ivec3 o1, o2;
    if (d0.x >= d0.y) {
        if (d0.y >= d0.z) { o1 = ivec3(1, 0, 0); o2 = ivec3(1, 1, 0); }
        else if (d0.x >= d0.z) { o1 = ivec3(1, 0, 0); o2 = ivec3(1, 0, 1); }
        else { o1 = ivec3(0, 0, 1); o2 = ivec3(1, 0, 1); }
    } else {
        if (d0.y < d0.z) { o1 = ivec3(0, 0, 1); o2 = ivec3(0, 1, 1); }
        else if (d0.x < d0.z) { o1 = ivec3(0, 1, 0); o2 = ivec3(0, 1, 1); }
        else { o1 = ivec3(0, 1, 0); o2 = ivec3(1, 1, 0); }
    }
    float n = ntCorner(d0, i, seed)
        + ntCorner(d0 - vec3(o1) + G3, i + o1, seed)
        + ntCorner(d0 - vec3(o2) + 2.0 * G3, i + o2, seed)
        + ntCorner(d0 - 1.0 + 3.0 * G3, i + 1, seed);
    return clamp(0.5 + 16.0 * n, 0.0, 1.0);
}
float ntWorley(vec3 p, uint seed)
{
    ivec2 c = ivec2(floor(p.xy));
    float best = 4.0;
    for (int dy = -1; dy <= 1; ++dy) {
        for (int dx = -1; dx <= 1; ++dx) {
            ivec2 n = c + ivec2(dx, dy);
            uint h1 = noiseHash(uint(n.x), uint(n.y), seed);
            uint h2 = noiseHash(uint(n.x), uint(n.y), seed + 1u);
            float a = 6.2831853 * float(h1 & 0xffffu) / 65535.0;
            float b = 6.2831853 * float(h2 & 0xffffu) / 65535.0;
            vec2 pt = vec2(n) + 0.5 + 0.45 * vec2(sin(a + p.z), cos(b + p.z * 0.7));
            best = min(best, length(pt - p.xy));
        }
    }
    return 1.0 - clamp(best, 0.0, 1.0);
}
float noiseTexture(int type, vec2 p, float scalePx, int octaves, float gain, float evolution, uint seed)
{
    float sum = 0.0, norm = 0.0, amp = 1.0, freq = 1.0;
    for (int o = 0; o < octaves; ++o) {
        float off = 37.0 * float(o);
        vec3 q = vec3(p / scalePx * freq + off, evolution * freq + off);
        float v = type == 1 ? ntPerlin(q, seed + uint(o)) : type == 2 ? ntSimplex(q, seed + uint(o))
            : type == 3 ? ntWorley(q, seed + uint(o)) : valueNoise3(q, seed + uint(o));
        sum += amp * v;
        norm += amp;
        amp *= gain;
        freq *= 2.0;
    }
    return sum / norm;
}
)";

} // namespace kk::render::noisetex
