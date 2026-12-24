// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/FilmLooks.h"

#include <QCoreApplication>
#include <QFileInfo>

#include <algorithm>
#include <array>
#include <cmath>

namespace kk::filmlooks {

namespace {

using V = std::array<float, 3>;

struct Look
{
    const char* id;
    const char* name;
    std::array<float, 9> dye; ///< crosstalk in linear light, rows sum to 1 (greys stay grey)
    V contrast; ///< strength of the S curve (0: straight)
    V pivot; ///< where the curve is steepest
    V gamma; ///< under 1 lifts the midtones
    V black; ///< print black
    V white; ///< print white
    float saturation;
    V shadow; ///< added to the dark tones
    V high; ///< added to the bright tones
    float bleach; ///< share of the silver left in the print (contrast, muted colour)
    V mono; ///< black and white sensitivity (all 0: colour)
};

constexpr std::array<float, 9> kNone {1, 0, 0, 0, 1, 0, 0, 0, 1};
constexpr V kNo {0, 0, 0};

const Look kLooks[] = {
    // Colour negative film printed to paper: gentle contrast, open shadows.
    {"warm-portrait", QT_TRANSLATE_NOOP("kk::FilmLooks", "Warm Portrait Negative"),
        {0.94f, 0.05f, 0.01f, 0.03f, 0.94f, 0.03f, 0.02f, 0.08f, 0.90f}, {3.2f, 3.2f, 3.0f},
        {0.46f, 0.48f, 0.50f}, {0.94f, 0.97f, 1.0f}, {0.025f, 0.022f, 0.025f},
        {0.99f, 0.975f, 0.95f}, 0.95f, {0.0f, 0.004f, 0.008f}, {0.012f, 0.004f, -0.012f}, 0, kNo},
    {"soft-pastel", QT_TRANSLATE_NOOP("kk::FilmLooks", "Soft Pastel Negative"),
        {0.90f, 0.08f, 0.02f, 0.04f, 0.90f, 0.06f, 0.03f, 0.09f, 0.88f}, {2.0f, 2.0f, 2.0f},
        {0.45f, 0.45f, 0.45f}, {0.88f, 0.87f, 0.88f}, {0.055f, 0.06f, 0.065f},
        {0.975f, 0.975f, 0.97f}, 0.82f, {-0.006f, 0.008f, 0.012f}, {0.012f, 0.002f, -0.004f}, 0,
        kNo},
    {"golden-consumer", QT_TRANSLATE_NOOP("kk::FilmLooks", "Golden Consumer Negative"),
        {1.04f, -0.01f, -0.03f, 0.03f, 0.95f, 0.02f, 0.01f, 0.10f, 0.89f}, {4.0f, 3.8f, 3.6f},
        {0.46f, 0.48f, 0.53f}, {0.95f, 0.98f, 1.05f}, {0.028f, 0.022f, 0.012f},
        {0.995f, 0.975f, 0.91f}, 1.10f, {0.004f, 0.004f, -0.008f}, {0.022f, 0.012f, -0.030f}, 0,
        kNo},
    {"cool-daylight", QT_TRANSLATE_NOOP("kk::FilmLooks", "Cool Daylight Negative"),
        {0.95f, 0.03f, 0.02f, 0.02f, 0.93f, 0.05f, 0.02f, 0.04f, 0.94f}, {3.6f, 3.6f, 3.4f},
        {0.51f, 0.48f, 0.47f}, {1.03f, 0.98f, 0.95f}, {0.020f, 0.028f, 0.034f},
        {0.965f, 0.98f, 0.99f}, 0.96f, {-0.010f, 0.006f, 0.012f}, {-0.006f, 0.006f, 0.0f}, 0, kNo},
    // Slide film: strong curve, clean black, rich colour.
    {"vivid-slide", QT_TRANSLATE_NOOP("kk::FilmLooks", "Vivid Slide"),
        {1.16f, -0.12f, -0.04f, -0.06f, 1.14f, -0.08f, -0.02f, -0.14f, 1.16f}, {5.2f, 5.2f, 5.2f},
        {0.49f, 0.49f, 0.49f}, {1.02f, 1.02f, 1.02f}, kNo, {1, 1, 1}, 1.14f, kNo, kNo, 0, kNo},
    {"landscape-slide", QT_TRANSLATE_NOOP("kk::FilmLooks", "Saturated Landscape Slide"),
        {1.10f, -0.08f, -0.02f, -0.08f, 1.16f, -0.08f, -0.03f, -0.13f, 1.16f}, {4.8f, 4.6f, 4.8f},
        {0.48f, 0.49f, 0.50f}, {1.0f, 0.99f, 1.02f}, kNo, {1.0f, 0.99f, 1.0f}, 1.16f,
        {0.004f, -0.004f, 0.012f}, {0.008f, -0.002f, 0.0f}, 0, kNo},
    {"soft-slide", QT_TRANSLATE_NOOP("kk::FilmLooks", "Soft Slide"),
        {1.06f, -0.05f, -0.01f, -0.02f, 1.05f, -0.03f, -0.01f, -0.06f, 1.07f}, {3.8f, 3.8f, 3.8f},
        {0.47f, 0.47f, 0.47f}, {0.95f, 0.95f, 0.96f}, {0.010f, 0.010f, 0.012f}, {0.99f, 0.99f, 0.99f},
        1.04f, kNo, {0.006f, 0.002f, -0.004f}, 0, kNo},
    {"cool-slide", QT_TRANSLATE_NOOP("kk::FilmLooks", "Cool Slide"),
        {1.08f, -0.06f, -0.02f, -0.03f, 1.07f, -0.04f, -0.01f, -0.08f, 1.09f}, {4.6f, 4.4f, 4.2f},
        {0.53f, 0.49f, 0.45f}, {1.04f, 1.0f, 0.95f}, {0.0f, 0.004f, 0.014f}, {0.975f, 0.99f, 1.0f},
        1.02f, {-0.008f, 0.0f, 0.016f}, {-0.008f, 0.0f, 0.008f}, 0, kNo},
    // Motion picture negative and print.
    {"warm-print", QT_TRANSLATE_NOOP("kk::FilmLooks", "Warm Cinema Print"),
        {1.06f, -0.04f, -0.02f, -0.02f, 1.03f, -0.01f, 0.0f, -0.05f, 1.05f}, {4.6f, 4.5f, 4.3f},
        {0.47f, 0.48f, 0.50f}, {0.98f, 1.0f, 1.04f}, {0.014f, 0.012f, 0.016f}, {0.99f, 0.97f, 0.92f},
        1.0f, {-0.008f, 0.004f, 0.012f}, {0.020f, 0.008f, -0.022f}, 0, kNo},
    {"teal-amber", QT_TRANSLATE_NOOP("kk::FilmLooks", "Teal and Amber Print"),
        {1.10f, -0.07f, -0.03f, -0.02f, 0.98f, 0.04f, -0.02f, 0.12f, 0.90f}, {4.4f, 4.3f, 4.1f},
        {0.48f, 0.48f, 0.49f}, {1.0f, 1.0f, 1.0f}, {0.008f, 0.016f, 0.024f}, {0.99f, 0.975f, 0.945f},
        1.02f, {-0.040f, 0.010f, 0.034f}, {0.040f, 0.008f, -0.040f}, 0, kNo},
    {"tungsten-night", QT_TRANSLATE_NOOP("kk::FilmLooks", "Tungsten Night"),
        {0.93f, 0.05f, 0.02f, 0.02f, 0.94f, 0.04f, 0.0f, 0.03f, 0.97f}, {3.6f, 3.6f, 3.4f},
        {0.50f, 0.47f, 0.43f}, {1.06f, 0.98f, 0.90f}, {0.014f, 0.022f, 0.045f},
        {0.96f, 0.975f, 1.0f}, 0.96f, {-0.012f, 0.004f, 0.026f}, {0.006f, -0.004f, 0.004f}, 0, kNo},
    // Laboratory treatments.
    {"bleach-bypass", QT_TRANSLATE_NOOP("kk::FilmLooks", "Bleach Bypass"), kNone, {2.6f, 2.6f, 2.6f}, {0.49f, 0.49f, 0.49f},
        {1, 1, 1}, {0.012f, 0.012f, 0.014f}, {0.985f, 0.985f, 0.975f}, 0.72f, kNo, kNo, 0.55f, kNo},
    {"cross-processed", QT_TRANSLATE_NOOP("kk::FilmLooks", "Cross Processed"),
        {1.08f, -0.08f, 0.0f, -0.04f, 1.08f, -0.04f, 0.0f, -0.06f, 1.06f}, {6.0f, 4.8f, 1.6f},
        {0.52f, 0.46f, 0.50f}, {1.04f, 0.93f, 1.0f}, {0.0f, 0.012f, 0.085f}, {1.0f, 0.995f, 0.90f},
        1.08f, {-0.006f, 0.010f, 0.0f}, {0.010f, 0.016f, -0.020f}, 0, kNo},
    {"faded-archive", QT_TRANSLATE_NOOP("kk::FilmLooks", "Faded Archive"),
        {0.86f, 0.11f, 0.03f, 0.06f, 0.88f, 0.06f, 0.04f, 0.14f, 0.82f}, {2.6f, 2.4f, 2.0f},
        {0.47f, 0.48f, 0.50f}, {0.94f, 0.97f, 1.02f}, {0.115f, 0.085f, 0.095f},
        {0.95f, 0.915f, 0.83f}, 0.70f, {0.012f, -0.004f, 0.0f}, {0.010f, 0.006f, -0.020f}, 0, kNo},
    // Black and white.
    {"classic-mono", QT_TRANSLATE_NOOP("kk::FilmLooks", "Classic Black and White"), kNone, {3.8f, 3.8f, 3.8f},
        {0.48f, 0.48f, 0.48f}, {0.98f, 0.98f, 0.98f}, {0.012f, 0.012f, 0.012f},
        {0.98f, 0.98f, 0.98f}, 1, kNo, kNo, 0, {0.28f, 0.58f, 0.14f}},
    {"contrast-mono", QT_TRANSLATE_NOOP("kk::FilmLooks", "High Contrast Black and White"), kNone, {6.4f, 6.4f, 6.4f},
        {0.49f, 0.49f, 0.49f}, {1, 1, 1}, kNo, {1, 1, 1}, 1, kNo, kNo, 0, {0.45f, 0.48f, 0.07f}},
    {"soft-mono", QT_TRANSLATE_NOOP("kk::FilmLooks", "Soft Black and White"), kNone, {2.0f, 2.0f, 2.0f},
        {0.46f, 0.46f, 0.46f}, {0.92f, 0.92f, 0.92f}, {0.045f, 0.043f, 0.040f},
        {0.965f, 0.96f, 0.945f}, 1, kNo, kNo, 0, {0.30f, 0.52f, 0.18f}},
};

constexpr const char* kPrefix = ":/filmlooks/";
constexpr const char* kSuffix = ".cube";

const Look* find(const QString& id)
{
    for (const Look& l : kLooks) {
        if (id == QLatin1String(l.id))
            return &l;
    }
    return nullptr;
}

float clamp01(float v)
{
    return std::clamp(v, 0.0f, 1.0f);
}
float toLinear(float v)
{
    return v <= 0.04045f ? v / 12.92f : std::pow((v + 0.055f) / 1.055f, 2.4f);
}
float toEncoded(float v)
{
    v = clamp01(v);
    return v <= 0.0031308f ? v * 12.92f : 1.055f * std::pow(v, 1.0f / 2.4f) - 0.055f;
}
float luma(const V& c)
{
    return 0.2126f * c[0] + 0.7152f * c[1] + 0.0722f * c[2];
}
/// A logistic S curve through (0, 0) and (1, 1), steepest at @p pivot.
float sCurve(float x, float strength, float pivot)
{
    if (strength < 0.01f)
        return x;
    const auto l = [](float v) { return 1.0f / (1.0f + std::exp(-v)); };
    const float lo = l(-strength * pivot), hi = l(strength * (1.0f - pivot));
    return (l(strength * (x - pivot)) - lo) / (hi - lo);
}

V develop(const Look& k, const V& in)
{
    const V lin {toLinear(in[0]), toLinear(in[1]), toLinear(in[2])};
    V v;
    const float weight = k.mono[0] + k.mono[1] + k.mono[2];
    if (weight > 0) {
        const float grey = toEncoded(
            (k.mono[0] * lin[0] + k.mono[1] * lin[1] + k.mono[2] * lin[2]) / weight);
        v = {grey, grey, grey};
    } else {
        for (int c = 0; c < 3; ++c)
            v[c] = toEncoded(
                k.dye[3 * c] * lin[0] + k.dye[3 * c + 1] * lin[1] + k.dye[3 * c + 2] * lin[2]);
    }
    for (int c = 0; c < 3; ++c)
        v[c] = sCurve(std::pow(v[c], k.gamma[c]), k.contrast[c], k.pivot[c]);
    if (k.bleach > 0) {
        const float y = clamp01(luma(v));
        for (float& x : v) {
            const float overlay
                = y < 0.5f ? 2.0f * x * y : 1.0f - 2.0f * (1.0f - x) * (1.0f - y);
            x += (overlay - x) * k.bleach;
        }
    }
    const float y = clamp01(luma(v));
    const float dark = (1.0f - y) * (1.0f - y), bright = y * y;
    for (int c = 0; c < 3; ++c) {
        float x = weight > 0 ? v[c] : y + (v[c] - y) * k.saturation;
        x = clamp01(x + k.shadow[c] * dark + k.high[c] * bright);
        v[c] = k.black[c] + (k.white[c] - k.black[c]) * x;
    }
    return v;
}

} // namespace

QStringList ids()
{
    QStringList list;
    for (const Look& l : kLooks)
        list.append(QString::fromLatin1(l.id));
    return list;
}

QString name(const QString& id)
{
    const Look* l = find(id);
    return l ? QCoreApplication::translate("kk::FilmLooks", l->name) : QString();
}

QString path(const QString& id)
{
    return QLatin1String(kPrefix) + id + QLatin1String(kSuffix);
}

bool isLookPath(const QString& path)
{
    return path.startsWith(QLatin1String(kPrefix));
}

QString idOfPath(const QString& path)
{
    if (!isLookPath(path) || !path.endsWith(QLatin1String(kSuffix)))
        return {};
    const QString id = path.mid(int(qstrlen(kPrefix)),
        path.size() - int(qstrlen(kPrefix)) - int(qstrlen(kSuffix)));
    return find(id) ? id : QString();
}

QString lutName(const QString& path)
{
    const QString id = idOfPath(path);
    return id.isEmpty() ? QFileInfo(path).fileName() : name(id);
}

QVector<float> table(const QString& id)
{
    const Look* l = find(id);
    if (!l)
        return {};
    QVector<float> data;
    data.reserve(kSize * kSize * kSize * 3);
    constexpr float step = 1.0f / (kSize - 1);
    for (int b = 0; b < kSize; ++b) {
        for (int g = 0; g < kSize; ++g) {
            for (int r = 0; r < kSize; ++r) {
                const V out = develop(*l, {r * step, g * step, b * step});
                data << out[0] << out[1] << out[2];
            }
        }
    }
    return data;
}

} // namespace kk::filmlooks
