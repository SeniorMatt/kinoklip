// SPDX-License-Identifier: GPL-3.0-or-later
#include "render/ReferenceMatch.h"

#include <algorithm>
#include <array>
#include <cmath>

namespace kk::refmatch {

using colormatch::Rgb;

namespace {

/// How far the lightness curve may stretch or flatten.
constexpr float kMinSlope = 0.4f, kMaxSlope = 2.5f;
/// The same for the colours.
constexpr float kMinStretch = 0.5f, kMaxStretch = 1.8f;
/// Largest shift of the average colour (Oklab a, b).
constexpr float kMaxShift = 0.12f;
constexpr int kCurve = 512;

float toLinear(float v)
{
    return v <= 0.04045f ? v / 12.92f : std::pow((v + 0.055f) / 1.055f, 2.4f);
}
float toEncoded(float v)
{
    v = std::clamp(v, 0.0f, 1.0f);
    return v <= 0.0031308f ? v * 12.92f : 1.055f * std::pow(v, 1.0f / 2.4f) - 0.055f;
}

Rgb fromOklab(const Rgb& c)
{
    float l = c[0] + 0.3963377774f * c[1] + 0.2158037573f * c[2];
    float m = c[0] - 0.1055613458f * c[1] - 0.0638541728f * c[2];
    float s = c[0] - 0.0894841775f * c[1] - 1.2914855480f * c[2];
    l = l * l * l;
    m = m * m * m;
    s = s * s * s;
    return {toEncoded(4.0767416621f * l - 3.3077115913f * m + 0.2309699292f * s),
        toEncoded(-1.2684380046f * l + 2.6097574011f * m - 0.3413193965f * s),
        toEncoded(-0.0041960863f * l - 0.7034186147f * m + 1.7076147010f * s)};
}

/// Symmetric 2x2 matrix [a b; b c].
struct Sym
{
    float a = 0, b = 0, c = 0;
};

/// f(M) through the eigenvalues of symmetric @p m.
template <typename F>
Sym eigenMap(const Sym& m, F f)
{
    const float mean = 0.5f * (m.a + m.c);
    const float half = 0.5f * (m.a - m.c);
    const float r = std::hypot(half, m.b);
    const float hi = f(mean + r), lo = f(mean - r);
    if (r < 1e-12f)
        return {hi, 0, hi};
    const float k = 0.5f * (hi - lo) / r, avg = 0.5f * (hi + lo);
    return {avg + k * half, k * m.b, avg - k * half};
}

/// s m s for symmetric matrices (the result is symmetric).
Sym sandwich(const Sym& s, const Sym& m)
{
    const float p = s.a * m.a + s.b * m.b, q = s.a * m.b + s.b * m.c;
    const float r = s.b * m.a + s.c * m.b, t = s.b * m.b + s.c * m.c;
    return {p * s.a + q * s.b, p * s.b + q * s.c, r * s.b + t * s.c};
}

struct Cloud
{
    std::vector<float> l; ///< sorted
    float a = 0, b = 0; ///< mean
    Sym cov;
};

Cloud measure(const std::vector<Rgb>& samples)
{
    std::vector<Rgb> lab;
    lab.reserve(samples.size());
    for (const Rgb& s : samples)
        lab.push_back(oklab(s));
    Cloud c;
    c.l.reserve(lab.size());
    double a = 0, b = 0;
    for (const Rgb& s : lab) {
        c.l.push_back(s[0]);
        a += s[1];
        b += s[2];
    }
    std::sort(c.l.begin(), c.l.end());
    const double n = double(lab.size());
    c.a = float(a / n);
    c.b = float(b / n);
    double aa = 0, ab = 0, bb = 0;
    for (const Rgb& s : lab) {
        const double da = s[1] - c.a, db = s[2] - c.b;
        aa += da * da;
        ab += da * db;
        bb += db * db;
    }
    // A floor keeps a nearly grey picture from being blown up into colour.
    constexpr float kFloor = 2e-4f;
    c.cov = {float(aa / n) + kFloor, float(ab / n), float(bb / n) + kFloor};
    return c;
}

/// The lightness curve over 0..1 (kCurve + 1 entries).
std::array<float, kCurve + 1> lightnessCurve(const Cloud& from, const Cloud& to)
{
    constexpr int kKnots = 17, kMid = kKnots / 2;
    const auto quantile = [](const std::vector<float>& v, float p) {
        return v[size_t(std::lround(p * float(v.size() - 1)))];
    };
    std::array<float, kKnots> x {}, y {}, q {};
    for (int i = 0; i < kKnots; ++i) {
        const float p = std::clamp(float(i) / (kKnots - 1), 0.01f, 0.99f);
        x[size_t(i)] = quantile(from.l, p);
        q[size_t(i)] = quantile(to.l, p);
    }
    y[kMid] = q[kMid];
    const auto next = [&](int i, int previous) {
        const float dx = x[size_t(i)] - x[size_t(previous)];
        const float dy = q[size_t(i)] - y[size_t(previous)];
        const float lo = std::min(kMinSlope * dx, kMaxSlope * dx);
        const float hi = std::max(kMinSlope * dx, kMaxSlope * dx);
        y[size_t(i)] = y[size_t(previous)] + std::clamp(dy, lo, hi);
    };
    for (int i = kMid + 1; i < kKnots; ++i)
        next(i, i - 1);
    for (int i = kMid - 1; i >= 0; --i)
        next(i, i + 1);
    // Outside the picture's range: towards black to black and white to white.
    const float low = x[0] > 1e-3f ? std::clamp(y[0] / x[0], kMinSlope, kMaxSlope) : 1.0f;
    const float top = x[kKnots - 1] < 0.999f
        ? std::clamp((1.0f - y[kKnots - 1]) / (1.0f - x[kKnots - 1]), kMinSlope, kMaxSlope)
        : 1.0f;
    std::array<float, kCurve + 1> raw {};
    for (int s = 0; s <= kCurve; ++s) {
        const float v = float(s) / kCurve;
        float out;
        if (v <= x[0]) {
            out = y[0] + (v - x[0]) * low;
        } else if (v >= x[kKnots - 1]) {
            out = y[kKnots - 1] + (v - x[kKnots - 1]) * top;
        } else {
            size_t i = 1;
            while (x[i] < v)
                ++i;
            const float w = x[i] - x[i - 1];
            out = w > 1e-6f ? y[i - 1] + (y[i] - y[i - 1]) * (v - x[i - 1]) / w : y[i];
        }
        raw[size_t(s)] = out;
    }
    // Rounds the corners (a moving average of a monotone curve stays monotone).
    constexpr int kRadius = 24;
    std::array<float, kCurve + 1> smooth {};
    for (int s = 0; s <= kCurve; ++s) {
        const int r = std::min({kRadius, s, kCurve - s});
        float sum = 0;
        for (int i = s - r; i <= s + r; ++i)
            sum += raw[size_t(i)];
        smooth[size_t(s)] = sum / float(2 * r + 1);
    }
    return smooth;
}

float smoothstep(float a, float b, float v)
{
    const float t = std::clamp((v - a) / (b - a), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

} // namespace

Rgb oklab(const Rgb& rgb)
{
    const float r = toLinear(rgb[0]), g = toLinear(rgb[1]), b = toLinear(rgb[2]);
    const float l = std::cbrt(0.4122214708f * r + 0.5363325363f * g + 0.0514459929f * b);
    const float m = std::cbrt(0.2119034982f * r + 0.6806995451f * g + 0.1073969566f * b);
    const float s = std::cbrt(0.0883024619f * r + 0.2817188376f * g + 0.6299787005f * b);
    return {0.2104542553f * l + 0.7936177850f * m - 0.0040720468f * s,
        1.9779984951f * l - 2.4285922050f * m + 0.4505937099f * s,
        0.0259040371f * l + 0.7827717662f * m - 0.8086757660f * s};
}

QVector<float> build(const std::vector<Rgb>& source, const std::vector<Rgb>& reference)
{
    if (source.size() < kMinSamples || reference.size() < kMinSamples)
        return {};
    const Cloud from = measure(source), to = measure(reference);
    const auto curve = lightnessCurve(from, to);
    // T = A^-1/2 (A^1/2 B A^1/2)^1/2 A^-1/2 for source covariance A and reference covariance B.
    const Sym half = eigenMap(from.cov, [](float v) { return std::sqrt(std::max(v, 0.0f)); });
    const Sym inverse
        = eigenMap(from.cov, [](float v) { return 1.0f / std::sqrt(std::max(v, 1e-6f)); });
    const Sym middle = eigenMap(
        sandwich(half, to.cov), [](float v) { return std::sqrt(std::max(v, 0.0f)); });
    const Sym t = eigenMap(sandwich(inverse, middle),
        [](float v) { return std::clamp(v, kMinStretch, kMaxStretch); });
    const float shiftA = std::clamp(to.a - from.a, -kMaxShift, kMaxShift);
    const float shiftB = std::clamp(to.b - from.b, -kMaxShift, kMaxShift);

    QVector<float> table;
    table.reserve(kSize * kSize * kSize * 3);
    constexpr float step = 1.0f / (kSize - 1);
    for (int bi = 0; bi < kSize; ++bi) {
        for (int gi = 0; gi < kSize; ++gi) {
            for (int ri = 0; ri < kSize; ++ri) {
                const Rgb lab = oklab({ri * step, gi * step, bi * step});
                const float at = std::clamp(lab[0], 0.0f, 1.0f) * kCurve;
                const int i = std::min(int(at), kCurve - 1);
                const float light
                    = curve[size_t(i)] + (curve[size_t(i + 1)] - curve[size_t(i)]) * (at - float(i));
                const float da = lab[1] - from.a, db = lab[2] - from.b;
                const float a = from.a + shiftA + t.a * da + t.b * db;
                const float b = from.b + shiftB + t.b * da + t.c * db;
                // Black and white stay neutral: the tint fades out at both ends.
                const float w = smoothstep(0.0f, 0.18f, lab[0])
                    * (1.0f - smoothstep(0.90f, 1.0f, lab[0]));
                const Rgb out
                    = fromOklab({light, lab[1] + (a - lab[1]) * w, lab[2] + (b - lab[2]) * w});
                table << out[0] << out[1] << out[2];
            }
        }
    }
    return table;
}

QByteArray toCube(const QVector<float>& table, double strength, const QString& title)
{
    const float s = float(std::clamp(strength, 0.0, 1.0));
    QString safe = title;
    safe.replace(QLatin1Char('"'), QLatin1Char('\'')).replace(QLatin1Char('\n'), QLatin1Char(' '));
    QByteArray text = "TITLE \"" + safe.toUtf8() + "\"\nLUT_3D_SIZE " + QByteArray::number(kSize)
        + '\n';
    constexpr float step = 1.0f / (kSize - 1);
    for (qsizetype i = 0; i + 2 < table.size(); i += 3) {
        const int cell = int(i / 3);
        const int rgb[3] = {cell % kSize, cell / kSize % kSize, cell / kSize / kSize};
        for (int c = 0; c < 3; ++c) {
            const float in = float(rgb[c]) * step;
            text += QByteArray::number(double(in + (table[i + c] - in) * s), 'f', 6);
            text += c < 2 ? ' ' : '\n';
        }
    }
    return text;
}

} // namespace kk::refmatch
