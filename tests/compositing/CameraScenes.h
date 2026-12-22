// SPDX-License-Identifier: GPL-3.0-or-later
// Synthetic shots with an exactly known camera for the Camera Tracker tests, in the coordinates
// of the 3D nodes (Y up, the camera looks along minus Z, T * Rz * Ry * Rx).
#pragma once

#include "compositing/tracking/camera/CameraData.h"

#include <cmath>
#include <numbers>
#include <random>

namespace kk::test {

using camtrack::M3;
using camtrack::V3;

constexpr int kShotFrames = 40;

struct ShotCamera
{
    V3 position;
    V3 degrees;
};

enum class Motion { Dolly, Orbit, Handheld, Pan };

inline ShotCamera shotCamera(Motion m, int frame)
{
    const double t = double(frame) / (kShotFrames - 1);
    const double deg = std::numbers::pi / 180;
    switch (m) {
    case Motion::Dolly:
        return {{0.5 * t, 0.05 * t, 3.4 - 1.2 * t}, {-3, 7 * t, 0}};
    case Motion::Orbit: {
        const double a = -18 + 36 * t;
        return {{3 * std::sin(a * deg), 0.35, 3 * std::cos(a * deg)}, {-6, a, 0}};
    }
    case Motion::Handheld:
        return {{-0.45 + 0.9 * t + 0.03 * std::sin(17 * t), 0.05 * std::sin(11 * t), 3 - 0.35 * t},
            {-4 + 0.8 * std::sin(13 * t), -4 + 8 * t + 0.6 * std::sin(19 * t), 0.7 * std::sin(9 * t)}};
    case Motion::Pan:
        return {{0, 0, 3}, {-2 + 4 * t, -12 + 24 * t, 0}};
    }
    return {};
}

/// Camera axes -> scene.
inline M3 rotationOf(const V3& degrees)
{
    const double d = std::numbers::pi / 180;
    return camtrack::rodrigues({0, 0, degrees.z * d}) * camtrack::rodrigues({0, degrees.y * d, 0})
        * camtrack::rodrigues({degrees.x * d, 0, 0});
}

/// Where the scene point @p x is in the picture (pixels, top-left = 0, 0); false when behind.
inline bool seen(const ShotCamera& c, V3 x, double focalPx, double k1, int width, int height,
    double& px, double& py)
{
    const V3 q = rotationOf(c.degrees).t() * (x - c.position);
    if (q.z >= -0.05)
        return false;
    const double u = q.x / -q.z, v = -q.y / -q.z;
    const double s = 1 + k1 * (u * u + v * v);
    px = focalPx * s * u + width / 2.0;
    py = focalPx * s * v + height / 2.0;
    return true;
}

struct SyntheticOptions
{
    double angleOfView = 55;
    double k1 = 0;
    double noise = 0.15; ///< pixels, standard deviation
    double outliers = 0; ///< part of the tracks that wander off
    double moving = 0; ///< part of the points that move on their own
    int width = 960, height = 540;
    int points = 260;
};

inline double focalOf(double angleOfView, int width)
{
    return width / (2 * std::tan(angleOfView * std::numbers::pi / 360));
}

inline camtrack::TrackSet syntheticTracks(Motion m, const SyntheticOptions& o = {})
{
    std::mt19937 rng(11);
    std::uniform_real_distribution<double> unit(0, 1);
    std::normal_distribution<double> noise(0, o.noise > 0 ? o.noise : 1e-9);
    const double f = focalOf(o.angleOfView, o.width);
    camtrack::TrackSet set;
    set.width = o.width;
    set.height = o.height;
    set.frames = kShotFrames;
    for (int i = 0; i < o.points; ++i) {
        // A floor, a back wall and things in between.
        V3 x;
        const double pick = unit(rng);
        if (pick < 0.3)
            x = {-2 + 4 * unit(rng), -0.7, -1.5 + 2.5 * unit(rng)};
        else if (pick < 0.55)
            x = {-2.5 + 5 * unit(rng), -0.7 + 2 * unit(rng), -2.2};
        else
            x = {-1.6 + 3.2 * unit(rng), -0.7 + 1.5 * unit(rng), -1.8 + 2.4 * unit(rng)};
        const bool moves = unit(rng) < o.moving;
        const bool wanders = unit(rng) < o.outliers;
        V3 drift;
        camtrack::Track t;
        t.id = i;
        double wx = 0, wy = 0;
        for (int fr = 0; fr < set.frames; ++fr) {
            double px = 0, py = 0;
            const bool in = seen(shotCamera(m, fr), x + drift, f, o.k1, o.width, o.height, px, py)
                && px > 4 && py > 4 && px < o.width - 4 && py < o.height - 4;
            if (moves)
                drift = drift + V3 {0.012, 0.004, 0};
            if (!in) {
                if (t.length() >= 8)
                    break;
                t.xy.clear();
                continue;
            }
            if (wanders && fr > 5) {
                wx += 3 * (unit(rng) - 0.3);
                wy += 3 * (unit(rng) - 0.5);
            }
            if (t.xy.empty())
                t.first = fr;
            t.xy.push_back(float(px + wx + noise(rng)));
            t.xy.push_back(float(py + wy + noise(rng)));
        }
        if (t.length() >= 8)
            set.tracks.push_back(std::move(t));
    }
    return set;
}

struct PoseErrors
{
    double degrees = 0; ///< worst turn error, relative to the first frame
    double position = 0; ///< worst position error over the length of the true path, after scaling
    int frames = 0;
};

/// The solved camera against the truth, free of the solver's own origin, axes and scale.
inline PoseErrors poseErrors(const camtrack::CameraData& data, Motion m)
{
    const camtrack::SceneMapping map(data);
    const camtrack::ScenePose first = map.pose(0);
    const ShotCamera true0 = shotCamera(m, 0);
    const M3 r0 = rotationOf(first.degrees), t0 = rotationOf(true0.degrees);
    std::vector<V3> got, want;
    PoseErrors out;
    for (int fr = 0; fr < data.tracks.frames; ++fr) {
        if (!data.solve.cameras[size_t(fr)].valid)
            continue;
        ++out.frames;
        const camtrack::ScenePose p = map.pose(fr);
        const ShotCamera truth = shotCamera(m, fr);
        const M3 rel = r0.t() * rotationOf(p.degrees), trueRel = t0.t() * rotationOf(truth.degrees);
        out.degrees = std::max(out.degrees,
            camtrack::rotationAngle(rel.t() * trueRel) * 180 / std::numbers::pi);
        got.push_back(r0.t() * (p.position - first.position));
        want.push_back(t0.t() * (truth.position - true0.position));
    }
    double num = 0, den = 0, length = 0;
    for (size_t i = 0; i < got.size(); ++i) {
        num += camtrack::dot(got[i], want[i]);
        den += camtrack::dot(got[i], got[i]);
        length = std::max(length, camtrack::norm(want[i]));
    }
    if (length > 1e-9 && den > 0) {
        for (size_t i = 0; i < got.size(); ++i)
            out.position = std::max(out.position, camtrack::norm((num / den) * got[i] - want[i]) / length);
    }
    return out;
}

} // namespace kk::test
