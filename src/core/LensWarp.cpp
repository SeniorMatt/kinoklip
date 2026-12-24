// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/LensWarp.h"

#include "core/EffectInstance.h"
#include "core/ParamKeys.h"
#include "core/VideoEffectKeys.h"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace kk::lens {

namespace {

const double kDiagonal35 = std::hypot(36.0, 24.0);
/// Strength of the manual slider: at 1 the corners move by a quarter of the half diagonal.
constexpr double kManualStrength = 0.25;
constexpr double kInvalid = 100.0; ///< a factor that lands far outside the picture

/// The radial functions of one frame, radii in lensfun units (1 = one focal length).
struct Model
{
    Projection projection = Projection::Rectilinear;
    bool convert = false; ///< fisheye <-> rectilinear
    DistModel dist = DistModel::None;
    std::array<double, 3> k {};
    std::array<double, 6> tca {1, 1, 0, 0, 0, 0};
    std::array<double, 3> vig {};
    double distortion = 0, chroma = 0, vignetting = 0, manual = 0;
    double unit = 1; ///< lensfun units per half diagonal
    bool add = false;

    double distorted(double r) const
    {
        switch (dist) {
        case DistModel::Poly3: return r * (1 + k[0] * r * r);
        case DistModel::Poly5: return r * (1 + k[0] * r * r + k[1] * r * r * r * r);
        case DistModel::PtLens: return r * (1 + k[0] * r * r * r + k[1] * r * r + k[2] * r);
        case DistModel::None: break;
        }
        return r;
    }
    /// distorted() at the chosen strength, with the manual slider.
    double bent(double r) const
    {
        const double v = r + distortion * (distorted(r) - r);
        const double q = v / unit;
        return v * (1 - kManualStrength * manual * q * q);
    }
    double channel(double r, int c) const
    {
        if (c == 1)
            return r;
        const int i = c == 0 ? 0 : 1;
        return r + chroma * (r * (tca[4 + i] * r * r + tca[2 + i] * r + tca[i]) - r);
    }
    /// Radius in the lens's projection of a rectilinear radius.
    double project(double r) const
    {
        const double theta = std::atan(r);
        switch (projection) {
        case Projection::Equidistant: return theta;
        case Projection::Equisolid: return 2 * std::sin(theta / 2);
        case Projection::Stereographic: return 2 * std::tan(theta / 2);
        case Projection::Orthographic: return std::sin(theta);
        default: return r;
        }
    }
    double unproject(double r) const
    {
        double theta = r;
        switch (projection) {
        case Projection::Equidistant: break;
        case Projection::Equisolid: theta = r < 2 ? 2 * std::asin(r / 2) : 4; break;
        case Projection::Stereographic: theta = 2 * std::atan(r / 2); break;
        case Projection::Orthographic: theta = r < 1 ? std::asin(r) : 4; break;
        default: return r;
        }
        return theta < std::numbers::pi / 2 - 0.01 ? std::tan(theta) : -1;
    }
    /// x with f(x) = y (Newton from y; -1 if there is none).
    template<typename F>
    static double solve(F f, double y)
    {
        double x = y;
        for (int i = 0; i < 40; ++i) {
            const double e = f(x) - y;
            if (std::abs(e) < 1e-10)
                return x;
            const double slope = (f(x + 1e-6) - f(x - 1e-6)) / 2e-6;
            if (!(slope > 1e-6))
                return -1;
            x = std::max(0.0, x - e / slope);
        }
        return std::abs(f(x) - y) < 1e-6 ? x : -1;
    }

    /// Source radius (in half diagonals) and gain of output radius @p q for channel @p c.
    double map(double q, int c, double* gain) const
    {
        double n = q * unit, source = 0, photographed = 0;
        if (!add) {
            if (convert)
                n = project(n);
            photographed = bent(n);
            source = channel(photographed, c);
        } else {
            photographed = n;
            const double green = c == 1 ? n : solve([&](double x) { return channel(x, c); }, n);
            source = green < 0 ? -1 : solve([&](double x) { return bent(x); }, green);
            if (convert && source >= 0)
                source = unproject(source);
        }
        if (gain) {
            const double r2 = photographed * photographed;
            const double f = std::max(0.05, 1 + r2 * (vig[0] + r2 * (vig[1] + r2 * vig[2])));
            *gain = std::pow(f, (add ? 1.0 : -1.0) * vignetting / 2.2);
        }
        return source < 0 ? -1 : source / unit;
    }
};

Model makeModel(const Settings& s)
{
    Model m;
    m.manual = s.manual;
    m.add = s.addDistortion;
    if (!s.lens)
        return m;
    const Lens& lens = *s.lens;
    const double crop = s.camera ? s.camera->crop : lens.smallestCrop();
    const double focal = s.focal > 0 ? s.focal : lens.minFocal;
    const double aperture = s.aperture > 0 ? s.aperture : lens.widestAperture();
    const double distance = s.distance > 0 ? s.distance : 1000;

    Distortion d;
    const CalibrationSet* set = nullptr;
    double realFocal = focal;
    const bool hasDistortion = interpolate(lens, crop, focal, &d, &set);
    if (hasDistortion && d.realFocal > 0)
        realFocal = d.realFocal;
    if (!(realFocal > 0))
        return m;
    // Hugin's unit (half the shorter side of the calibration sensor) per focal length.
    auto hugin = [&](const CalibrationSet& c) {
        return realFocal / (kDiagonal35 / c.crop / std::hypot(c.aspect, 1.0) / 2.0);
    };
    if (hasDistortion && s.distortion != 0 && d.k != std::array<double, 3> {}) {
        const double h = hugin(*set);
        m.distortion = s.distortion;
        m.dist = d.model;
        switch (d.model) {
        case DistModel::Poly3: {
            const double one = 1 - d.k[0];
            m.k = {d.k[0] * h * h / (one * one * one), 0, 0};
            break;
        }
        case DistModel::Poly5: m.k = {d.k[0] * h * h, d.k[1] * h * h * h * h, 0}; break;
        case DistModel::PtLens: {
            const double one = 1 - d.k[0] - d.k[1] - d.k[2];
            m.k = {d.k[0] * h * h * h / std::pow(one, 4), d.k[1] * h * h / std::pow(one, 3),
                d.k[2] * h / (one * one)};
            break;
        }
        case DistModel::None: break;
        }
    }
    Tca t;
    if (s.chroma != 0 && interpolate(lens, crop, focal, &t, &set)) {
        const double h = hugin(*set);
        m.chroma = s.chroma;
        m.tca = {t.k[0], t.k[1], t.k[2] * h, t.k[3] * h, t.k[4] * h * h, t.k[5] * h * h};
    }
    Vignetting v;
    if (s.vignetting != 0 && interpolate(lens, crop, focal, aperture, distance, &v, &set)) {
        const double h = realFocal / (kDiagonal35 / set->crop / 2.0); // half the diagonal
        m.vignetting = s.vignetting;
        m.vig = {v.k[0] * h * h, v.k[1] * std::pow(h, 4), v.k[2] * std::pow(h, 6)};
    }
    const bool fisheye
        = lens.projection != Projection::Rectilinear && lens.projection != Projection::Other;
    m.projection = lens.projection;
    m.convert = s.rectilinear && fisheye;
    // The picture's diagonal is the camera sensor's diagonal.
    m.unit = kDiagonal35 / crop / 2.0 / realFocal;
    return m;
}

} // namespace

Settings manualSettings(const ParamSet& transform, int64_t localFrame)
{
    Settings s;
    s.manual = std::clamp(transform.value(keys::LensDistortion, localFrame, 0.0), -1.0, 1.0);
    return s;
}

Settings settingsFrom(const ParamSet& p, int64_t f, const Database& db)
{
    namespace k = fxkeys;
    Settings s;
    s.camera = db.camera(p.statics.value(k::LensCamera).toString());
    s.lens = db.lens(p.statics.value(k::LensModel).toString());
    s.focal = p.value(k::LensFocal, f, 0);
    s.aperture = p.value(k::LensAperture, f, 0);
    s.distance = p.value(k::FocusDistance, f, 0);
    s.distortion = p.value(k::DistortionStrength, f, 100) / 100;
    s.vignetting = p.value(k::VignettingStrength, f, 100) / 100;
    s.chroma = p.value(k::ChromaStrength, f, 100) / 100;
    s.addDistortion = p.statics.value(k::LensDirection).toString() == fxchoice::LensAdd;
    s.rectilinear = p.statics.value(k::Rectilinear, true).toBool();
    s.autoScale = p.statics.value(k::AutoScale, true).toBool();
    s.scale = std::max(0.01, p.value(k::Zoom, f, 100) / 100);
    return s;
}

namespace {

bool moves(const Model& m)
{
    return m.dist != DistModel::None || m.chroma != 0 || m.convert || m.manual != 0;
}

bool neutral(const Settings& s, const Model& m)
{
    return !moves(m) && m.vignetting == 0 && !(s.lens && s.scale != 1);
}

} // namespace

bool isNeutral(const Settings& s)
{
    return neutral(s, makeModel(s));
}

Warp makeWarp(const Settings& s, QSizeF size)
{
    Warp w;
    const Model m = makeModel(s);
    w.halfDiagonal = std::max(1.0, 0.5 * std::hypot(size.width(), size.height()));
    w.identity = neutral(s, m);
    if (w.identity || size.isEmpty())
        return w;
    if (s.lens) {
        const double half = 0.5 * std::min(size.width(), size.height());
        w.centreX = s.lens->centreX * half;
        w.centreY = s.lens->centreY * half;
    }
    const double hw = size.width() / 2, hh = size.height() / 2;

    // Auto scale: the smallest zoom at which every point of the border reads inside.
    if (s.autoScale && moves(m)) {
        auto inside = [&](double z) {
            constexpr int kSteps = 32;
            for (int i = 0; i <= kSteps; ++i) {
                const double t = -1 + 2.0 * i / kSteps;
                const QPointF border[] = {{t * hw, -hh}, {t * hw, hh}, {-hw, t * hh}, {hw, t * hh}};
                for (const QPointF& b : border) {
                    const double x = b.x() - w.centreX, y = b.y() - w.centreY;
                    const double q = std::hypot(x, y) / w.halfDiagonal;
                    if (q <= 0)
                        continue;
                    for (int c = 0; c < 3; ++c) {
                        const double r = m.map(q / z, c, nullptr);
                        if (r < 0)
                            return false;
                        const double factor = r / q;
                        if (factor <= 0 // the polynomial folded over
                            || std::abs(w.centreX + x * factor) > hw + 1e-6
                            || std::abs(w.centreY + y * factor) > hh + 1e-6)
                            return false;
                    }
                }
            }
            return true;
        };
        // Walk from 1 to the first zoom on the other side, then halve: far outside its
        // calibrated radius a polynomial may come back inside, which must not count.
        double lo = 1, hi = 1;
        if (inside(1)) {
            while (lo > 0.2 && inside(lo)) {
                hi = lo;
                lo /= 1.05;
            }
        } else {
            while (hi < 5 && !inside(hi)) {
                lo = hi;
                hi *= 1.05;
            }
        }
        for (int i = 0; i < 20; ++i) {
            const double mid = 0.5 * (lo + hi);
            (inside(mid) ? hi : lo) = mid;
        }
        w.zoom = hi;
    }
    w.zoom *= s.scale;

    w.maxRadius = (std::hypot(hw + std::abs(w.centreX), hh + std::abs(w.centreY))) / w.halfDiagonal;
    w.table.resize(size_t(kTableSize) * 4);
    for (int i = 0; i < kTableSize; ++i) {
        const double q = std::max(1e-6, w.maxRadius * i / (kTableSize - 1));
        double gain = 1;
        for (int c = 0; c < 3; ++c) {
            const double r = m.map(q / w.zoom, c, c == 1 ? &gain : nullptr);
            w.table[size_t(i) * 4 + size_t(c)] = float(r < 0 ? kInvalid : r / q);
        }
        w.table[size_t(i) * 4 + 3] = float(gain);
    }
    return w;
}

namespace {

double entry(const Warp& w, const QPointF& p, int column)
{
    const double q = std::hypot(p.x() - w.centreX, p.y() - w.centreY) / w.halfDiagonal;
    const double t = std::clamp(q / w.maxRadius, 0.0, 1.0) * (kTableSize - 1);
    const int i = std::min(int(t), kTableSize - 2);
    const double a = w.table[size_t(i) * 4 + size_t(column)];
    const double b = w.table[size_t(i + 1) * 4 + size_t(column)];
    return a + (b - a) * (t - i);
}

} // namespace

QPointF Warp::source(const QPointF& p, int channel) const
{
    if (table.empty())
        return p;
    const QPointF centre(centreX, centreY);
    return centre + (p - centre) * entry(*this, p, channel);
}

double Warp::gain(const QPointF& p) const
{
    return table.empty() ? 1.0 : entry(*this, p, 3);
}

void warpImage(const Warp& warp, QImage& picture, const QRectF& pictureRect, QSizeF content)
{
    if (warp.identity || warp.table.empty() || picture.isNull() || pictureRect.isEmpty())
        return;
    const QImage src = picture.convertToFormat(QImage::Format_ARGB32_Premultiplied);
    QImage out(src.size(), QImage::Format_ARGB32_Premultiplied);
    const int width = src.width(), height = src.height();
    const double sx = pictureRect.width() / width, sy = pictureRect.height() / height;
    const double hw = content.width() / 2, hh = content.height() / 2;
    // One channel (byte 0 = blue ... 3 = alpha) at a content position, bilinear.
    auto sample = [&](const QPointF& at, int shift, double* alpha) {
        *alpha = 0;
        if (std::abs(at.x()) > hw + 0.5 * sx || std::abs(at.y()) > hh + 0.5 * sy)
            return 0.0;
        const double x = std::clamp((at.x() - pictureRect.left()) / sx - 0.5, 0.0, double(width - 1));
        const double y = std::clamp((at.y() - pictureRect.top()) / sy - 0.5, 0.0, double(height - 1));
        const int x0 = int(x), y0 = int(y);
        const int x1 = std::min(x0 + 1, width - 1), y1 = std::min(y0 + 1, height - 1);
        const double fx = x - x0, fy = y - y0;
        const auto* a = reinterpret_cast<const QRgb*>(src.constScanLine(y0));
        const auto* b = reinterpret_cast<const QRgb*>(src.constScanLine(y1));
        auto mix = [&](int s) {
            const double top = (a[x0] >> s & 0xff) * (1 - fx) + (a[x1] >> s & 0xff) * fx;
            const double bottom = (b[x0] >> s & 0xff) * (1 - fx) + (b[x1] >> s & 0xff) * fx;
            return top * (1 - fy) + bottom * fy;
        };
        *alpha = mix(24);
        return mix(shift);
    };
    for (int j = 0; j < height; ++j) {
        auto* line = reinterpret_cast<QRgb*>(out.scanLine(j));
        for (int i = 0; i < width; ++i) {
            const QPointF p(pictureRect.left() + (i + 0.5) * sx, pictureRect.top() + (j + 0.5) * sy);
            const double gain = warp.gain(p);
            double value[3], alpha[3];
            for (int c = 0; c < 3; ++c)
                value[c] = sample(warp.source(p, c), 16 - 8 * c, &alpha[c]);
            const double a = std::max({alpha[0], alpha[1], alpha[2]});
            int rgb[3];
            for (int c = 0; c < 3; ++c) {
                double v = value[c] * gain;
                if (gain > 1)
                    v = std::max(value[c], std::min(v, alpha[c]));
                rgb[c] = std::clamp(int(std::lround(v)), 0, 255);
            }
            line[i] = qRgba(rgb[0], rgb[1], rgb[2], int(std::lround(a)));
        }
    }
    picture = out;
}

} // namespace kk::lens
