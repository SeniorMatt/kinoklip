// SPDX-License-Identifier: GPL-3.0-or-later
#include "matting/DepthMap.h"

#include "matting/MatteService.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <mutex>
#include <vector>

namespace kk::matting {

namespace {

constexpr int kReach = 2; ///< neighbours on each side that steady a frame

/// The last smoothed maps: a still viewer asks for the same frame again and again.
struct Smoothed
{
    std::array<std::shared_ptr<const QImage>, 2 * kReach + 1> from;
    double steadiness = 0.0;
    std::shared_ptr<const QImage> map;
};

double smoothStep(double lo, double hi, double v)
{
    const double t = std::clamp((v - lo) / std::max(1e-6, hi - lo), 0.0, 1.0);
    return t * t * (3.0 - 2.0 * t);
}

} // namespace

std::shared_ptr<const QImage> depthMap(const QString& mediaPath, double sourceSeconds, double fps,
    double steadiness, bool full, bool wait)
{
    auto& service = MatteService::instance();
    const MatteQuality quality = full ? MatteQuality::Full : MatteQuality::Preview;
    const double s = std::clamp(steadiness, 0.0, 1.0);
    Smoothed now;
    now.steadiness = s;
    if (s > 0.0 && fps > 0.0 && !isStillImagePath(mediaPath)) {
        // Farthest first: the service works on the newest request first.
        for (int d = kReach; d >= 1; --d) {
            for (int side : {-1, 1}) {
                const double at = sourceSeconds + side * d / fps;
                if (at >= 0.0)
                    now.from[size_t(kReach + side * d)]
                        = service.matte(mediaPath, at, quality, wait, MatteModel::Depth);
            }
        }
    }
    const auto own = service.matte(mediaPath, sourceSeconds, quality, wait, MatteModel::Depth);
    now.from[kReach] = own;
    if (!own || own->isNull())
        return {};
    int others = 0;
    for (int i = 0; i < 2 * kReach + 1; ++i) {
        auto& m = now.from[size_t(i)];
        if (i == kReach || !m)
            continue;
        if (m->size() != own->size() || m->isNull())
            m.reset();
        else
            ++others;
    }
    if (others == 0)
        return own;

    static std::mutex mutex;
    static std::vector<Smoothed> recent;
    std::lock_guard<std::mutex> guard(mutex);
    for (const Smoothed& r : recent) {
        if (r.steadiness == s && r.from == now.from)
            return r.map;
    }
    QImage out(own->size(), QImage::Format_Grayscale8);
    std::array<float, 2 * kReach + 1> weight {};
    float total = 0.f;
    for (int i = 0; i < 2 * kReach + 1; ++i) {
        if (!now.from[size_t(i)])
            continue;
        weight[size_t(i)] = float(std::pow(s, std::abs(i - kReach)));
        total += weight[size_t(i)];
    }
    for (int y = 0; y < out.height(); ++y) {
        uchar* line = out.scanLine(y);
        std::array<const uchar*, 2 * kReach + 1> src {};
        for (int i = 0; i < 2 * kReach + 1; ++i)
            src[size_t(i)] = now.from[size_t(i)] ? now.from[size_t(i)]->constScanLine(y) : nullptr;
        for (int x = 0; x < out.width(); ++x) {
            float sum = 0.f;
            for (size_t i = 0; i < src.size(); ++i)
                if (src[i])
                    sum += weight[i] * float(src[i][x]);
            line[x] = uchar(sum / total + 0.5f);
        }
    }
    now.map = std::make_shared<const QImage>(out);
    recent.push_back(now);
    if (recent.size() > 4)
        recent.erase(recent.begin());
    return now.map;
}

QImage depthRangeMask(
    const QImage& map, double nearPercent, double farPercent, double softness, bool invert)
{
    const double half = std::max(softness, 0.0) * 0.5;
    std::array<uchar, 256> table {};
    for (int v = 0; v < 256; ++v) {
        const double d = depthDistance(v);
        // A range that reaches an end of the scale has no soft edge there.
        const double a = nearPercent <= 0.0
            ? 1.0
            : smoothStep(nearPercent - half - 1e-3, nearPercent + half + 1e-3, d);
        const double b = farPercent >= 100.0
            ? 1.0
            : 1.0 - smoothStep(farPercent - half - 1e-3, farPercent + half + 1e-3, d);
        const double k = invert ? 1.0 - a * b : a * b;
        table[size_t(v)] = uchar(std::lround(k * 255.0));
    }
    QImage out(map.size(), QImage::Format_Grayscale8);
    for (int y = 0; y < out.height(); ++y) {
        const uchar* src = map.constScanLine(y);
        uchar* line = out.scanLine(y);
        for (int x = 0; x < out.width(); ++x)
            line[x] = table[src[x]];
    }
    return out;
}

QImage depthFromValues(const float* values, int width, int height)
{
    const size_t count = size_t(std::max(0, width)) * size_t(std::max(0, height));
    if (!values || count == 0)
        return {};
    std::vector<float> sorted(values, values + count);
    const size_t low = count / 200, high = count - 1 - count / 200;
    std::nth_element(sorted.begin(), sorted.begin() + std::ptrdiff_t(low), sorted.end());
    const float lo = sorted[low];
    std::nth_element(sorted.begin(), sorted.begin() + std::ptrdiff_t(high), sorted.end());
    const float hi = sorted[high];
    const float scale = hi > lo ? 255.f / (hi - lo) : 0.f;
    QImage out(width, height, QImage::Format_Grayscale8);
    for (int y = 0; y < height; ++y) {
        uchar* line = out.scanLine(y);
        const float* src = values + size_t(y) * size_t(width);
        for (int x = 0; x < width; ++x)
            line[x] = uchar(std::clamp((src[x] - lo) * scale, 0.f, 255.f) + 0.5f);
    }
    return out;
}

} // namespace kk::matting
