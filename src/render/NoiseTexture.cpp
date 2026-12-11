// SPDX-License-Identifier: GPL-3.0-or-later
// NoiseTexture — CPU reference of the Noise Texture generator (see NoiseTexture.h). Every
// function is the twin of its GLSL counterpart in kGlslNoiseTexture; keep them in step.
#include "render/NoiseTexture.h"

#include "render/Generators.h"

#include <algorithm>
#include <array>
#include <cmath>

namespace kk::render::noisetex {

namespace {

struct V3
{
    float x, y, z;
};

constexpr std::array<V3, 12> kGrad = {{{1, 1, 0}, {-1, 1, 0}, {1, -1, 0}, {-1, -1, 0}, {1, 0, 1},
    {-1, 0, 1}, {1, 0, -1}, {-1, 0, -1}, {0, 1, 1}, {0, -1, 1}, {0, 1, -1}, {0, -1, -1}}};

struct I3
{
    int x, y, z;
};

V3 grad(I3 i, uint32_t seed)
{
    const uint32_t h
        = noiseHash(uint32_t(i.x), uint32_t(i.y), seed ^ (uint32_t(i.z) * 0x9e3779b9u));
    return kGrad[h % 12u];
}

float dot3(V3 a, V3 b)
{
    return a.x * b.x + a.y * b.y + a.z * b.z;
}

float mixf(float a, float b, float t)
{
    return a + (b - a) * t;
}

float lattice(int ix, int iy, int iz, uint32_t seed)
{
    const uint32_t s = seed ^ (uint32_t(iz) * 0x9e3779b9u);
    return float(noiseHash(uint32_t(ix), uint32_t(iy), s) & 0xffffu) / 65535.f;
}

float valueNoise(V3 p, uint32_t seed)
{
    const float fx = std::floor(p.x), fy = std::floor(p.y), fz = std::floor(p.z);
    const int ix = int(fx), iy = int(fy), iz = int(fz);
    auto smooth = [](float t) { return t * t * (3.f - 2.f * t); };
    const float tx = smooth(p.x - fx), ty = smooth(p.y - fy), tz = smooth(p.z - fz);
    auto plane = [&](int dz) {
        return mixf(mixf(lattice(ix, iy, iz + dz, seed), lattice(ix + 1, iy, iz + dz, seed), tx),
            mixf(lattice(ix, iy + 1, iz + dz, seed), lattice(ix + 1, iy + 1, iz + dz, seed), tx),
            ty);
    };
    return mixf(plane(0), plane(1), tz);
}

float perlin(V3 p, uint32_t seed)
{
    const float fx = std::floor(p.x), fy = std::floor(p.y), fz = std::floor(p.z);
    const I3 i {int(fx), int(fy), int(fz)};
    const V3 f {p.x - fx, p.y - fy, p.z - fz};
    auto fade = [](float t) { return t * t * t * (t * (t * 6.f - 15.f) + 10.f); };
    const V3 t {fade(f.x), fade(f.y), fade(f.z)};
    float v[8];
    for (int c = 0; c < 8; ++c) {
        const int ox = c & 1, oy = (c >> 1) & 1, oz = (c >> 2) & 1;
        v[c] = dot3(grad({i.x + ox, i.y + oy, i.z + oz}, seed),
            {f.x - float(ox), f.y - float(oy), f.z - float(oz)});
    }
    const float x0 = mixf(mixf(v[0], v[1], t.x), mixf(v[2], v[3], t.x), t.y);
    const float x1 = mixf(mixf(v[4], v[5], t.x), mixf(v[6], v[7], t.x), t.y);
    return std::clamp(0.5f + 0.8f * mixf(x0, x1, t.z), 0.f, 1.f);
}

float corner(V3 d, I3 i, uint32_t seed)
{
    float t = 0.6f - dot3(d, d);
    if (t <= 0.f)
        return 0.f;
    t *= t;
    return t * t * dot3(grad(i, seed), d);
}

float simplex(V3 p, uint32_t seed)
{
    constexpr float F3 = 0.3333333333f, G3 = 0.1666666667f;
    const float s = (p.x + p.y + p.z) * F3;
    const I3 i {int(std::floor(p.x + s)), int(std::floor(p.y + s)), int(std::floor(p.z + s))};
    const float tt = float(i.x + i.y + i.z) * G3;
    const V3 d0 {p.x - (float(i.x) - tt), p.y - (float(i.y) - tt), p.z - (float(i.z) - tt)};
    I3 o1, o2;
    if (d0.x >= d0.y) {
        if (d0.y >= d0.z) {
            o1 = {1, 0, 0};
            o2 = {1, 1, 0};
        } else if (d0.x >= d0.z) {
            o1 = {1, 0, 0};
            o2 = {1, 0, 1};
        } else {
            o1 = {0, 0, 1};
            o2 = {1, 0, 1};
        }
    } else {
        if (d0.y < d0.z) {
            o1 = {0, 0, 1};
            o2 = {0, 1, 1};
        } else if (d0.x < d0.z) {
            o1 = {0, 1, 0};
            o2 = {0, 1, 1};
        } else {
            o1 = {0, 1, 0};
            o2 = {1, 1, 0};
        }
    }
    const float n = corner(d0, i, seed)
        + corner({d0.x - float(o1.x) + G3, d0.y - float(o1.y) + G3, d0.z - float(o1.z) + G3},
            {i.x + o1.x, i.y + o1.y, i.z + o1.z}, seed)
        + corner({d0.x - float(o2.x) + 2.f * G3, d0.y - float(o2.y) + 2.f * G3,
                     d0.z - float(o2.z) + 2.f * G3},
            {i.x + o2.x, i.y + o2.y, i.z + o2.z}, seed)
        + corner({d0.x - 1.f + 3.f * G3, d0.y - 1.f + 3.f * G3, d0.z - 1.f + 3.f * G3},
            {i.x + 1, i.y + 1, i.z + 1}, seed);
    return std::clamp(0.5f + 16.f * n, 0.f, 1.f);
}

float worley(V3 p, uint32_t seed)
{
    const int cx = int(std::floor(p.x)), cy = int(std::floor(p.y));
    float best = 4.f;
    for (int dy = -1; dy <= 1; ++dy) {
        for (int dx = -1; dx <= 1; ++dx) {
            const int nx = cx + dx, ny = cy + dy;
            const uint32_t h1 = noiseHash(uint32_t(nx), uint32_t(ny), seed);
            const uint32_t h2 = noiseHash(uint32_t(nx), uint32_t(ny), seed + 1u);
            const float a = 6.2831853f * float(h1 & 0xffffu) / 65535.f;
            const float b = 6.2831853f * float(h2 & 0xffffu) / 65535.f;
            const float px = float(nx) + 0.5f + 0.45f * std::sin(a + p.z);
            const float py = float(ny) + 0.5f + 0.45f * std::cos(b + p.z * 0.7f);
            best = std::min(best, std::hypot(px - p.x, py - p.y));
        }
    }
    return 1.f - std::clamp(best, 0.f, 1.f);
}

} // namespace

float fractal(Type type, float x, float y, float scalePx, int octaves, float gain, float evolution,
    uint32_t seed)
{
    float sum = 0.f, norm = 0.f, amp = 1.f, freq = 1.f;
    for (int o = 0; o < octaves; ++o) {
        const float off = 37.f * float(o);
        const V3 q {x / scalePx * freq + off, y / scalePx * freq + off, evolution * freq + off};
        const uint32_t s = seed + uint32_t(o);
        float v = 0.f;
        switch (type) {
        case Type::Perlin:
            v = perlin(q, s);
            break;
        case Type::Simplex:
            v = simplex(q, s);
            break;
        case Type::Worley:
            v = worley(q, s);
            break;
        case Type::Value:
            v = valueNoise(q, s);
            break;
        }
        sum += amp * v;
        norm += amp;
        amp *= gain;
        freq *= 2.f;
    }
    return sum / norm;
}

} // namespace kk::render::noisetex
