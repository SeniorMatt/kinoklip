// SPDX-License-Identifier: GPL-3.0-or-later
// CameraSolver implementation. See the header. Standard methods (Hartley and Zisserman): the
// normalised eight point algorithm with RANSAC, linear triangulation, and Levenberg-Marquardt
// bundle adjustment with the points eliminated by the Schur complement.
#include "compositing/tracking/camera/CameraSolver.h"

#include <algorithm>
#include <cstdint>
#include <numbers>
#include <random>

namespace kk::camtrack {

namespace {

constexpr double kDegree = std::numbers::pi / 180.0;
constexpr int kMinCommon = 12; ///< tracks two frames must share to start from them
constexpr int kMaxKeyframes = 48;

struct Obs
{
    int cam = 0;
    int point = 0;
    double x = 0, y = 0; ///< pixels from the picture centre
};

/// The unknowns of one bundle adjustment.
struct Problem
{
    std::vector<CameraPose> cams;
    std::vector<V3> points;
    std::vector<Obs> obs; ///< sorted by point
    double f = 1, k1 = 0;
    double huber = 1; ///< pixels
    bool rotationOnly = false;
    bool refineFocal = false;
    bool refineK1 = false;
    bool fixPoints = false;
    int fixedCamera = 0; ///< this camera does not move (-1 = all move)
    const std::atomic_bool* cancel = nullptr;
};

double huberCost(double r2, double d)
{
    return r2 <= d * d ? r2 : 2 * d * std::sqrt(r2) - d * d;
}

/// Residual of one observation; false (a large penalty applies) when the point is behind.
bool residual(const Problem& pr, const CameraPose& c, V3 x, const Obs& o, double f, double k1,
    double& rx, double& ry)
{
    const V3 xc = c.r * x + c.t;
    if (xc.z <= 1e-6)
        return false;
    const double u = xc.x / xc.z, v = xc.y / xc.z;
    const double r2 = u * u + v * v;
    const double d = 1 + k1 * r2;
    if (d <= 0.2)
        return false;
    rx = f * d * u - o.x;
    ry = f * d * v - o.y;
    (void)pr;
    return true;
}

double totalCost(const Problem& pr, const std::vector<CameraPose>& cams,
    const std::vector<V3>& points, double f, double k1)
{
    double cost = 0;
    for (const Obs& o : pr.obs) {
        double rx, ry;
        if (residual(pr, cams[size_t(o.cam)], points[size_t(o.point)], o, f, k1, rx, ry))
            cost += huberCost(rx * rx + ry * ry, pr.huber);
        else
            cost += huberCost(1e6, pr.huber);
    }
    return cost;
}

/// Levenberg-Marquardt over the free parts of @p pr, at most @p iterations accepted or refused steps.
void bundle(Problem& pr, int iterations)
{
    const int nc = int(pr.cams.size());
    const int camDof = pr.rotationOnly ? 3 : 6;
    std::vector<int> slot(size_t(nc), -1);
    int n = 0;
    for (int i = 0; i < nc; ++i) {
        if (i != pr.fixedCamera && pr.cams[size_t(i)].valid) {
            slot[size_t(i)] = n;
            n += camDof;
        }
    }
    const int fSlot = pr.refineFocal ? n++ : -1;
    const int kSlot = pr.refineK1 ? n++ : -1;
    if (pr.obs.empty())
        return;
    double lambda = 1e-4;
    double cost = totalCost(pr, pr.cams, pr.points, pr.f, pr.k1);
    bool rebuild = true;

    struct PointBlock
    {
        double v[9] = {0, 0, 0, 0, 0, 0, 0, 0, 0};
        double g[3] = {0, 0, 0};
        std::vector<std::pair<int, std::array<double, 3>>> w; ///< reduced column, row of W
    };
    std::vector<PointBlock> blocks;
    std::vector<double> u, g;

    for (int it = 0; it < iterations; ++it) {
        if (pr.cancel && pr.cancel->load())
            return;
        if (rebuild) {
            u.assign(size_t(n) * n, 0.0);
            g.assign(size_t(n), 0.0);
            blocks.assign(pr.fixPoints ? 0 : pr.points.size(), {});
            for (const Obs& o : pr.obs) {
                const CameraPose& c = pr.cams[size_t(o.cam)];
                const V3 rx3 = c.r * pr.points[size_t(o.point)];
                const V3 xc = rx3 + c.t;
                double res[2];
                if (!residual(pr, c, pr.points[size_t(o.point)], o, pr.f, pr.k1, res[0], res[1]))
                    continue;
                const double iz = 1 / xc.z, px = xc.x * iz, py = xc.y * iz;
                const double r2 = px * px + py * py, d = 1 + pr.k1 * r2;
                const double len = std::sqrt(res[0] * res[0] + res[1] * res[1]);
                const double weight = len <= pr.huber ? 1.0 : pr.huber / len;
                const double a[2][2] = {{pr.f * (d + 2 * pr.k1 * px * px), pr.f * 2 * pr.k1 * px * py},
                    {pr.f * 2 * pr.k1 * px * py, pr.f * (d + 2 * pr.k1 * py * py)}};
                double jc[2][3]; // d(residual) / d(camera coordinates)
                for (int k = 0; k < 2; ++k) {
                    jc[k][0] = a[k][0] * iz;
                    jc[k][1] = a[k][1] * iz;
                    jc[k][2] = -(a[k][0] * px + a[k][1] * py) * iz;
                }
                // The reduced (camera and lens) columns this observation touches.
                int cols[8];
                double jr[2][8];
                int m = 0;
                if (slot[size_t(o.cam)] >= 0) {
                    const int s = slot[size_t(o.cam)];
                    for (int k = 0; k < 3; ++k) {
                        V3 e;
                        e[k] = 1;
                        const V3 dw = cross(e, rx3); // d(exp(w) R X) / d w_k
                        cols[m] = s + k;
                        for (int row = 0; row < 2; ++row)
                            jr[row][m] = jc[row][0] * dw.x + jc[row][1] * dw.y + jc[row][2] * dw.z;
                        ++m;
                    }
                    for (int k = 0; k < camDof - 3; ++k) {
                        cols[m] = s + 3 + k;
                        jr[0][m] = jc[0][k];
                        jr[1][m] = jc[1][k];
                        ++m;
                    }
                }
                if (fSlot >= 0) {
                    cols[m] = fSlot;
                    jr[0][m] = d * px;
                    jr[1][m] = d * py;
                    ++m;
                }
                if (kSlot >= 0) {
                    cols[m] = kSlot;
                    jr[0][m] = pr.f * r2 * px;
                    jr[1][m] = pr.f * r2 * py;
                    ++m;
                }
                for (int i = 0; i < m; ++i) {
                    g[size_t(cols[i])] -= weight * (jr[0][i] * res[0] + jr[1][i] * res[1]);
                    for (int j = 0; j < m; ++j)
                        u[size_t(cols[i]) * n + cols[j]] += weight * (jr[0][i] * jr[0][j] + jr[1][i] * jr[1][j]);
                }
                if (pr.fixPoints)
                    continue;
                double jp[2][3];
                for (int row = 0; row < 2; ++row)
                    for (int k = 0; k < 3; ++k)
                        jp[row][k] = jc[row][0] * c.r(0, k) + jc[row][1] * c.r(1, k) + jc[row][2] * c.r(2, k);
                PointBlock& b = blocks[size_t(o.point)];
                for (int i = 0; i < 3; ++i) {
                    b.g[i] -= weight * (jp[0][i] * res[0] + jp[1][i] * res[1]);
                    for (int j = 0; j < 3; ++j)
                        b.v[3 * i + j] += weight * (jp[0][i] * jp[0][j] + jp[1][i] * jp[1][j]);
                }
                for (int i = 0; i < m; ++i) {
                    std::array<double, 3> row;
                    for (int j = 0; j < 3; ++j)
                        row[size_t(j)] = weight * (jr[0][i] * jp[0][j] + jr[1][i] * jp[1][j]);
                    auto found = std::find_if(b.w.begin(), b.w.end(),
                        [&](const auto& e) { return e.first == cols[i]; });
                    if (found == b.w.end())
                        b.w.emplace_back(cols[i], row);
                    else
                        for (int j = 0; j < 3; ++j)
                            found->second[size_t(j)] += row[size_t(j)];
                }
            }
            rebuild = false;
        }

        // Reduced system: (U - W V^-1 W^T) dc = g - W V^-1 gp.
        std::vector<double> s = u, rhs = g;
        for (int i = 0; i < n; ++i)
            s[size_t(i) * n + i] += lambda * u[size_t(i) * n + i] + 1e-9;
        std::vector<std::array<double, 9>> vinv(blocks.size());
        for (size_t p = 0; p < blocks.size(); ++p) {
            const PointBlock& b = blocks[p];
            M3 v;
            std::copy(b.v, b.v + 9, v.m.begin());
            const double trace = v(0, 0) + v(1, 1) + v(2, 2);
            for (int i = 0; i < 3; ++i)
                v(i, i) += lambda * v(i, i) + 1e-9 * trace + 1e-12;
            const double dv = det(v);
            M3 inv;
            if (std::abs(dv) > 1e-300) {
                const V3 c0 = cross(v.row(1), v.row(2)), c1 = cross(v.row(2), v.row(0)),
                         c2 = cross(v.row(0), v.row(1));
                inv = M3::cols((1 / dv) * c0, (1 / dv) * c1, (1 / dv) * c2);
            } else {
                inv.m.fill(0);
            }
            vinv[p] = inv.m;
            for (const auto& [ci, wi] : b.w) {
                std::array<double, 3> y {}; // row of W V^-1
                for (int j = 0; j < 3; ++j)
                    y[size_t(j)] = wi[0] * inv(0, j) + wi[1] * inv(1, j) + wi[2] * inv(2, j);
                rhs[size_t(ci)] -= y[0] * b.g[0] + y[1] * b.g[1] + y[2] * b.g[2];
                for (const auto& [cj, wj] : b.w)
                    s[size_t(ci) * n + cj] -= y[0] * wj[0] + y[1] * wj[1] + y[2] * wj[2];
            }
        }
        if (n > 0 && !choleskySolve(s, rhs)) {
            lambda *= 10;
            if (lambda > 1e10)
                return;
            continue;
        }

        std::vector<CameraPose> cams = pr.cams;
        std::vector<V3> points = pr.points;
        for (int i = 0; i < nc; ++i) {
            const int at = slot[size_t(i)];
            if (at < 0)
                continue;
            CameraPose& c = cams[size_t(i)];
            c.r = rodrigues({rhs[size_t(at)], rhs[size_t(at) + 1], rhs[size_t(at) + 2]}) * c.r;
            if (!pr.rotationOnly)
                c.t = c.t + V3 {rhs[size_t(at) + 3], rhs[size_t(at) + 4], rhs[size_t(at) + 5]};
        }
        const double f = fSlot >= 0 ? pr.f + rhs[size_t(fSlot)] : pr.f;
        const double k1 = kSlot >= 0 ? pr.k1 + rhs[size_t(kSlot)] : pr.k1;
        for (size_t p = 0; p < blocks.size(); ++p) {
            const PointBlock& b = blocks[p];
            V3 r {b.g[0], b.g[1], b.g[2]};
            for (const auto& [ci, wi] : b.w)
                r = r - rhs[size_t(ci)] * V3 {wi[0], wi[1], wi[2]};
            M3 inv;
            inv.m = vinv[p];
            points[p] = points[p] + inv * r;
            if (pr.rotationOnly)
                points[p] = normalised(points[p]);
        }
        const double next = (f > 0 && std::abs(k1) < 1.0) ? totalCost(pr, cams, points, f, k1) : 1e300;
        if (next < cost) {
            const bool done = cost - next < 1e-7 * cost;
            pr.cams = std::move(cams);
            pr.points = std::move(points);
            pr.f = f;
            pr.k1 = k1;
            cost = next;
            lambda = std::max(1e-7, lambda * 0.3);
            rebuild = true;
            if (done)
                return;
        } else {
            lambda *= 8;
            if (lambda > 1e10)
                return;
        }
    }
}

/// Undistorted normalised coordinates of a pixel (from the centre).
void undistort(double x, double y, double f, double k1, double& u, double& v)
{
    const double du = x / f, dv = y / f;
    u = du;
    v = dv;
    for (int i = 0; i < 8 && k1 != 0; ++i) {
        const double d = std::max(0.2, 1 + k1 * (u * u + v * v));
        u = du / d;
        v = dv / d;
    }
}

V3 bearing(double x, double y, double f, double k1)
{
    double u, v;
    undistort(x, y, f, k1, u, v);
    return normalised({u, v, 1});
}

/// The solver's working state.
struct Recon
{
    const TrackSet& set;
    double f = 1, k1 = 0;
    bool rotationOnly = false;
    std::vector<CameraPose> cams; ///< per frame
    std::vector<V3> pts; ///< per track
    std::vector<char> has; ///< per track: triangulated
    std::vector<char> bad; ///< per track: rejected
    double unit = 1; ///< analysis width / 960: pixel thresholds scale with it
    const std::atomic_bool* cancel = nullptr;

    explicit Recon(const TrackSet& s)
        : set(s)
        , cams(size_t(s.frames))
        , pts(s.tracks.size())
        , has(s.tracks.size(), 0)
        , bad(s.tracks.size(), 0)
        , unit(std::max(0.5, s.width / 960.0))
    {
    }

    [[nodiscard]] bool cancelled() const { return cancel && cancel->load(); }
    [[nodiscard]] double px(size_t track, int frame) const
    {
        const Track& t = set.tracks[track];
        return t.xy[size_t(2 * (frame - t.first))] - set.width / 2.0;
    }
    [[nodiscard]] double py(size_t track, int frame) const
    {
        const Track& t = set.tracks[track];
        return t.xy[size_t(2 * (frame - t.first)) + 1] - set.height / 2.0;
    }
    [[nodiscard]] double errorAt(size_t track, int frame) const
    {
        const CameraPose& c = cams[size_t(frame)];
        const V3 xc = c.r * pts[track] + c.t;
        if (xc.z <= 1e-6)
            return 1e6;
        const double u = xc.x / xc.z, v = xc.y / xc.z;
        const double d = 1 + k1 * (u * u + v * v);
        return std::hypot(f * d * u - px(track, frame), f * d * v - py(track, frame));
    }

    /// Point of a track from the registered cameras among @p frames that see it.
    bool triangulate(size_t track, const std::vector<int>& frames)
    {
        const Track& t = set.tracks[track];
        M3 a;
        a.m.fill(0);
        V3 b;
        V3 first {0, 0, 0};
        double spread = 0;
        int count = 0;
        V3 sum;
        for (int fr : frames) {
            if (!t.covers(fr) || !cams[size_t(fr)].valid)
                continue;
            const CameraPose& c = cams[size_t(fr)];
            const V3 d = c.r.t() * bearing(px(track, fr), py(track, fr), f, k1);
            if (count == 0)
                first = d;
            else
                spread = std::max(spread, std::acos(std::clamp(dot(first, d), -1.0, 1.0)));
            sum = sum + d;
            ++count;
            const V3 o = c.centre();
            for (int r = 0; r < 3; ++r) {
                for (int col = 0; col < 3; ++col) {
                    const double m = (r == col ? 1.0 : 0.0) - d[r] * d[col];
                    a(r, col) += m;
                    b[r] += m * o[col];
                }
            }
        }
        if (rotationOnly) {
            if (count < 2)
                return false;
            pts[track] = normalised(sum);
            return true;
        }
        if (count < 2 || spread < 1.0 * kDegree)
            return false;
        const double dv = det(a);
        if (std::abs(dv) < 1e-14)
            return false;
        const V3 c0 = cross(a.row(1), a.row(2)), c1 = cross(a.row(2), a.row(0)),
                 c2 = cross(a.row(0), a.row(1));
        const V3 x = M3::cols((1 / dv) * c0, (1 / dv) * c1, (1 / dv) * c2) * b;
        for (int fr : frames) {
            if (t.covers(fr) && cams[size_t(fr)].valid) {
                const CameraPose& c = cams[size_t(fr)];
                if ((c.r * x + c.t).z <= 1e-6)
                    return false;
            }
        }
        pts[track] = x;
        return true;
    }

    /// Triangulates every track without a point that @p frames can see; returns how many.
    int triangulateNew(const std::vector<int>& frames)
    {
        int made = 0;
        for (size_t i = 0; i < set.tracks.size(); ++i) {
            if (!has[i] && !bad[i] && triangulate(i, frames)) {
                has[i] = 1;
                ++made;
            }
        }
        return made;
    }

    /// Bundle adjustment of the registered cameras among @p frames and their points.
    void adjust(const std::vector<int>& frames, bool lens, const SolveOptions& o, int iterations)
    {
        Problem pr;
        pr.f = f;
        pr.k1 = k1;
        pr.huber = 0.6 * unit;
        pr.rotationOnly = rotationOnly;
        pr.cancel = cancel;
        pr.fixedCamera = -1;
        std::vector<int> used;
        for (int fr : frames) {
            if (cams[size_t(fr)].valid) {
                if (pr.fixedCamera < 0)
                    pr.fixedCamera = 0;
                used.push_back(fr);
                pr.cams.push_back(cams[size_t(fr)]);
            }
        }
        std::vector<size_t> ids;
        for (size_t i = 0; i < set.tracks.size(); ++i) {
            if (!has[i] || bad[i])
                continue;
            const Track& t = set.tracks[i];
            const size_t before = pr.obs.size();
            for (size_t c = 0; c < used.size(); ++c) {
                if (t.covers(used[c]))
                    pr.obs.push_back({int(c), int(ids.size()), px(i, used[c]), py(i, used[c])});
            }
            if (pr.obs.size() - before < 2) {
                pr.obs.resize(before);
                continue;
            }
            ids.push_back(i);
            pr.points.push_back(pts[i]);
        }
        pr.refineFocal = lens && o.refineFocal && used.size() >= 3;
        pr.refineK1 = lens && o.refineK1 && used.size() >= 3;
        bundle(pr, iterations);
        f = pr.f;
        k1 = pr.k1;
        for (size_t c = 0; c < used.size(); ++c)
            cams[size_t(used[c])] = pr.cams[c];
        for (size_t p = 0; p < ids.size(); ++p)
            pts[ids[p]] = pr.points[p];
    }

    /// Places the camera of @p frame on the known points, starting from @p start. Returns the RMS
    /// error of the fit (large when it cannot be placed).
    double resect(int frame, const CameraPose& start)
    {
        Problem pr;
        pr.f = f;
        pr.k1 = k1;
        pr.huber = 0.6 * unit;
        pr.rotationOnly = rotationOnly;
        pr.fixPoints = true;
        pr.fixedCamera = -1;
        pr.cancel = cancel;
        pr.cams = {start};
        pr.cams[0].valid = true;
        for (size_t i = 0; i < set.tracks.size(); ++i) {
            if (has[i] && !bad[i] && set.tracks[i].covers(frame)) {
                pr.obs.push_back({0, int(pr.points.size()), px(i, frame), py(i, frame)});
                pr.points.push_back(pts[i]);
            }
        }
        if (pr.points.size() < (rotationOnly ? 3u : 6u))
            return 1e9;
        bundle(pr, 25);
        // Once more without the observations that do not fit (moving things, mistakes).
        std::vector<double> errors;
        for (const Obs& o : pr.obs) {
            double rx = 1e6, ry = 0;
            residual(pr, pr.cams[0], pr.points[size_t(o.point)], o, pr.f, pr.k1, rx, ry);
            errors.push_back(std::hypot(rx, ry));
        }
        std::vector<double> sorted = errors;
        std::sort(sorted.begin(), sorted.end());
        const double limit = std::max(2.0 * unit, 3 * sorted[sorted.size() / 2]);
        std::vector<Obs> kept;
        for (size_t i = 0; i < pr.obs.size(); ++i) {
            if (errors[i] <= limit)
                kept.push_back(pr.obs[i]);
        }
        if (kept.size() >= (rotationOnly ? 3u : 6u))
            pr.obs = std::move(kept);
        bundle(pr, 10);
        double sum = 0;
        int count = 0;
        for (const Obs& o : pr.obs) {
            double rx = 1e3, ry = 0;
            residual(pr, pr.cams[0], pr.points[size_t(o.point)], o, pr.f, pr.k1, rx, ry);
            sum += rx * rx + ry * ry;
            ++count;
        }
        cams[size_t(frame)] = pr.cams[0];
        return count ? std::sqrt(sum / count) : 1e9;
    }

    /// Mean RMS error over the tracks with points, on the registered cameras among @p frames.
    double trackError(size_t i, const std::vector<int>& frames, int* seen = nullptr) const
    {
        double sum = 0;
        int count = 0;
        for (int fr : frames) {
            if (set.tracks[i].covers(fr) && cams[size_t(fr)].valid) {
                const double e = errorAt(i, fr);
                sum += e * e;
                ++count;
            }
        }
        if (seen)
            *seen = count;
        return count ? std::sqrt(sum / count) : 0;
    }

    /// Drops the tracks that fit much worse than the others; returns how many.
    int rejectOutliers(const std::vector<int>& frames)
    {
        std::vector<std::pair<size_t, double>> errors;
        for (size_t i = 0; i < set.tracks.size(); ++i) {
            if (!has[i] || bad[i])
                continue;
            int seen = 0;
            const double e = trackError(i, frames, &seen);
            if (seen)
                errors.emplace_back(i, e);
        }
        if (errors.empty())
            return 0;
        std::vector<double> sorted;
        for (const auto& e : errors)
            sorted.push_back(e.second);
        std::sort(sorted.begin(), sorted.end());
        const double limit = std::max(0.9 * unit, 2.5 * sorted[sorted.size() / 2]);
        int dropped = 0;
        for (const auto& [i, e] : errors) {
            if (e > limit) {
                bad[i] = 1;
                has[i] = 0;
                ++dropped;
            }
        }
        return dropped;
    }
};

/// Frames far enough apart to carry new information; always the first and the last.
std::vector<int> selectKeyframes(const TrackSet& set)
{
    double step = 0.025 * set.width;
    std::vector<int> keys;
    for (int attempt = 0; attempt < 8; ++attempt, step *= 1.5) {
        keys = {0};
        for (int fr = 1; fr < set.frames; ++fr) {
            const int last = keys.back();
            std::vector<double> moves;
            int atLast = 0;
            for (const Track& t : set.tracks) {
                if (!t.covers(last))
                    continue;
                ++atLast;
                if (t.covers(fr)) {
                    moves.push_back(std::hypot(
                        t.xy[size_t(2 * (fr - t.first))] - t.xy[size_t(2 * (last - t.first))],
                        t.xy[size_t(2 * (fr - t.first)) + 1] - t.xy[size_t(2 * (last - t.first)) + 1]));
                }
            }
            bool take = fr == set.frames - 1;
            if (!moves.empty()) {
                std::nth_element(moves.begin(), moves.begin() + long(moves.size() / 2), moves.end());
                take = take || moves[moves.size() / 2] > step
                    || double(moves.size()) < 0.6 * atLast;
            } else {
                take = true;
            }
            if (take)
                keys.push_back(fr);
        }
        if (int(keys.size()) <= kMaxKeyframes)
            break;
    }
    // A camera that hardly moves still needs a few cameras to work with.
    if (keys.size() < 5 && set.frames >= 5) {
        keys.clear();
        for (int i = 0; i < 5; ++i)
            keys.push_back(int(std::lround(i * (set.frames - 1) / 4.0)));
    }
    return keys;
}

std::vector<size_t> commonTracks(const TrackSet& set, int a, int b)
{
    std::vector<size_t> out;
    for (size_t i = 0; i < set.tracks.size(); ++i) {
        if (set.tracks[i].covers(a) && set.tracks[i].covers(b))
            out.push_back(i);
    }
    return out;
}

/// The rotation that best explains the motion of @p ids from frame @p a to @p b, and the median
/// of what it leaves unexplained, pixels.
M3 fitRotation(const Recon& rc, int a, int b, const std::vector<size_t>& ids, double* median)
{
    std::vector<V3> va, vb;
    for (size_t i : ids) {
        va.push_back(bearing(rc.px(i, a), rc.py(i, a), rc.f, rc.k1));
        vb.push_back(bearing(rc.px(i, b), rc.py(i, b), rc.f, rc.k1));
    }
    std::vector<double> w(va.size(), 1.0), errors(va.size(), 0.0);
    M3 r;
    for (int it = 0; it < 8; ++it) {
        M3 h;
        h.m.fill(0);
        for (size_t k = 0; k < va.size(); ++k)
            for (int i = 0; i < 3; ++i)
                for (int j = 0; j < 3; ++j)
                    h(i, j) += w[k] * vb[k][i] * va[k][j];
        r = rotationFrom(h);
        for (size_t k = 0; k < va.size(); ++k) {
            errors[k] = norm(r * va[k] - vb[k]) * rc.f;
            w[k] = 1.0 / std::max(1.0, errors[k] / rc.unit);
        }
    }
    if (median) {
        std::vector<double> s = errors;
        std::sort(s.begin(), s.end());
        *median = s.empty() ? 0 : s[s.size() / 2];
    }
    return r;
}

/// The relative pose of frame @p b (frame @p a at the origin) by the eight point algorithm in
/// RANSAC; false when there is no sensible answer.
bool essentialPose(const Recon& rc, int a, int b, const std::vector<size_t>& ids, CameraPose& out)
{
    std::vector<std::array<double, 4>> m;
    for (size_t i : ids) {
        std::array<double, 4> q;
        undistort(rc.px(i, a), rc.py(i, a), rc.f, rc.k1, q[0], q[1]);
        undistort(rc.px(i, b), rc.py(i, b), rc.f, rc.k1, q[2], q[3]);
        m.push_back(q);
    }
    if (m.size() < 8)
        return false;
    const auto fit = [&](const std::vector<size_t>& pick) {
        std::vector<double> ata(81, 0.0);
        for (size_t k : pick) {
            const auto& q = m[k];
            const double row[9] = {q[2] * q[0], q[2] * q[1], q[2], q[3] * q[0], q[3] * q[1], q[3],
                q[0], q[1], 1};
            for (int i = 0; i < 9; ++i)
                for (int j = 0; j < 9; ++j)
                    ata[size_t(9 * i + j)] += row[i] * row[j];
        }
        std::vector<double> values;
        std::vector<std::vector<double>> vectors;
        symmetricEigen(ata, 9, values, vectors);
        M3 e;
        std::copy(vectors[0].begin(), vectors[0].end(), e.m.begin());
        return e;
    };
    const auto sampson = [&](const M3& e, const std::array<double, 4>& q) {
        const V3 x1 {q[0], q[1], 1}, x2 {q[2], q[3], 1};
        const V3 l2 = e * x1, l1 = e.t() * x2;
        const double d = l2.x * l2.x + l2.y * l2.y + l1.x * l1.x + l1.y * l1.y;
        return d > 0 ? std::abs(dot(x2, l2)) / std::sqrt(d) * rc.f : 1e9;
    };
    std::mt19937 rng(7);
    M3 best;
    std::vector<size_t> inliers;
    std::vector<size_t> order(m.size());
    for (size_t i = 0; i < order.size(); ++i)
        order[i] = i;
    for (int it = 0; it < 200 && !rc.cancelled(); ++it) {
        for (size_t k = 0; k < 8; ++k)
            std::swap(order[k], order[k + rng() % (order.size() - k)]);
        const M3 e = fit(std::vector<size_t>(order.begin(), order.begin() + 8));
        std::vector<size_t> in;
        for (size_t k = 0; k < m.size(); ++k) {
            if (sampson(e, m[k]) < 1.0 * rc.unit)
                in.push_back(k);
        }
        if (in.size() > inliers.size()) {
            inliers = std::move(in);
            best = e;
        }
    }
    if (inliers.size() < 8)
        return false;
    best = fit(inliers);
    M3 u, v;
    V3 s;
    svd3(best, u, s, v);
    if (det(u) < 0)
        u = u * M3 {{1, 0, 0, 0, 1, 0, 0, 0, -1}};
    if (det(v) < 0)
        v = v * M3 {{1, 0, 0, 0, 1, 0, 0, 0, -1}};
    const M3 w {{0, -1, 0, 1, 0, 0, 0, 0, 1}};
    int bestFront = -1;
    for (int which = 0; which < 4; ++which) {
        const M3 r = u * (which < 2 ? w : w.t()) * v.t();
        const V3 t = (which % 2 ? -1.0 : 1.0) * u.col(2);
        int front = 0;
        for (size_t k : inliers) {
            const V3 d1 = normalised({m[k][0], m[k][1], 1});
            const V3 d2 = r.t() * normalised({m[k][2], m[k][3], 1});
            const V3 c2 = -(r.t() * t);
            const double c = dot(d1, d2), den = 1 - c * c;
            if (den < 1e-10)
                continue;
            const double s1 = (dot(c2, d1) - c * dot(c2, d2)) / den;
            const double s2 = (c * dot(c2, d1) - dot(c2, d2)) / den;
            if (s1 > 0 && s2 > 0)
                ++front;
        }
        if (front > bestFront) {
            bestFront = front;
            out.r = r;
            out.t = t;
            out.valid = true;
        }
    }
    return bestFront >= 8;
}

/// Two cameras and their points, bundled from a guess; the cost says how good the guess was.
double tryPair(Recon& rc, int a, int b, const std::vector<size_t>& ids, const CameraPose& second,
    const SolveOptions& o)
{
    for (auto& c : rc.cams)
        c = {};
    std::fill(rc.has.begin(), rc.has.end(), 0);
    std::fill(rc.bad.begin(), rc.bad.end(), 0);
    rc.cams[size_t(a)].valid = true;
    rc.cams[size_t(b)] = second;
    const V3 c2 = second.centre();
    for (size_t i : ids) {
        const V3 d1 = bearing(rc.px(i, a), rc.py(i, a), rc.f, rc.k1);
        const V3 d2 = second.r.t() * bearing(rc.px(i, b), rc.py(i, b), rc.f, rc.k1);
        const double c = dot(d1, d2), den = 1 - c * c;
        double depth = 8;
        if (den > 1e-8) {
            const double s1 = (dot(c2, d1) - c * dot(c2, d2)) / den;
            if (s1 > 0)
                depth = std::min(s1, 100.0);
        }
        rc.pts[i] = depth * d1;
        rc.has[i] = 1;
    }
    rc.adjust({a, b}, false, o, 25);
    double cost = 0;
    int behind = 0;
    for (size_t i : ids) {
        for (int fr : {a, b}) {
            const double e = rc.errorAt(i, fr);
            behind += e >= 1e6 ? 1 : 0;
            cost += std::min(e, 4.0 * rc.unit);
        }
    }
    return cost / double(2 * ids.size()) + 4.0 * rc.unit * behind / double(ids.size());
}

/// Registers every keyframe, one at a time, from a started pair.
void growKeyframes(Recon& rc, const std::vector<int>& keys, const SolveOptions& o)
{
    int registered = 2;
    std::vector<char> failed(keys.size(), 0);
    while (!rc.cancelled()) {
        int pick = -1, best = 0;
        for (size_t k = 0; k < keys.size(); ++k) {
            if (rc.cams[size_t(keys[k])].valid || failed[k])
                continue;
            int seen = 0;
            for (size_t i = 0; i < rc.set.tracks.size(); ++i)
                seen += rc.has[i] && rc.set.tracks[i].covers(keys[k]) ? 1 : 0;
            if (seen > best) {
                best = seen;
                pick = int(k);
            }
        }
        if (pick < 0 || best < (rc.rotationOnly ? 3 : 6))
            break;
        const int frame = keys[size_t(pick)];
        std::vector<int> near;
        for (int k : keys) {
            if (rc.cams[size_t(k)].valid)
                near.push_back(k);
        }
        std::sort(near.begin(), near.end(),
            [frame](int x, int y) { return std::abs(x - frame) < std::abs(y - frame); });
        CameraPose chosen;
        double error = 1e9;
        for (size_t s = 0; s < near.size() && s < 3; ++s) {
            const double e = rc.resect(frame, rc.cams[size_t(near[s])]);
            if (e < error) {
                error = e;
                chosen = rc.cams[size_t(frame)];
            }
            if (error < 2 * rc.unit)
                break;
        }
        if (error > 12 * rc.unit) {
            rc.cams[size_t(frame)] = {};
            failed[size_t(pick)] = 1;
            continue;
        }
        rc.cams[size_t(frame)] = chosen;
        ++registered;
        rc.triangulateNew(keys);
        if (registered <= 6 || registered % 4 == 0)
            rc.adjust(keys, registered >= 6, o, 10);
    }
}

/// Bundle, drop what does not fit, bundle again.
void refine(Recon& rc, const std::vector<int>& keys, const SolveOptions& o)
{
    for (int round = 0; round < 4 && !rc.cancelled(); ++round) {
        rc.adjust(keys, true, o, 30);
        const int dropped = rc.rejectOutliers(keys);
        rc.triangulateNew(keys);
        if (!dropped && round > 0)
            break;
    }
    rc.adjust(keys, true, o, 30);
}

struct Attempt
{
    bool ok = false;
    double error = 1e9; ///< mean reprojection error on the keyframes
    double f = 0, k1 = 0;
    std::vector<CameraPose> cams;
    std::vector<V3> pts;
    std::vector<char> has, bad;
    double parallax = 0; ///< median angle between the rays of a point, radians
    double rotation = 0; ///< largest turn against the first camera, radians
};

Attempt capture(const Recon& rc, const std::vector<int>& keys)
{
    Attempt a;
    a.f = rc.f;
    a.k1 = rc.k1;
    a.cams = rc.cams;
    a.pts = rc.pts;
    a.has = rc.has;
    a.bad = rc.bad;
    double sum = 0;
    int count = 0, registered = 0;
    const CameraPose* first = nullptr;
    for (int k : keys) {
        if (rc.cams[size_t(k)].valid) {
            ++registered;
            if (!first)
                first = &rc.cams[size_t(k)];
            a.rotation = std::max(a.rotation, rotationAngle(rc.cams[size_t(k)].r * first->r.t()));
        }
    }
    std::vector<double> angles;
    for (size_t i = 0; i < rc.set.tracks.size(); ++i) {
        if (!rc.has[i] || rc.bad[i])
            continue;
        V3 ray;
        bool any = false;
        double angle = 0;
        for (int k : keys) {
            if (!rc.set.tracks[i].covers(k) || !rc.cams[size_t(k)].valid)
                continue;
            sum += rc.errorAt(i, k);
            ++count;
            const V3 d = normalised(rc.pts[i] - rc.cams[size_t(k)].centre());
            if (any)
                angle = std::max(angle, std::acos(std::clamp(dot(ray, d), -1.0, 1.0)));
            else
                ray = d;
            any = true;
        }
        if (any)
            angles.push_back(angle);
    }
    if (count < 2 * 8 || registered < std::max(2, int(keys.size() * 2) / 3))
        return a;
    std::sort(angles.begin(), angles.end());
    a.parallax = angles.empty() ? 0 : angles[angles.size() / 2];
    // Keyframes left out and tracks thrown away count against an attempt.
    a.error = sum / count;
    a.ok = true;
    return a;
}

double score(const Attempt& a, const std::vector<int>& keys)
{
    if (!a.ok)
        return 1e18;
    int lost = 0, rejected = 0, total = 0;
    for (int k : keys)
        lost += a.cams[size_t(k)].valid ? 0 : 1;
    for (size_t i = 0; i < a.has.size(); ++i) {
        rejected += a.bad[i] ? 1 : 0;
        total += a.has[i] || a.bad[i] ? 1 : 0;
    }
    return a.error * (1.0 + 4.0 * lost / double(keys.size()) + (total ? double(rejected) / total : 0));
}

/// Full reconstruction with a starting focal length.
Attempt reconstruct(const TrackSet& set, const std::vector<int>& keys, double focal,
    const SolveOptions& o)
{
    Recon rc(set);
    rc.f = focal;
    rc.k1 = o.k1;
    rc.cancel = o.cancel;

    // Starting pairs: much motion that no turn of the camera explains, shared by many tracks.
    struct Pair
    {
        int a, b;
        double value;
    };
    std::vector<Pair> pairs;
    for (size_t i = 0; i < keys.size(); ++i) {
        for (size_t j = i + 1; j < keys.size(); ++j) {
            const std::vector<size_t> ids = commonTracks(set, keys[i], keys[j]);
            if (int(ids.size()) < kMinCommon)
                continue;
            double left = 0;
            fitRotation(rc, keys[i], keys[j], ids, &left);
            pairs.push_back({keys[i], keys[j],
                std::min(left, 0.08 * set.width) * std::sqrt(double(ids.size()))});
        }
    }
    std::sort(pairs.begin(), pairs.end(), [](const Pair& x, const Pair& y) { return x.value > y.value; });
    Attempt best;
    int tried = 0;
    std::vector<Pair> used;
    for (const Pair& p : pairs) {
        if (tried >= 2 || rc.cancelled())
            break;
        const bool similar = std::any_of(used.begin(), used.end(), [&](const Pair& q) {
            return std::abs(q.a - p.a) + std::abs(q.b - p.b) < set.frames / 4;
        });
        if (similar)
            continue;
        used.push_back(p);
        ++tried;
        const std::vector<size_t> ids = commonTracks(set, p.a, p.b);
        std::vector<CameraPose> guesses;
        CameraPose e;
        if (essentialPose(rc, p.a, p.b, ids, e))
            guesses.push_back(e);
        const M3 turn = fitRotation(rc, p.a, p.b, ids, nullptr);
        for (const M3& r : {turn, M3()}) {
            for (int axis = 0; axis < 3; ++axis) {
                for (double sign : {-1.0, 1.0}) {
                    CameraPose g;
                    g.valid = true;
                    g.r = r;
                    g.t[axis] = sign;
                    guesses.push_back(g);
                }
            }
        }
        std::vector<std::pair<double, CameraPose>> ranked;
        for (const CameraPose& g : guesses) {
            const double cost = tryPair(rc, p.a, p.b, ids, g, o);
            ranked.emplace_back(cost, rc.cams[size_t(p.b)]);
        }
        std::sort(ranked.begin(), ranked.end(),
            [](const auto& x, const auto& y) { return x.first < y.first; });
        for (size_t c = 0; c < ranked.size() && c < 2; ++c) {
            // The second guess only when it is a really different one that fits as well.
            if (c == 1
                && (ranked[1].first > 1.5 * ranked[0].first
                    || norm(normalised(ranked[1].second.t) - normalised(ranked[0].second.t)) < 0.2))
                break;
            tryPair(rc, p.a, p.b, ids, ranked[c].second, o);
            // Keep only well placed points of the pair.
            for (size_t i : ids) {
                if (rc.errorAt(i, p.a) > 3 * rc.unit || rc.errorAt(i, p.b) > 3 * rc.unit)
                    rc.has[i] = 0;
            }
            growKeyframes(rc, keys, o);
            refine(rc, keys, o);
            const Attempt a = capture(rc, keys);
            if (score(a, keys) < score(best, keys))
                best = a;
            rc.f = focal;
            rc.k1 = o.k1;
        }
        if (best.ok && best.error < 0.5 * rc.unit)
            break;
    }
    return best;
}

/// The shot as a turning camera: one centre, a direction per point.
Attempt reconstructRotation(const TrackSet& set, const std::vector<int>& keys, double focal,
    const SolveOptions& o)
{
    Recon rc(set);
    rc.f = focal;
    rc.k1 = o.k1;
    rc.cancel = o.cancel;
    rc.rotationOnly = true;
    int previous = keys.front();
    rc.cams[size_t(previous)].valid = true;
    const auto addPoints = [&](int frame) {
        for (size_t i = 0; i < set.tracks.size(); ++i) {
            if (!rc.has[i] && set.tracks[i].covers(frame)) {
                rc.pts[i] = rc.cams[size_t(frame)].r.t()
                    * bearing(rc.px(i, frame), rc.py(i, frame), rc.f, rc.k1);
                rc.has[i] = 1;
            }
        }
    };
    addPoints(previous);
    for (size_t k = 1; k < keys.size() && !rc.cancelled(); ++k) {
        const std::vector<size_t> ids = commonTracks(set, previous, keys[k]);
        if (ids.size() < 3)
            break;
        CameraPose next;
        next.valid = true;
        next.r = fitRotation(rc, previous, keys[k], ids, nullptr) * rc.cams[size_t(previous)].r;
        rc.resect(keys[k], next);
        previous = keys[k];
        addPoints(previous);
    }
    refine(rc, keys, o);
    Attempt a = capture(rc, keys);
    return a;
}

/// Places the frames between the keyframes and finds the points the keyframes did not see.
void completeFrames(Recon& rc, const std::vector<int>& keys, const SolveOptions& o)
{
    std::vector<int> all(size_t(rc.set.frames));
    for (int i = 0; i < rc.set.frames; ++i)
        all[size_t(i)] = i;
    const auto place = [&](int frame) {
        if (rc.cams[size_t(frame)].valid)
            return;
        for (int d = 1; d < rc.set.frames; ++d) {
            for (int from : {frame - d, frame + d}) {
                if (from >= 0 && from < rc.set.frames && rc.cams[size_t(from)].valid) {
                    if (rc.resect(frame, rc.cams[size_t(from)]) > 12 * rc.unit)
                        rc.cams[size_t(frame)] = {};
                    return;
                }
            }
        }
    };
    for (int fr = 0; fr < rc.set.frames && !rc.cancelled(); ++fr)
        place(fr);
    // Short tracks between keyframes.
    rc.triangulateNew(all);
    rc.rejectOutliers(all);
    // Every camera once more on the final points.
    for (int fr = 0; fr < rc.set.frames && !rc.cancelled(); ++fr) {
        if (rc.cams[size_t(fr)].valid && std::find(keys.begin(), keys.end(), fr) == keys.end()) {
            const CameraPose start = rc.cams[size_t(fr)];
            rc.resect(fr, start);
        }
    }
    (void)o;
}

} // namespace

bool projectPoint(const CameraPose& pose, V3 x, double focalPx, double k1, int width, int height,
    double& px, double& py)
{
    const V3 xc = pose.r * x + pose.t;
    if (xc.z <= 1e-6)
        return false;
    const double u = xc.x / xc.z, v = xc.y / xc.z;
    const double d = 1 + k1 * (u * u + v * v);
    px = focalPx * d * u + width / 2.0;
    py = focalPx * d * v + height / 2.0;
    return true;
}

SolveResult solveCamera(const TrackSet& set, const SolveOptions& options)
{
    SolveResult result;
    result.cameras.assign(size_t(std::max(0, set.frames)), {});
    const auto progress = [&](int percent) {
        if (options.progress)
            options.progress(percent);
    };
    const auto cancelled = [&] { return options.cancel && options.cancel->load(); };
    const auto done = [&](SolveStatus status) {
        result.status = cancelled() ? SolveStatus::Cancelled : status;
        return result;
    };
    progress(0);
    if (set.frames < 2 || set.width <= 0 || set.tracks.size() < size_t(kMinCommon))
        return done(SolveStatus::TooFewPoints);
    const std::vector<int> keys = selectKeyframes(set);
    bool enough = false;
    for (size_t i = 0; i + 1 < keys.size(); ++i)
        enough = enough || int(commonTracks(set, keys[i], keys[i + 1]).size()) >= kMinCommon;
    if (!enough)
        return done(SolveStatus::TooFewPoints);

    const double given = options.focalPx > 0 ? options.focalPx : set.width / (2 * std::tan(30 * kDegree));
    std::vector<double> focals {given};
    if (options.refineFocal) {
        for (double angle : {36.0, 55.0, 80.0}) {
            const double f = set.width / (2 * std::tan(angle / 2 * kDegree));
            if (std::abs(f / given - 1) > 0.12)
                focals.push_back(f);
        }
    }

    Attempt turn, full;
    for (size_t i = 0; i < focals.size() && !cancelled(); ++i) {
        const Attempt a = reconstructRotation(set, keys, focals[i], options);
        if (score(a, keys) < score(turn, keys))
            turn = a;
        progress(int(5 + 25 * (i + 1) / focals.size()));
    }
    const double unit = std::max(0.5, set.width / 960.0);
    // Nothing but a turn explains the shot: no need to look for a moving camera.
    const bool clearlyTurn = turn.ok && turn.error < 0.25 * unit;
    for (size_t i = 0; i < focals.size() && !cancelled() && !clearlyTurn; ++i) {
        const Attempt a = reconstruct(set, keys, focals[i], options);
        if (score(a, keys) < score(full, keys))
            full = a;
        progress(int(30 + 55 * (i + 1) / focals.size()));
        if (full.ok && full.error < 0.3 * unit && i > 0)
            break;
    }
    if (cancelled())
        return done(SolveStatus::Cancelled);

    const bool moved = full.ok && full.parallax > 0.8 * kDegree && full.error < 3 * unit;
    const bool turned = turn.ok
        && (turn.error < 0.55 * unit || (moved && turn.error < 1.35 * full.error)
            || (!moved && turn.error < 1.5 * unit));
    Attempt* chosen = turned ? &turn : moved ? &full : nullptr;
    if (!chosen)
        return done(full.ok && full.parallax <= 0.8 * kDegree ? SolveStatus::TooLittleParallax
                                                              : SolveStatus::Failed);

    Recon rc(set);
    rc.cancel = options.cancel;
    rc.rotationOnly = turned;
    rc.f = chosen->f;
    rc.k1 = chosen->k1;
    rc.cams = chosen->cams;
    rc.pts = chosen->pts;
    rc.has = chosen->has;
    rc.bad = chosen->bad;

    // Without a turn of a few degrees the focal length and the depth of the scene cannot be told
    // apart; keep the lens the user gave.
    if (options.refineFocal && chosen->rotation < 3 * kDegree) {
        result.focalUncertain = true;
        SolveOptions fixed = options;
        fixed.refineFocal = false;
        fixed.focalPx = given;
        Attempt again = turned ? reconstructRotation(set, keys, given, fixed)
                               : reconstruct(set, keys, given, fixed);
        if (again.ok && again.error < std::max(1.5 * chosen->error, 0.8 * unit)) {
            rc.f = again.f;
            rc.k1 = again.k1;
            rc.cams = again.cams;
            rc.pts = again.pts;
            rc.has = again.has;
            rc.bad = again.bad;
        }
    }
    progress(90);
    completeFrames(rc, keys, options);
    if (cancelled())
        return done(SolveStatus::Cancelled);

    double sum = 0;
    int count = 0;
    for (size_t i = 0; i < set.tracks.size(); ++i) {
        if (rc.bad[i]) {
            result.rejected.push_back(set.tracks[i].id);
            continue;
        }
        if (!rc.has[i])
            continue;
        double squares = 0;
        int seen = 0;
        for (int fr = set.tracks[i].first; fr < set.tracks[i].end() && fr < set.frames; ++fr) {
            if (!rc.cams[size_t(fr)].valid)
                continue;
            const double e = rc.errorAt(i, fr);
            squares += e * e;
            sum += std::min(e, 20 * rc.unit);
            ++seen;
            ++count;
        }
        if (seen)
            result.points.push_back({set.tracks[i].id, rc.pts[i], std::sqrt(squares / seen)});
    }
    const auto solved = std::count_if(rc.cams.begin(), rc.cams.end(), [](const CameraPose& c) { return c.valid; });
    if (!count || result.points.size() < 8 || solved < set.frames / 2)
        return done(SolveStatus::Failed);
    result.averageError = sum / count;
    result.focalPx = rc.f;
    result.k1 = rc.k1;
    result.cameras = rc.cams;
    progress(100);
    return done(turned ? SolveStatus::RotationOnly : SolveStatus::Ok);
}

} // namespace kk::camtrack
