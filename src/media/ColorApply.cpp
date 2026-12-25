// SPDX-License-Identifier: GPL-3.0-or-later
// ColorApply — see ColorApply.h.
#include "media/ColorApply.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <memory>
#include <mutex>
#include <type_traits>
#include <thread>
#include <vector>

namespace kk::media {

namespace {

/// The transform as a 3D table over the 8-bit input, 64 cells a side: a 1080p frame then costs
/// a few operations per pixel instead of the curves, matrices and tone mapping. The table holds
/// linear light (before the output curve, not clipped), so clipping and the steep foot of the
/// curve do not get interpolated; the output curve is a 1D table applied afterwards, over the
/// fourth root of the light, where it is nearly straight.
constexpr int kLutSize = 65;
constexpr int kSteps = 4096;

struct Lut
{
    std::vector<std::array<float, 3>> cube; ///< 1.0 = the light that encodes to 1.0
    std::array<float, kSteps + 2> encode; ///< 0..255
    float black = 0.f;
    /// The gamut map clips (a kink no table follows well): it and the matrix after it are
    /// left out of the cube and done for every pixel.
    bool map = false;
    float m3[9];
    float luma[3];
};

std::shared_ptr<const Lut> lutFor(const cm::CstParams& params)
{
    static std::mutex mutex;
    static std::vector<std::pair<cm::CstParams, std::shared_ptr<const Lut>>> recent;
    static_assert(std::is_trivially_copyable_v<cm::CstParams>);
    const std::lock_guard lock(mutex);
    for (const auto& [key, lut] : recent) {
        if (std::memcmp(&key, &params, sizeof params) == 0)
            return lut;
    }
    auto lut = std::make_shared<Lut>();
    const auto inCurve = cm::Transfer(params.inTf);
    const auto outCurve = cm::Transfer(params.outTf);
    const float top = std::max(cm::decode(outCurve, 1.f), 1e-6f);
    // (Not for HLG output, whose inverse OOTF sits between the two.)
    cm::CstParams cube = params;
    lut->map = params.gmap == int(cm::GamutMap::Saturation)
        && !(params.invOotf && outCurve == cm::Transfer::Hlg);
    if (lut->map) {
        cube.gmap = int(cm::GamutMap::None);
        const float identity[9] {1, 0, 0, 0, 1, 0, 0, 0, 1};
        std::copy_n(identity, 9, cube.m3);
        std::copy_n(params.m3, 9, lut->m3);
        std::copy_n(params.lumaOut, 3, lut->luma);
    }
    for (int i = 0; i <= kSteps; ++i) {
        const float u = float(i) / kSteps;
        lut->encode[size_t(i)]
            = std::clamp(cm::encode(outCurve, u * u * u * u * top), 0.f, 1.f) * 255.f;
    }
    lut->encode[kSteps + 1] = lut->encode[kSteps];
    lut->black = std::clamp(cm::encode(outCurve, 0.f), 0.f, 1.f) * 255.f;
    std::array<float, kLutSize> decoded;
    for (int i = 0; i < kLutSize; ++i)
        decoded[size_t(i)] = cm::decode(inCurve, float(i) / (kLutSize - 1));
    lut->cube.resize(size_t(kLutSize) * kLutSize * kLutSize);
    size_t n = 0;
    for (int r = 0; r < kLutSize; ++r) {
        for (int g = 0; g < kLutSize; ++g) {
            for (int b = 0; b < kLutSize; ++b) {
                float lin[3] {decoded[size_t(r)], decoded[size_t(g)], decoded[size_t(b)]};
                float out[3];
                cm::cstLinear(cube, lin, out);
                lut->cube[n++] = {out[0] / top, out[1] / top, out[2] / top};
            }
        }
    }
    if (recent.size() >= 8)
        recent.erase(recent.begin());
    recent.emplace_back(params, lut);
    return lut;
}

/// Tetrahedral interpolation of @p lut at an 8-bit colour.
inline void lookUp(const Lut& lut, int r, int g, int b, int (&out)[3])
{
    // Position in 1/256 of a cell; the top value is the far end of the last cell.
    auto split = [](int v, int& cell, int& frac) {
        const int at = (v * (kLutSize - 1) * 256 + 127) / 255;
        cell = std::min(at >> 8, kLutSize - 2);
        frac = at - (cell << 8);
    };
    int ri, gi, bi, rf, gf, bf;
    split(r, ri, rf);
    split(g, gi, gf);
    split(b, bi, bf);
    constexpr int kR = kLutSize * kLutSize, kG = kLutSize, kB = 1;
    const int base = ri * kR + gi * kG + bi;
    // From the cell's low corner to its high one, along the axes by falling fraction.
    int f1 = rf, f2 = gf, f3 = bf, s1 = kR, s2 = kG, s3 = kB;
    if (f1 < f2) {
        std::swap(f1, f2);
        std::swap(s1, s2);
    }
    if (f2 < f3) {
        std::swap(f2, f3);
        std::swap(s2, s3);
    }
    if (f1 < f2) {
        std::swap(f1, f2);
        std::swap(s1, s2);
    }
    const auto& v0 = lut.cube[size_t(base)];
    const auto& v1 = lut.cube[size_t(base + s1)];
    const auto& v2 = lut.cube[size_t(base + s1 + s2)];
    const auto& v3 = lut.cube[size_t(base + s1 + s2 + s3)];
    const float w0 = float(256 - f1), w1 = float(f1 - f2), w2 = float(f2 - f3), w3 = float(f3);
    float t[3];
    for (size_t c = 0; c < 3; ++c)
        t[c] = (w0 * v0[c] + w1 * v1[c] + w2 * v2[c] + w3 * v3[c]) * (1.f / 256.f);
    if (lut.map) {
        const float lo = std::min({t[0], t[1], t[2]});
        if (lo < 0.f) { // desaturate towards the luma until nothing is negative
            const float y
                = std::max(lut.luma[0] * t[0] + lut.luma[1] * t[1] + lut.luma[2] * t[2], 0.f);
            const float s = y / (y - lo);
            for (float& v : t)
                v = y + s * (v - y);
        }
        const float u[3] {t[0], t[1], t[2]};
        for (int row = 0; row < 3; ++row) {
            t[row] = lut.m3[row * 3] * u[0] + lut.m3[row * 3 + 1] * u[1]
                + lut.m3[row * 3 + 2] * u[2];
        }
    }
    for (size_t c = 0; c < 3; ++c) {
        const float light = t[c];
        float value = lut.black;
        if (light > 0.f) {
            const float u = std::sqrt(std::sqrt(std::min(light, 1.f))) * kSteps;
            const int i = int(u);
            value = lut.encode[size_t(i)]
                + (lut.encode[size_t(i) + 1] - lut.encode[size_t(i)]) * (u - float(i));
        }
        out[c] = int(value + 0.5f);
    }
}

} // namespace

void applyColorTransform(const cm::CstParams& params, QImage& image)
{
    if (image.isNull())
        return;
    if (image.format() != QImage::Format_ARGB32_Premultiplied)
        image.convertTo(QImage::Format_ARGB32_Premultiplied);
    const std::shared_ptr<const Lut> lut = lutFor(params);
    const auto rows = [&lut, width = image.width()](int from, int to, uchar* bits,
                          qsizetype stride) {
        for (int y = from; y < to; ++y) {
            auto* line = reinterpret_cast<QRgb*>(bits + y * stride);
            for (int x = 0; x < width; ++x) {
                const QRgb px = line[x];
                const int a = qAlpha(px);
                if (a == 0)
                    continue;
                int out[3];
                if (a == 255) {
                    lookUp(*lut, qRed(px), qGreen(px), qBlue(px), out);
                    line[x] = qRgb(out[0], out[1], out[2]);
                } else {
                    const auto straight
                        = [a](int v) { return std::min(255, (v * 255 + a / 2) / a); };
                    lookUp(*lut, straight(qRed(px)), straight(qGreen(px)), straight(qBlue(px)),
                        out);
                    line[x] = qRgba((out[0] * a + 127) / 255, (out[1] * a + 127) / 255,
                        (out[2] * a + 127) / 255, a);
                }
            }
        }
    };
    // Large pictures in bands on several cores.
    uchar* bits = image.bits();
    const qsizetype stride = image.bytesPerLine();
    const int threads = image.height() >= 360
        ? std::clamp(int(std::thread::hardware_concurrency()) / 2, 1, 4)
        : 1;
    std::vector<std::thread> workers;
    const int band = image.height() / threads;
    for (int i = 1; i < threads; ++i) {
        workers.emplace_back(
            rows, i * band, i == threads - 1 ? image.height() : (i + 1) * band, bits, stride);
    }
    rows(0, threads == 1 ? image.height() : band, bits, stride);
    for (std::thread& w : workers)
        w.join();
}

cm::SourceTag sourceTag(HdrMapping mapping)
{
    switch (mapping) {
    case HdrMapping::Pq:
        return cm::SourceTag::Pq;
    case HdrMapping::Hlg:
        return cm::SourceTag::Hlg;
    case HdrMapping::WideGamut:
        return cm::SourceTag::WideGamut;
    case HdrMapping::CameraRaw:
        return cm::SourceTag::CameraRaw;
    case HdrMapping::None:
        break;
    }
    return cm::SourceTag::Sdr;
}

} // namespace kk::media
