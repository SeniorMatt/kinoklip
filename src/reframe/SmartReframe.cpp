// SPDX-License-Identifier: GPL-3.0-or-later
#include "reframe/SmartReframe.h"

#include "core/DynamicZoom.h"
#include "core/ParamKeys.h"

#include <QSize>

#include <algorithm>
#include <cmath>
#include <numbers>

namespace kk::reframe {

namespace {

/// Weighted second-difference smoothing: min sum (s - y)^2 + lambda sum (d2 s)^2, a symmetric
/// pentadiagonal system solved by LDL^T.
std::vector<double> smoothed(const std::vector<double>& y, double lambda)
{
    const int n = int(y.size());
    if (n < 3)
        return y;
    std::vector<double> d0(n, 1.0), d1(n, 0.0), d2(n, 0.0);
    for (int i = 0; i + 2 < n; ++i) {
        d0[i] += lambda;
        d0[i + 1] += 4 * lambda;
        d0[i + 2] += lambda;
        d1[i] += -2 * lambda;
        d1[i + 1] += -2 * lambda;
        d2[i] += lambda;
    }
    std::vector<double> D(n), L1(n, 0.0), L2(n, 0.0), x = y;
    for (int i = 0; i < n; ++i) {
        const double a = i >= 1 ? L1[i - 1] : 0.0;
        const double b = i >= 2 ? L2[i - 2] : 0.0;
        D[i] = d0[i] - (i >= 1 ? a * a * D[i - 1] : 0.0) - (i >= 2 ? b * b * D[i - 2] : 0.0);
        if (i + 1 < n)
            L1[i] = (d1[i] - (i >= 1 ? L2[i - 1] * D[i - 1] * L1[i - 1] : 0.0)) / D[i];
        if (i + 2 < n)
            L2[i] = d2[i] / D[i];
    }
    for (int i = 0; i < n; ++i)
        x[i] -= (i >= 1 ? L1[i - 1] * x[i - 1] : 0.0) + (i >= 2 ? L2[i - 2] * x[i - 2] : 0.0);
    for (int i = 0; i < n; ++i)
        x[i] /= D[i];
    for (int i = n - 1; i >= 0; --i)
        x[i] -= (i + 1 < n ? L1[i] * x[i + 1] : 0.0) + (i + 2 < n ? L2[i] * x[i + 2] : 0.0);
    return x;
}

std::vector<double> medianFiltered(const std::vector<double>& v, int radius)
{
    const int n = int(v.size());
    std::vector<double> out(v.size()), window;
    for (int i = 0; i < n; ++i) {
        const int r = std::min({radius, i, n - 1 - i});
        window.assign(v.begin() + (i - r), v.begin() + (i + r + 1));
        std::nth_element(window.begin(), window.begin() + r, window.end());
        out[i] = window[r];
    }
    return out;
}

/// The target of one axis with a dead zone of @p d: the camera only moves when the subject
/// leaves it (forwards and backwards, so it does not lag).
std::vector<double> deadZone(const std::vector<double>& x, double d)
{
    const auto [lo, hi] = std::minmax_element(x.begin(), x.end());
    if (*hi - *lo <= 2 * d)
        return std::vector<double>(x.size(), (*lo + *hi) / 2); // the camera stays still
    std::vector<double> fwd = x, back = x;
    double at = x.front();
    for (size_t i = 0; i < x.size(); ++i)
        fwd[i] = at = std::clamp(at, x[i] - d, x[i] + d);
    at = x.back();
    for (size_t i = x.size(); i-- > 0;)
        back[i] = at = std::clamp(at, x[i] - d, x[i] + d);
    for (size_t i = 0; i < x.size(); ++i)
        fwd[i] = (fwd[i] + back[i]) / 2;
    return fwd;
}

/// Monotone (Fritsch-Carlson style) slopes at the keys @p at of the curve @p v: a segment never
/// goes past its two keys, so keys inside the range keep the whole path inside it.
std::vector<double> slopes(const std::vector<double>& v, const std::vector<int>& at)
{
    std::vector<double> m(at.size(), 0.0);
    for (size_t k = 1; k + 1 < at.size(); ++k) {
        const double h0 = at[k] - at[k - 1];
        const double h1 = at[k + 1] - at[k];
        const double s0 = (v[at[k]] - v[at[k - 1]]) / h0;
        const double s1 = (v[at[k + 1]] - v[at[k]]) / h1;
        if (s0 * s1 <= 0)
            continue;
        const double w0 = 2 * h1 + h0;
        const double w1 = h1 + 2 * h0;
        m[k] = (w0 + w1) / (w0 / s0 + w1 / s1);
    }
    return m;
}

double hermite(double a, double b, double ma, double mb, double h, double t)
{
    const double t2 = t * t, t3 = t2 * t;
    return (2 * t3 - 3 * t2 + 1) * a + (t3 - 2 * t2 + t) * h * ma + (-2 * t3 + 3 * t2) * b
        + (t3 - t2) * h * mb;
}

/// Picks keys of the two curves of one shot until they are within @p tolerance.
std::vector<int> pickKeys(
    const std::vector<double>& x, const std::vector<double>& y, double tolerance, int spacing)
{
    const int n = int(x.size());
    std::vector<int> at {0};
    if (n > 1)
        at.push_back(n - 1);
    while (n > 2) {
        const auto mx = slopes(x, at);
        const auto my = slopes(y, at);
        int worst = -1;
        double error = tolerance;
        for (size_t k = 0; k + 1 < at.size(); ++k) {
            const double h = at[k + 1] - at[k];
            for (int i = at[k] + spacing; i <= at[k + 1] - spacing; ++i) {
                const double t = (i - at[k]) / h;
                const double e = std::max(
                    std::abs(hermite(x[at[k]], x[at[k + 1]], mx[k], mx[k + 1], h, t) - x[i]),
                    std::abs(hermite(y[at[k]], y[at[k + 1]], my[k], my[k + 1], h, t) - y[i]));
                if (e > error) {
                    error = e;
                    worst = i;
                }
            }
        }
        if (worst < 0)
            break;
        at.insert(std::upper_bound(at.begin(), at.end(), worst), worst);
    }
    return at;
}

} // namespace

double fillZoom(const Geometry& g)
{
    const double a = g.rotation * std::numbers::pi / 180.0;
    const double c = std::abs(std::cos(a)), s = std::abs(std::sin(a));
    const double needW = g.frame.width() * c + g.frame.height() * s;
    const double needH = g.frame.width() * s + g.frame.height() * c;
    const double w = std::max(1.0, g.visible.width());
    const double h = std::max(1.0, g.visible.height() * std::max(1e-6, g.ratioY));
    return std::max(needW / w, needH / h);
}

QRectF centreRange(const Geometry& g, double zoomX)
{
    const double a = g.rotation * std::numbers::pi / 180.0;
    const double c = std::abs(std::cos(a)), s = std::abs(std::sin(a));
    const double ex = (g.frame.width() * c + g.frame.height() * s) / 2;
    const double ey = (g.frame.width() * s + g.frame.height() * c) / 2;
    const double sx = g.signX * zoomX, sy = g.signY * zoomX * g.ratioY;
    double x0 = std::min(sx * g.visible.left(), sx * g.visible.right()) + ex;
    double x1 = std::max(sx * g.visible.left(), sx * g.visible.right()) - ex;
    double y0 = std::min(sy * g.visible.top(), sy * g.visible.bottom()) + ey;
    double y1 = std::max(sy * g.visible.top(), sy * g.visible.bottom()) - ey;
    if (x1 < x0)
        x0 = x1 = (x0 + x1) / 2;
    if (y1 < y0)
        y0 = y1 = (y0 + y1) / 2;
    return QRectF(x0, y0, x1 - x0, y1 - y0);
}

QPointF positionFor(const Geometry& g, double zoomX, QPointF q)
{
    const double a = g.rotation * std::numbers::pi / 180.0;
    const double c = std::cos(a), s = std::sin(a);
    const double vx = g.signX * zoomX * g.anchor.x() - q.x();
    const double vy = g.signY * zoomX * g.ratioY * g.anchor.y() - q.y();
    return QPointF(c * vx - s * vy - g.anchor.x(), s * vx + c * vy - g.anchor.y());
}

std::vector<PathKey> planPath(const std::vector<QPointF>& target, const std::vector<QRectF>& range,
    const std::vector<int64_t>& cuts, QSizeF window, double fps, double calm)
{
    std::vector<PathKey> keys;
    const int total = int(std::min(target.size(), range.size()));
    calm = std::clamp(calm, 0.0, 1.0);
    fps = fps > 0 ? fps : 25.0;
    std::vector<int> starts {0};
    for (const int64_t c : cuts) {
        if (c > starts.back() && c < total)
            starts.push_back(int(c));
    }
    starts.push_back(total);
    for (size_t shot = 0; shot + 1 < starts.size(); ++shot) {
        const int first = starts[shot];
        const int n = starts[shot + 1] - first;
        if (n <= 0)
            continue;
        const double size[2] = {window.width(), window.height()};
        std::vector<double> axis[2];
        for (int d = 0; d < 2; ++d) {
            std::vector<double> x(n);
            for (int i = 0; i < n; ++i)
                x[i] = d == 0 ? target[first + i].x() : target[first + i].y();
            x = medianFiltered(x, std::max(1, int(fps / 4)));
            double zone = size[d] * std::min(0.3, 0.04 + 0.2 * calm);
            const double tau = fps * (0.1 + 0.5 * calm);
            double lambda = tau * tau * tau * tau;
            // Smoother paths may let the subject slip out: give way until it stays inside.
            for (int attempt = 0;; ++attempt) {
                axis[d] = smoothed(deadZone(x, zone), lambda);
                int out = 0;
                for (int i = 0; i < n; ++i) {
                    const QRectF& r = range[first + i];
                    axis[d][i] = std::clamp(axis[d][i], d == 0 ? r.left() : r.top(),
                        d == 0 ? r.right() : r.bottom());
                    out += std::abs(axis[d][i] - x[i]) > size[d] * 0.35;
                }
                if (attempt >= 5 || out * 100 <= n * 2)
                    break;
                lambda /= 4;
                zone /= 2;
            }
        }
        const std::vector<int> at = pickKeys(axis[0], axis[1],
            std::max(1.0, window.width() * 0.012), std::max(2, int(fps * 0.4)));
        const auto mx = slopes(axis[0], at);
        const auto my = slopes(axis[1], at);
        for (size_t k = 0; k < at.size(); ++k) {
            PathKey key;
            key.frame = first + at[k];
            key.value = QPointF(axis[0][at[k]], axis[1][at[k]]);
            key.slope = QPointF(mx[k], my[k]);
            key.hold = k + 1 == at.size() && shot + 2 < starts.size();
            keys.push_back(key);
        }
    }
    return keys;
}

std::vector<Subject> subjectsOf(const std::vector<FrameAnalysis>& frames, double fps)
{
    const int n = int(frames.size());
    std::vector<Subject> out(frames.size());
    const int gap = std::max(2, int(fps > 0 ? fps * 2 : 50));
    int shotStart = 0;
    for (int i = 0; i <= n; ++i) {
        if (i < n && !(i > shotStart && frames[i].cut))
            continue;
        std::vector<int> seen;
        for (int k = shotStart; k < i; ++k) {
            out[k] = frames[k].saliency;
            if (frames[k].detection)
                seen.push_back(k);
        }
        for (int k = shotStart; k < i && !seen.empty(); ++k) {
            const auto after = std::lower_bound(seen.begin(), seen.end(), k);
            const int b = after != seen.end() ? *after : -1;
            const int a = after != seen.begin() ? *(after - 1) : -1;
            if (b == k) {
                out[k] = *frames[k].detection;
            } else if (a >= 0 && b >= 0 && b - a <= gap) {
                const double t = double(k - a) / (b - a);
                const Subject& p = *frames[a].detection;
                const Subject& q = *frames[b].detection;
                out[k] = {p.x + (q.x - p.x) * t, p.y + (q.y - p.y) * t, p.weight};
            } else if (a >= 0 && k - a <= gap) {
                out[k] = *frames[a].detection;
            } else if (b >= 0 && b - k <= gap) {
                out[k] = *frames[b].detection;
            }
        }
        shotStart = i;
    }
    return out;
}

bool hasUserAnimation(const ClipData& clip)
{
    for (const QString& key : {keys::PosX, keys::PosY, keys::ZoomX, keys::ZoomY}) {
        const auto it = clip.transform.values.constFind(key);
        if (it != clip.transform.values.constEnd() && it->isAnimated())
            return true;
    }
    return dynamiczoom::isEnabled(clip.transform);
}

bool applyReframe(ClipData& clip, const std::vector<FrameAnalysis>& frames, const ClipSizes& sizes,
    double fps, double calm)
{
    const int n = int(frames.size());
    if (n <= 0 || sizes.frame.isEmpty() || sizes.content.isEmpty() || sizes.sourcePx.isEmpty()
        || sizes.oldFrame.isEmpty() || sizes.oldContent.isEmpty())
        return false;
    ParamSet& p = clip.transform;
    const double zx = p.value(keys::ZoomX, 0);
    const double zy = p.value(keys::ZoomY, 0);

    auto geometryAt = [&](int64_t f, QSizeF frame, QSizeF content) {
        Geometry g;
        g.frame = frame;
        const double k = content.width() / sizes.sourcePx.width();
        const double l = p.value(keys::CropL, f) * k, r = p.value(keys::CropR, f) * k;
        const double t = p.value(keys::CropT, f) * k, b = p.value(keys::CropB, f) * k;
        g.visible = QRectF(-content.width() / 2 + l, -content.height() / 2 + t,
            std::max(1.0, content.width() - l - r), std::max(1.0, content.height() - t - b));
        g.ratioY = std::abs(zx) > 1e-6 ? std::abs(zy / zx) : 1.0;
        g.signX = (zx < 0) != p.statics.value(keys::FlipH).toBool() ? -1.0 : 1.0;
        g.signY = (zy < 0) != p.statics.value(keys::FlipV).toBool() ? -1.0 : 1.0;
        g.rotation = p.value(keys::Rotation, f);
        g.anchor = QPointF(p.value(keys::AnchorX, f), p.value(keys::AnchorY, f));
        return g;
    };

    double fill = 0, oldFill = 0;
    for (int f = 0; f < n; ++f) {
        fill = std::max(fill, fillZoom(geometryAt(f, sizes.frame, sizes.content)));
        oldFill = std::max(oldFill, fillZoom(geometryAt(f, sizes.oldFrame, sizes.oldContent)));
    }
    // A clip the user punched into stays punched in by the same amount.
    const double zoom = fill * std::max(1.0, std::abs(zx) / std::max(1e-6, oldFill)) * 1.001;

    const std::vector<Subject> subjects = subjectsOf(frames, fps);
    std::vector<QPointF> target(n);
    std::vector<QRectF> range(n);
    std::vector<int64_t> cuts;
    for (int f = 0; f < n; ++f) {
        const Geometry g = geometryAt(f, sizes.frame, sizes.content);
        range[f] = centreRange(g, zoom);
        const double px = (subjects[f].x - 0.5) * sizes.content.width();
        const double py = (subjects[f].y - 0.5) * sizes.content.height();
        target[f] = QPointF(
            std::clamp(g.signX * zoom * px, range[f].left(), range[f].right()),
            std::clamp(g.signY * zoom * g.ratioY * py, range[f].top(), range[f].bottom()));
        if (frames[f].cut)
            cuts.push_back(f);
    }
    const std::vector<PathKey> path = planPath(target, range, cuts, sizes.frame, fps, calm);
    if (path.empty())
        return false;

    AnimatedValue x(0.0), y(0.0);
    for (size_t i = 0; i < path.size(); ++i) {
        const PathKey& k = path[i];
        const Geometry g = geometryAt(k.frame, sizes.frame, sizes.content);
        const QPointF pos = positionFor(g, zoom, k.value);
        // The position is linear in the camera centre: so is its slope.
        const QPointF slope = positionFor(g, zoom, k.value + k.slope) - pos;
        const double before = i > 0 ? double(k.frame - path[i - 1].frame) : 0.0;
        const double after = i + 1 < path.size() ? double(path[i + 1].frame - k.frame) : 0.0;
        for (int d = 0; d < 2; ++d) {
            Keyframe key;
            key.frame = k.frame;
            key.value = d == 0 ? pos.x() : pos.y();
            const double m = d == 0 ? slope.x() : slope.y();
            key.in = KeyHandle::withMode(KeyHandle::Mode::Free);
            key.in.dtFrames = std::max(before, 1.0) / 3.0;
            key.in.dv = m * key.in.dtFrames;
            key.out = KeyHandle::withMode(KeyHandle::Mode::Free);
            key.out.dtFrames = std::max(after, 1.0) / 3.0;
            key.out.dv = m * key.out.dtFrames;
            key.hold = k.hold;
            (d == 0 ? x : y).putKey(key);
        }
    }
    p.values.insert(keys::PosX, x);
    p.values.insert(keys::PosY, y);
    p.values.insert(keys::ZoomX, AnimatedValue(zx < 0 ? -zoom : zoom));
    const double ratio = std::abs(zx) > 1e-6 ? std::abs(zy / zx) : 1.0;
    p.values.insert(keys::ZoomY, AnimatedValue((zy < 0 ? -zoom : zoom) * ratio));
    p.statics.remove(keys::DynamicZoom);
    return true;
}

void scaleOverlay(ClipData& clip, double factor)
{
    ParamSet& p = clip.transform;
    for (const QString& key :
        {keys::ZoomX, keys::ZoomY, keys::PosX, keys::PosY, keys::AnchorX, keys::AnchorY}) {
        const bool zoom = key == keys::ZoomX || key == keys::ZoomY;
        AnimatedValue& v = p.animated(key, zoom ? 1.0 : 0.0);
        v.base *= factor;
        for (Keyframe& k : v.keys) {
            k.value *= factor;
            k.in.dv *= factor;
            k.out.dv *= factor;
        }
    }
}

QSize shapedSize(QSize source, double w, double h)
{
    if (source.isEmpty() || w <= 0 || h <= 0)
        return source;
    const double side = std::min(source.width(), source.height());
    auto even = [](double v) { return std::max(2, int(std::lround(v / 2.0)) * 2); };
    return w >= h ? QSize(even(side * w / h), even(side)) : QSize(even(side), even(side * h / w));
}

} // namespace kk::reframe
