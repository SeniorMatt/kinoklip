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
/// a few integer operations per pixel instead of the curves, matrices and tone mapping.
constexpr int kLutSize = 65;
/// Output values in 1/256 steps.
using Lut = std::vector<std::array<uint16_t, 3>>;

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
    auto lut = std::make_shared<Lut>(size_t(kLutSize) * kLutSize * kLutSize);
    size_t n = 0;
    for (int r = 0; r < kLutSize; ++r) {
        for (int g = 0; g < kLutSize; ++g) {
            for (int b = 0; b < kLutSize; ++b) {
                const float in[3] {float(r) / (kLutSize - 1), float(g) / (kLutSize - 1),
                    float(b) / (kLutSize - 1)};
                float out[3];
                cm::cstApply(params, in, out);
                for (int c = 0; c < 3; ++c)
                    (*lut)[n][size_t(c)]
                        = uint16_t(std::clamp(out[c], 0.f, 1.f) * 255.f * 256.f + 0.5f);
                ++n;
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
    const auto& v0 = lut[size_t(base)];
    const auto& v1 = lut[size_t(base + s1)];
    const auto& v2 = lut[size_t(base + s1 + s2)];
    const auto& v3 = lut[size_t(base + s1 + s2 + s3)];
    for (size_t c = 0; c < 3; ++c) {
        out[c] = ((256 - f1) * v0[c] + (f1 - f2) * v1[c] + (f2 - f3) * v2[c] + f3 * v3[c] + 32768)
            >> 16;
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
    case HdrMapping::None:
        break;
    }
    return cm::SourceTag::Sdr;
}

} // namespace kk::media
