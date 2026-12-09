// SPDX-License-Identifier: GPL-3.0-or-later
#include "render/LumaWipe.h"

#include "media/ImageLoader.h"

#include <QStringList>

#include <algorithm>
#include <cmath>
#include <numbers>

namespace kk::render::luma {

namespace {

/// A hash of two integers to 0..1 (the same picture every time).
float hash2(int x, int y)
{
    uint32_t h = uint32_t(x) * 374761393u + uint32_t(y) * 668265263u;
    h = (h ^ (h >> 13)) * 1274126177u;
    h ^= h >> 16;
    return float(h & 0xFFFFFF) / float(0xFFFFFF);
}

QImage makeImage(float (*luma)(float u, float v, int x, int y))
{
    QImage image(kPatternWidth, kPatternHeight, QImage::Format_Grayscale8);
    for (int y = 0; y < kPatternHeight; ++y) {
        uchar* row = image.scanLine(y);
        for (int x = 0; x < kPatternWidth; ++x) {
            const float u = (float(x) + 0.5f) / kPatternWidth;
            const float v = (float(y) + 0.5f) / kPatternHeight;
            row[x] = uchar(std::lround(std::clamp(luma(u, v, x, y), 0.f, 1.f) * 255.f));
        }
    }
    return image;
}

float radial(float u, float v, int, int)
{
    // Distance from the centre in picture fractions, 1 at the corners (so the picture covers all).
    return std::hypot(u - 0.5f, v - 0.5f) / std::hypot(0.5f, 0.5f);
}

float clock(float u, float v, int, int)
{
    // The angle from straight up, clockwise, as a share of a full turn.
    float a = std::atan2(u - 0.5f, -(v - 0.5f)); // 0 at the top, positive to the right
    if (a < 0)
        a += 2.f * std::numbers::pi_v<float>;
    return a / (2.f * std::numbers::pi_v<float>);
}

float diamond(float u, float v, int, int)
{
    return std::abs(u - 0.5f) + std::abs(v - 0.5f); // 1 at the corners
}

float bars(float u, float, int, int)
{
    return std::fmod(u * 8.f, 1.f); // eight bars, each filling from the left
}

float noise(float, float, int x, int y)
{
    // Blocks of 8 x 8 pixels, each with its own random luma.
    return hash2(x / 8, y / 8);
}

} // namespace

QStringList patternIds()
{
    return {QStringLiteral("radial"), QStringLiteral("clock"), QStringLiteral("diamond"),
        QStringLiteral("bars"), QStringLiteral("noise"), QLatin1String(kImagePattern)};
}

QImage pattern(const QString& id)
{
    if (id == QLatin1String("radial"))
        return makeImage(&radial);
    if (id == QLatin1String("clock"))
        return makeImage(&clock);
    if (id == QLatin1String("diamond"))
        return makeImage(&diamond);
    if (id == QLatin1String("bars"))
        return makeImage(&bars);
    if (id == QLatin1String("noise"))
        return makeImage(&noise);
    return {};
}

QImage maskFor(const QString& patternId, const QString& imagePath)
{
    if (patternId == QLatin1String(kImagePattern) && !imagePath.isEmpty()) {
        const media::LoadedImage loaded = media::ImageLoader::loadCached(imagePath);
        if (!loaded.image.isNull()) {
            QImage gray = loaded.image.convertToFormat(QImage::Format_ARGB32).convertToFormat(QImage::Format_Grayscale8);
            if (gray.width() > 1024)
                gray = gray.scaledToWidth(1024, Qt::SmoothTransformation);
            return gray;
        }
    }
    if (patternId != QLatin1String(kImagePattern)) {
        if (const QImage built = pattern(patternId); !built.isNull())
            return built;
    }
    return pattern(QStringLiteral("radial"));
}

float mixAt(float luma, float progress, float softness, bool invert)
{
    if (invert)
        luma = 1.f - luma;
    if (progress <= 0.f)
        return 0.f;
    if (progress >= 1.f)
        return 1.f;
    const float p = progress * (1.f + softness);
    if (softness <= 1e-6f)
        return p >= luma ? 1.f : 0.f;
    const float t = std::clamp((p - luma) / softness, 0.f, 1.f);
    return t * t * (3.f - 2.f * t); // smoothstep(luma, luma + softness, p)
}

} // namespace kk::render::luma
