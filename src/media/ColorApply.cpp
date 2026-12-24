// SPDX-License-Identifier: GPL-3.0-or-later
// ColorApply — see ColorApply.h.
#include "media/ColorApply.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <thread>
#include <vector>

namespace kk::media {

void applyColorTransform(const cm::CstParams& params, QImage& image)
{
    if (image.isNull())
        return;
    if (image.format() != QImage::Format_ARGB32_Premultiplied)
        image.convertTo(QImage::Format_ARGB32_Premultiplied);
    // The curves as tables, so a 1080p frame costs no pow() per pixel. Input: the 256 values
    // an opaque picture can hold (exact). Output: over the fourth root of the light, where the
    // curves are nearly straight, up to the light that encodes to 1.0.
    constexpr int kSteps = 4096;
    const auto inCurve = cm::Transfer(params.inTf);
    const auto outCurve = cm::Transfer(params.outTf);
    std::array<float, 256> decode;
    for (int i = 0; i < 256; ++i)
        decode[size_t(i)] = cm::decode(inCurve, float(i) / 255.f);
    const float top = std::max(cm::decode(outCurve, 1.f), 1e-6f);
    std::array<float, kSteps + 2> encode;
    for (int i = 0; i <= kSteps; ++i) {
        const float u = float(i) / kSteps;
        encode[size_t(i)] = std::clamp(cm::encode(outCurve, u * u * u * u * top), 0.f, 1.f);
    }
    encode[kSteps + 1] = encode[kSteps];
    const float black = std::clamp(cm::encode(outCurve, 0.f), 0.f, 1.f);
    const float scale = 1.f / top;

    const auto rows = [&](int from, int to, uchar* bits, qsizetype stride) {
        for (int y = from; y < to; ++y) {
            auto* line = reinterpret_cast<QRgb*>(bits + y * stride);
            QRgb lastIn = 0, lastOut = 0; // flat areas and black bars repeat a value
            for (int x = 0; x < image.width(); ++x) {
                const QRgb px = line[x];
                const int a8 = qAlpha(px);
                if (a8 == 0)
                    continue;
                if (px != lastIn) {
                    const float alpha = a8 / 255.f;
                    const int rgb[3] {qRed(px), qGreen(px), qBlue(px)};
                    float lin[3], t[3];
                    for (int c = 0; c < 3; ++c)
                        lin[c] = decode[size_t(a8 == 255 ? rgb[c] : std::min(255, (rgb[c] * 255 + a8 / 2) / a8))];
                    cm::cstLinear(params, lin, t);
                    int out[3];
                    for (int c = 0; c < 3; ++c) {
                        float v = black;
                        if (t[c] > 0.f) {
                            const float u
                                = std::sqrt(std::sqrt(std::min(t[c] * scale, 1.f))) * kSteps;
                            const int i = int(u);
                            v = encode[size_t(i)] + (encode[size_t(i) + 1] - encode[size_t(i)]) * (u - float(i));
                        }
                        out[c] = int(v * alpha * 255.f + 0.5f);
                    }
                    lastIn = px;
                    lastOut = qRgba(out[0], out[1], out[2], a8);
                }
                line[x] = lastOut;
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
