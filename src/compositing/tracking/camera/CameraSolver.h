// SPDX-License-Identifier: GPL-3.0-or-later
// CameraSolver — from 2D feature tracks to the camera's motion (structure from motion). Our own
// solver, no external library; docs/notes/camera-tracker.md says why.
//
// Learned from Blender's libmv (intern/libmv/libmv/simple_pipeline, GPL-2.0-or-later / MIT), no
// code copied: a pair of well separated keyframes starts the reconstruction (keyframe_selection.cc
// compares a homography with a fundamental matrix; here the pair's motion left over after the
// best pure rotation plays that part), pipeline.cc alternates intersecting points and resecting
// cameras with a bundle adjustment in between and resects every frame at the end, and
// modal_solver.cc treats a tripod shot as its own rotation-only problem.
//
// Camera convention inside the solver: x right, y down, z forward; a scene point X is seen at
// camera coordinates R X + t; pixels are f * d(p) + centre with p = (x / z, y / z) and the radial
// distortion d(p) = 1 + k1 |p|^2. Pure functions, no Qt widgets, thread safe.
#pragma once

#include "compositing/tracking/camera/CameraMath.h"

#include <atomic>
#include <functional>
#include <vector>

namespace kk::camtrack {

/// One feature followed through consecutive frames.
struct Track
{
    int id = 0;
    int first = 0; ///< frame of the first position
    /// x, y per frame, pixels of the analysis picture (top-left of the picture = 0, 0).
    std::vector<float> xy;
    [[nodiscard]] int length() const { return int(xy.size() / 2); }
    [[nodiscard]] int end() const { return first + length(); } ///< one past the last frame
    [[nodiscard]] bool covers(int frame) const { return frame >= first && frame < end(); }
    friend bool operator==(const Track&, const Track&) = default;
};

struct TrackSet
{
    int width = 0, height = 0; ///< analysis picture
    int frames = 0;
    std::vector<Track> tracks;
    friend bool operator==(const TrackSet&, const TrackSet&) = default;
};

struct SolveOptions
{
    double focalPx = 0; ///< known / starting focal length in analysis pixels (0 = guess)
    double k1 = 0; ///< known / starting lens distortion
    bool refineFocal = true;
    bool refineK1 = false;
    const std::atomic_bool* cancel = nullptr;
    std::function<void(int percent)> progress;
};

enum class SolveStatus {
    None,
    Ok, ///< full camera motion and a point cloud
    RotationOnly, ///< a tripod pan (or a camera that stands still): rotation only
    TooFewPoints,
    TooLittleParallax,
    Failed,
    Cancelled
};

struct CameraPose
{
    bool valid = false;
    M3 r; ///< world -> camera
    V3 t;
    [[nodiscard]] V3 centre() const { return -(r.t() * t); }
    friend bool operator==(const CameraPose&, const CameraPose&) = default;
};

struct SolvedPoint
{
    int trackId = 0;
    V3 position;
    double error = 0; ///< RMS reprojection error, analysis pixels
    friend bool operator==(const SolvedPoint&, const SolvedPoint&) = default;
};

struct SolveResult
{
    SolveStatus status = SolveStatus::None;
    double focalPx = 0;
    double k1 = 0;
    double averageError = 0; ///< mean reprojection error, analysis pixels
    bool focalUncertain = false; ///< the motion cannot tell the focal length; the given one was kept
    std::vector<CameraPose> cameras; ///< one per frame
    std::vector<SolvedPoint> points; ///< one per track that was kept
    std::vector<int> rejected; ///< track ids left out as bad (moving objects, mistakes)
    [[nodiscard]] bool ok() const { return status == SolveStatus::Ok || status == SolveStatus::RotationOnly; }
    friend bool operator==(const SolveResult&, const SolveResult&) = default;
};

[[nodiscard]] SolveResult solveCamera(const TrackSet& set, const SolveOptions& options);

/// Where @p x is seen by @p pose, pixels of a picture @p width x @p height; false behind it.
[[nodiscard]] bool projectPoint(const CameraPose& pose, V3 x, double focalPx, double k1, int width,
    int height, double& px, double& py);

} // namespace kk::camtrack
