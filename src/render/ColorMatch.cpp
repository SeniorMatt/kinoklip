// SPDX-License-Identifier: GPL-3.0-or-later
#include "render/ColorMatch.h"

#include <algorithm>
#include <cmath>

namespace kk::colormatch {

namespace {

constexpr float kBlack = 0.025f; ///< at or below: clipped black (and black bars)
constexpr float kWhite = 0.98f; ///< at or above: clipped white
constexpr float kCastLimit = 1.33f; ///< largest white balance ratio per channel
constexpr float kExposureLimit = 0.3f; ///< largest move of a luma percentile
constexpr float kSatLow = 0.75f;
constexpr float kSatHigh = 1.3f;

float brightest(const QRgb p) { return std::max({qRed(p), qGreen(p), qBlue(p)}) / 255.0f; }

float chromaOf(const Rgb& c)
{
    return std::max({c[0], c[1], c[2]}) - std::min({c[0], c[1], c[2]});
}

float percentile(std::vector<float>& v, double fraction)
{
    const size_t k = std::min(v.size() - 1, size_t(fraction * double(v.size())));
    std::nth_element(v.begin(), v.begin() + std::ptrdiff_t(k), v.end());
    return v[k];
}

/// Solves the 3 x 3 system a x = b (Gaussian elimination with pivoting).
bool solve3(double a[3][3], double b[3], double x[3])
{
    for (int c = 0; c < 3; ++c) {
        int pivot = c;
        for (int r = c + 1; r < 3; ++r)
            if (std::fabs(a[r][c]) > std::fabs(a[pivot][c]))
                pivot = r;
        if (std::fabs(a[pivot][c]) < 1e-12)
            return false;
        std::swap(a[c], a[pivot]);
        std::swap(b[c], b[pivot]);
        for (int r = c + 1; r < 3; ++r) {
            const double f = a[r][c] / a[c][c];
            for (int k = c; k < 3; ++k)
                a[r][k] -= f * a[c][k];
            b[r] -= f * b[c];
        }
    }
    for (int r = 2; r >= 0; --r) {
        double s = b[r];
        for (int k = r + 1; k < 3; ++k)
            s -= a[r][k] * x[k];
        x[r] = s / a[r][r];
    }
    return true;
}

/// Fits lift, gamma and gain of one channel so that x[i] maps to y[i] (Levenberg-Marquardt,
/// pulled towards neutral so three points do not push the wheels far).
void fitChannel(const float x[3], const float y[3], float& lift, float& gamma, float& gain)
{
    const double low[3] = {-0.15, -0.35, 0.65};
    const double high[3] = {0.15, 0.35, 1.55};
    const double neutral[3] = {0, 0, 1};
    const double pull[3] = {0.03, 0.03, 0.01}; // square roots of the regularisation weights
    double p[3] = {0, 0, 1};
    const auto residuals = [&](const double q[3], double r[6]) {
        for (int i = 0; i < 3; ++i) {
            r[i] = double(grademath::liftGammaGain(x[i], float(q[0]), float(q[1]), float(q[2])))
                - y[i];
            r[3 + i] = pull[i] * (q[i] - neutral[i]);
        }
    };
    const auto cost = [](const double r[6]) {
        double s = 0;
        for (int i = 0; i < 6; ++i)
            s += r[i] * r[i];
        return s;
    };
    double lambda = 1e-3;
    double r[6];
    residuals(p, r);
    for (int step = 0; step < 40; ++step) {
        double j[6][3];
        for (int k = 0; k < 3; ++k) {
            double q[3] = {p[0], p[1], p[2]};
            q[k] += 1e-3;
            double rq[6];
            residuals(q, rq);
            for (int i = 0; i < 6; ++i)
                j[i][k] = (rq[i] - r[i]) / 1e-3;
        }
        double a[3][3] = {};
        double b[3] = {};
        for (int i = 0; i < 6; ++i)
            for (int k = 0; k < 3; ++k) {
                b[k] -= j[i][k] * r[i];
                for (int l = 0; l < 3; ++l)
                    a[k][l] += j[i][k] * j[i][l];
            }
        for (int k = 0; k < 3; ++k)
            a[k][k] += lambda;
        double d[3];
        if (!solve3(a, b, d))
            break;
        double q[3];
        for (int k = 0; k < 3; ++k)
            q[k] = std::clamp(p[k] + d[k], low[k], high[k]);
        double rq[6];
        residuals(q, rq);
        if (cost(rq) < cost(r)) {
            std::copy(q, q + 3, p);
            std::copy(rq, rq + 6, r);
            lambda *= 0.3;
        } else {
            lambda *= 8;
        }
    }
    lift = float(p[0]);
    gamma = float(p[1]);
    gain = float(p[2]);
}

/// How far apart two sets of statistics are (for "never worse than before").
double distance(const Stats& a, const Stats& b)
{
    double d = std::fabs(a.shadow - b.shadow) + std::fabs(a.mid - b.mid)
        + std::fabs(a.high - b.high) + 0.5 * std::fabs(a.chroma - b.chroma);
    const double conf = std::min(a.neutralShare, b.neutralShare) > 0.05f ? 1.0 : 0.0;
    for (int c = 0; c < 3; ++c)
        d += conf * std::fabs(a.cast[size_t(c)] - b.cast[size_t(c)]);
    return d;
}

} // namespace

void addFrame(const QImage& frame, std::vector<Rgb>& samples)
{
    if (frame.isNull())
        return;
    const QImage img = frame.convertToFormat(QImage::Format_RGB32);
    const auto darkRow = [&](int y, int x0, int x1) {
        const auto* line = reinterpret_cast<const QRgb*>(img.constScanLine(y));
        for (int x = x0; x < x1; ++x)
            if (brightest(line[x]) > 0.05f)
                return false;
        return true;
    };
    const auto darkColumn = [&](int x, int y0, int y1) {
        for (int y = y0; y < y1; ++y)
            if (brightest(reinterpret_cast<const QRgb*>(img.constScanLine(y))[x]) > 0.05f)
                return false;
        return true;
    };
    // Letterbox and pillarbox bars.
    int top = 0, bottom = img.height(), left = 0, right = img.width();
    while (top < bottom && darkRow(top, 0, img.width()))
        ++top;
    while (bottom > top && darkRow(bottom - 1, 0, img.width()))
        --bottom;
    while (left < right && darkColumn(left, top, bottom))
        ++left;
    while (right > left && darkColumn(right - 1, top, bottom))
        --right;
    const double area = double(bottom - top) * double(right - left);
    if (area <= 0)
        return;
    const int step = std::max(1, int(std::ceil(std::sqrt(area / kSamplesPerFrame))));
    for (int y = top + step / 2; y < bottom; y += step) {
        const auto* line = reinterpret_cast<const QRgb*>(img.constScanLine(y));
        for (int x = left + step / 2; x < right; x += step) {
            const Rgb c {qRed(line[x]) / 255.0f, qGreen(line[x]) / 255.0f, qBlue(line[x]) / 255.0f};
            const float mx = std::max({c[0], c[1], c[2]});
            const float mn = std::min({c[0], c[1], c[2]});
            if (mx <= kBlack || mx >= kWhite)
                continue;
            if (mx - mn > 0.2f && (mx - mn) / mx > 0.8f)
                continue; // neon signs, saturated spots
            samples.push_back(c);
        }
    }
}

Stats measure(const std::vector<Rgb>& samples)
{
    Stats s;
    s.count = samples.size();
    if (samples.empty())
        return s;
    std::vector<float> y;
    y.reserve(samples.size());
    double chroma = 0;
    for (const Rgb& c : samples) {
        y.push_back(grademath::luma(c.data()));
        chroma += chromaOf(c);
    }
    s.chroma = float(chroma / double(samples.size()));
    s.shadow = percentile(y, 0.10);
    s.mid = percentile(y, 0.50);
    s.high = percentile(y, 0.90);
    // Mean shift towards the grey-ish cluster: a cast moves it away from 1, 1, 1, colourful
    // subjects do not vote.
    double centre[3] = {0, 0, 0};
    double share = 0;
    for (const double sigma : {0.3, 0.25, 0.2, 0.16, 0.13, 0.11, 0.1, 0.1}) {
        double sum[3] = {0, 0, 0};
        double weights = 0;
        for (const Rgb& c : samples) {
            const float l = grademath::luma(c.data());
            if (l < 0.06f)
                continue;
            double d2 = 0;
            double u[3];
            for (int k = 0; k < 3; ++k) {
                u[k] = double(c[size_t(k)]) / l - 1.0;
                d2 += (u[k] - centre[k]) * (u[k] - centre[k]);
            }
            const double w = std::exp(-d2 / (2 * sigma * sigma));
            weights += w;
            for (int k = 0; k < 3; ++k)
                sum[k] += w * u[k];
        }
        if (weights < 1e-6)
            break;
        for (int k = 0; k < 3; ++k)
            centre[k] = sum[k] / weights;
        share = weights / double(samples.size());
    }
    s.neutralShare = float(share);
    for (int k = 0; k < 3; ++k)
        s.cast[size_t(k)] = float(1.0 + centre[k]);
    return s;
}

void apply(const Correction& c, float rgb[3])
{
    for (int k = 0; k < 3; ++k)
        rgb[k] = grademath::liftGammaGain(
            rgb[k], c.lift[size_t(k)], c.gamma[size_t(k)], c.gain[size_t(k)]);
    const float y = grademath::luma(rgb);
    for (int k = 0; k < 3; ++k)
        rgb[k] = y + (rgb[k] - y) * c.saturation;
}

Correction solve(const std::vector<Rgb>& target, const std::vector<Rgb>& reference)
{
    Correction out;
    if (target.size() < 64 || reference.size() < 64)
        return out;
    const Stats t = measure(target);
    const Stats r = measure(reference);
    // White balance only as far as both pictures have something grey to judge it by.
    const auto confidence = [](const Stats& s) {
        return std::clamp((s.neutralShare - 0.03f) / 0.12f, 0.0f, 1.0f);
    };
    const float conf = std::min(confidence(t), confidence(r));
    const float tl[3] = {t.shadow, t.mid, t.high};
    float rl[3] = {r.shadow, r.mid, r.high};
    for (int i = 0; i < 3; ++i)
        rl[i] = tl[i] + std::clamp(rl[i] - tl[i], -kExposureLimit, kExposureLimit);
    for (int k = 0; k < 3; ++k) {
        const float ratio = std::pow(
            std::clamp(r.cast[size_t(k)] / std::max(0.05f, t.cast[size_t(k)]), 1.0f / kCastLimit,
                kCastLimit),
            conf);
        float x[3], y[3];
        for (int i = 0; i < 3; ++i) {
            x[i] = tl[i] * t.cast[size_t(k)];
            y[i] = rl[i] * t.cast[size_t(k)] * ratio;
        }
        fitChannel(x, y, out.lift[size_t(k)], out.gamma[size_t(k)], out.gain[size_t(k)]);
    }
    std::vector<Rgb> corrected = target;
    for (Rgb& c : corrected)
        apply(out, c.data());
    const float chroma = measure(corrected).chroma;
    if (chroma > 0.02f && r.chroma > 0.02f)
        out.saturation = std::clamp(r.chroma / chroma, kSatLow, kSatHigh);
    // Never worse than before by the measures compared.
    for (Rgb& c : corrected) {
        const float y = grademath::luma(c.data());
        for (float& v : c)
            v = y + (v - y) * out.saturation;
    }
    out.valid = distance(measure(corrected), r) < distance(t, r);
    return out;
}

void write(const Correction& c, GradeNode& node)
{
    using gradekeys::Wheel;
    for (int k = 0; k < 3; ++k) {
        node.params.setBase(gradekeys::wheelKey(Wheel::Lift, k), double(c.lift[size_t(k)]));
        node.params.setBase(gradekeys::wheelKey(Wheel::Gamma, k), double(c.gamma[size_t(k)]));
        node.params.setBase(gradekeys::wheelKey(Wheel::Gain, k), double(c.gain[size_t(k)]));
    }
    node.params.setBase(gradekeys::Saturation, double(c.saturation));
}

// ---- Colour chart ----

std::array<double, 3> referenceLab(int patch)
{
    static constexpr double lab[kPatches][3] = {{37.54, 14.37, 14.92}, {64.66, 19.27, 17.50},
        {49.32, -3.82, -22.54}, {43.46, -12.74, 22.72}, {54.94, 9.61, -24.79},
        {70.48, -32.26, -0.37}, {62.73, 35.83, 56.50}, {39.43, 10.75, -45.17},
        {50.57, 48.64, 16.67}, {30.10, 22.54, -20.87}, {71.77, -24.13, 58.19},
        {71.51, 18.24, 67.37}, {28.37, 15.42, -49.80}, {54.38, -39.72, 32.27},
        {42.43, 51.05, 28.62}, {81.80, 2.67, 80.41}, {50.63, 51.28, -14.12},
        {49.57, -29.71, -28.32}, {95.19, -1.03, 2.93}, {81.29, -0.57, 0.44},
        {66.89, -0.75, -0.06}, {50.76, -0.13, 0.14}, {35.63, -0.46, -0.48},
        {20.64, 0.07, -0.46}};
    patch = std::clamp(patch, 0, kPatches - 1);
    return {lab[patch][0], lab[patch][1], lab[patch][2]};
}

namespace {
constexpr double kD50[3] = {0.96422, 1.0, 0.82521};
// Linear sRGB (D65) <-> XYZ D50, Bradford adapted (B. Lindbloom's matrices).
constexpr double kXyzToRgb[9] = {3.1338561, -1.6168667, -0.4906146, -0.9787684, 1.9161415,
    0.0334540, 0.0719453, -0.2289914, 1.4052427};
constexpr double kRgbToXyz[9] = {0.4360747, 0.3850649, 0.1430804, 0.2225045, 0.7168786,
    0.0606169, 0.0139322, 0.0971045, 0.7141733};
} // namespace

Rgb referenceLinear(int patch)
{
    const auto lab = referenceLab(patch);
    const double fy = (lab[0] + 16.0) / 116.0;
    const double f[3] = {fy + lab[1] / 500.0, fy, fy - lab[2] / 200.0};
    double xyz[3];
    for (int i = 0; i < 3; ++i) {
        const double cube = f[i] * f[i] * f[i];
        xyz[i] = kD50[i] * (cube > 216.0 / 24389.0 ? cube : (116.0 * f[i] - 16.0) * 27.0 / 24389.0);
    }
    Rgb out;
    for (int r = 0; r < 3; ++r)
        out[size_t(r)] = float(kXyzToRgb[r * 3] * xyz[0] + kXyzToRgb[r * 3 + 1] * xyz[1]
            + kXyzToRgb[r * 3 + 2] * xyz[2]);
    return out;
}

std::array<double, 3> labOfLinear(const Rgb& rgb)
{
    double f[3];
    for (int r = 0; r < 3; ++r) {
        const double v = (kRgbToXyz[r * 3] * rgb[0] + kRgbToXyz[r * 3 + 1] * rgb[1]
                             + kRgbToXyz[r * 3 + 2] * rgb[2])
            / kD50[r];
        f[r] = v > 216.0 / 24389.0 ? std::cbrt(v) : (24389.0 / 27.0 * v + 16.0) / 116.0;
    }
    return {116.0 * f[1] - 16.0, 500.0 * (f[0] - f[1]), 200.0 * (f[1] - f[2])};
}

double deltaE(const std::array<double, 3>& a, const std::array<double, 3>& b)
{
    // Sharma, Wu and Dalal, "The CIEDE2000 Color-Difference Formula" (2005).
    constexpr double pi = 3.14159265358979323846;
    const auto rad = [](double d) { return d * pi / 180.0; };
    const double c1 = std::hypot(a[1], a[2]), c2 = std::hypot(b[1], b[2]);
    const double cm7 = std::pow((c1 + c2) / 2, 7);
    const double g = 0.5 * (1 - std::sqrt(cm7 / (cm7 + std::pow(25.0, 7))));
    const double a1 = (1 + g) * a[1], a2 = (1 + g) * b[1];
    const double cp1 = std::hypot(a1, a[2]), cp2 = std::hypot(a2, b[2]);
    const auto hue = [&](double x, double y) {
        if (x == 0 && y == 0)
            return 0.0;
        const double h = std::atan2(y, x) * 180.0 / pi;
        return h < 0 ? h + 360 : h;
    };
    const double h1 = hue(a1, a[2]), h2 = hue(a2, b[2]);
    const double dl = b[0] - a[0], dc = cp2 - cp1;
    double dh = 0, hm = h1 + h2;
    if (cp1 * cp2 != 0) {
        dh = h2 - h1;
        if (dh > 180)
            dh -= 360;
        else if (dh < -180)
            dh += 360;
        if (std::fabs(h1 - h2) <= 180)
            hm = (h1 + h2) / 2;
        else
            hm = (h1 + h2 + (h1 + h2 < 360 ? 360 : -360)) / 2;
    }
    const double dH = 2 * std::sqrt(cp1 * cp2) * std::sin(rad(dh / 2));
    const double lm = (a[0] + b[0]) / 2, cpm = (cp1 + cp2) / 2;
    const double t = 1 - 0.17 * std::cos(rad(hm - 30)) + 0.24 * std::cos(rad(2 * hm))
        + 0.32 * std::cos(rad(3 * hm + 6)) - 0.20 * std::cos(rad(4 * hm - 63));
    const double sl = 1 + 0.015 * (lm - 50) * (lm - 50) / std::sqrt(20 + (lm - 50) * (lm - 50));
    const double sc = 1 + 0.045 * cpm, sh = 1 + 0.015 * cpm * t;
    const double cpm7 = std::pow(cpm, 7);
    const double rt = -2 * std::sqrt(cpm7 / (cpm7 + std::pow(25.0, 7)))
        * std::sin(rad(60 * std::exp(-((hm - 275) / 25) * ((hm - 275) / 25))));
    return std::sqrt((dl / sl) * (dl / sl) + (dc / sc) * (dc / sc) + (dH / sh) * (dH / sh)
        + rt * (dc / sc) * (dH / sh));
}

QPointF gridPoint(const Quad& q, double u, double v)
{
    // The projective map of the unit square onto the quad (Heckbert 1989).
    const QPointF d1 = q[1] - q[2], d2 = q[3] - q[2], s = q[0] - q[1] + q[2] - q[3];
    double g = 0, h = 0;
    const double den = d1.x() * d2.y() - d2.x() * d1.y();
    if (std::fabs(den) > 1e-12) {
        g = (s.x() * d2.y() - d2.x() * s.y()) / den;
        h = (d1.x() * s.y() - s.x() * d1.y()) / den;
    }
    const QPointF a = q[1] - q[0] + g * q[1];
    const QPointF b = q[3] - q[0] + h * q[3];
    const double w = g * u + h * v + 1.0;
    return (a * u + b * v + q[0]) / (std::fabs(w) > 1e-9 ? w : 1.0);
}

std::array<Rgb, kPatches> samplePatches(const QImage& picture, const Quad& quad)
{
    std::array<Rgb, kPatches> out {};
    if (picture.isNull())
        return out;
    const QImage img = picture.convertToFormat(QImage::Format_RGB32);
    constexpr int n = 11;
    for (int p = 0; p < kPatches; ++p) {
        std::array<std::vector<float>, 3> values;
        for (int j = 0; j < n; ++j) {
            for (int i = 0; i < n; ++i) {
                // The middle 44 % of the cell: the frame between patches stays out.
                const double u = (p % kColumns + 0.28 + 0.44 * i / (n - 1)) / kColumns;
                const double v = (p / kColumns + 0.28 + 0.44 * j / (n - 1)) / kRows;
                const QPointF at = gridPoint(quad, u, v);
                const int x = std::clamp(int(at.x() * img.width()), 0, img.width() - 1);
                const int y = std::clamp(int(at.y() * img.height()), 0, img.height() - 1);
                const QRgb c = img.pixel(x, y);
                values[0].push_back(qRed(c) / 255.0f);
                values[1].push_back(qGreen(c) / 255.0f);
                values[2].push_back(qBlue(c) / 255.0f);
            }
        }
        for (int k = 0; k < 3; ++k) {
            auto& v = values[size_t(k)];
            std::sort(v.begin(), v.end());
            const size_t cut = v.size() / 5; // dust and glints
            double sum = 0;
            for (size_t i = cut; i < v.size() - cut; ++i)
                sum += v[i];
            out[size_t(p)][size_t(k)] = float(sum / double(v.size() - 2 * cut));
        }
    }
    return out;
}

ChartSolve solveChart(const std::array<Rgb, kPatches>& measured, grademath::ChartGamma source,
    grademath::ChartGamma target)
{
    using grademath::ChartGamma;
    ChartSolve s;
    if (source == ChartGamma::None)
        source = ChartGamma::Linear;
    if (target == ChartGamma::None)
        target = ChartGamma::Linear;
    double ata[3][3] = {};
    double atb[3][3] = {}; // one right-hand side per output channel
    double greyRef = 0, greySrc = 0;
    std::array<Rgb, kPatches> linear {};
    for (int p = 0; p < kPatches; ++p) {
        const Rgb& m = measured[size_t(p)];
        for (int k = 0; k < 3; ++k)
            linear[size_t(p)][size_t(k)] = grademath::chartDecode(source, m[size_t(k)]);
        const float mx = std::max({m[0], m[1], m[2]});
        if (mx >= 0.995f || mx <= 0.01f)
            continue; // clipped
        ++s.used;
        const Rgb ref = referenceLinear(p);
        const double y = grademath::luma(ref.data());
        // Relative errors count, so the dark patches matter as much as they are seen.
        const double w = 1.0 / ((y + 0.05) * (y + 0.05));
        for (int r = 0; r < 3; ++r) {
            for (int c = 0; c < 3; ++c)
                ata[r][c] += w * linear[size_t(p)][size_t(r)] * linear[size_t(p)][size_t(c)];
            for (int out = 0; out < 3; ++out)
                atb[out][r] += w * linear[size_t(p)][size_t(r)] * ref[size_t(out)];
        }
        if (p >= kPatches - kColumns) {
            greyRef += y;
            greySrc += grademath::luma(linear[size_t(p)].data());
        }
    }
    if (s.used < 8)
        return s;
    for (int out = 0; out < 3; ++out) {
        double a[3][3];
        double b[3];
        double x[3];
        std::copy(&ata[0][0], &ata[0][0] + 9, &a[0][0]);
        std::copy(atb[out], atb[out] + 3, b);
        if (!solve3(a, b, x))
            return s; // a flat picture: not a chart
        for (int c = 0; c < 3; ++c) {
            if (std::fabs(x[c]) > 8.0)
                return s;
            s.matrix[size_t(out * 3 + c)] = float(x[c]);
        }
    }
    s.exposure = greySrc > 1e-6 && greyRef > 1e-6 ? std::log2(greyRef / greySrc) : 0.0;
    for (int p = 0; p < kPatches; ++p) {
        const Rgb& l = linear[size_t(p)];
        Rgb shown, fixed;
        for (int r = 0; r < 3; ++r) {
            const float v = s.matrix[size_t(r * 3)] * l[0] + s.matrix[size_t(r * 3 + 1)] * l[1]
                + s.matrix[size_t(r * 3 + 2)] * l[2];
            s.after[size_t(p)][size_t(r)] = grademath::chartEncode(target, v);
            fixed[size_t(r)] = v;
            // "Before": the picture as it is, seen as the target.
            shown[size_t(r)] = grademath::chartDecode(target, measured[size_t(p)][size_t(r)]);
        }
        const auto ref = referenceLab(p);
        s.errorBefore[size_t(p)] = deltaE(labOfLinear(shown), ref);
        s.errorAfter[size_t(p)] = deltaE(labOfLinear(fixed), ref);
    }
    s.valid = true;
    return s;
}

void write(const ChartSolve& s, grademath::ChartGamma source, grademath::ChartGamma target,
    GradeNode& node)
{
    namespace gk = gradekeys;
    const QString* const keys[9] = {&gk::MixerRR, &gk::MixerRG, &gk::MixerRB, &gk::MixerGR,
        &gk::MixerGG, &gk::MixerGB, &gk::MixerBR, &gk::MixerBG, &gk::MixerBB};
    for (int i = 0; i < 9; ++i)
        node.params.setBase(*keys[i], double(s.matrix[size_t(i)]));
    node.params.setBase(gk::MixerSourceGamma, double(int(source)));
    node.params.setBase(gk::MixerTargetGamma, double(int(target)));
}

} // namespace kk::colormatch
