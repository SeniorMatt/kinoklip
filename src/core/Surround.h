// SPDX-License-Identifier: GPL-3.0-or-later
// Surround — the 5.1 bus format, the per-track surround panner and the stereo downmix.
//
// Design follows open-source editors, not their code: like Ardour (GPL) every route has one
// panner whose position lives "in the room" (x, y) instead of a single left/right value, and
// the sum of all routes is the master bus; like FFmpeg / MLT (GPL, swresample's ITU-R BS.775
// matrix) the 5.1 -> stereo downmix is L + 0.707 C + 0.707 Ls, R + 0.707 C + 0.707 Rs with
// the LFE dropped. The room-panner itself is a plain equal-power law (Fairlight-like), see
// surroundGains().
#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <numbers>

namespace kk {

/// Channel format of the timeline's master bus (MixerData::format).
enum class BusFormat { Stereo = 0, Surround51 = 1 };

/// Channels of @p format.
[[nodiscard]] inline constexpr int busChannels(BusFormat format)
{
    return format == BusFormat::Surround51 ? 6 : 2;
}

/// Channel order of a 5.1 buffer (FFmpeg's "5.1" layout: FL FR FC LFE SL SR).
enum SurroundChannel { kSurL = 0, kSurR, kSurC, kSurLfe, kSurLs, kSurRs, kSurroundChannels };

/// Surround panner of one track (TrackMix::surround). Used only while the master bus is 5.1.
struct SurroundPan
{
    double x = 0.0; ///< -1 = hard left, 0 = middle, +1 = hard right
    double y = 1.0; ///< +1 = front wall, -1 = rear wall
    double lfe = 0.0; ///< send to the LFE channel, 0 .. 1 (linear)

    friend bool operator==(const SurroundPan&, const SurroundPan&) = default;
};

namespace surround {

/// Gains of one point source at (@p x, @p y) in the 5.1 room, order L R C LFE Ls Rs (LFE is
/// 0: it is the track's own send). Equal power: the squares of the five speaker gains always
/// sum to 1. Front wall: L - C - R, rear wall: Ls - Rs, y crossfades front and rear.
/// Centre front = C only, hard left front = L only, y = -1 = rear = Ls / Rs only.
inline void gains(double x, double y, float out[kSurroundChannels])
{
    x = std::clamp(x, -1.0, 1.0);
    y = std::clamp(y, -1.0, 1.0);
    const double quarter = std::numbers::pi / 2.0;
    // Front / rear weights (equal power).
    const double rearAngle = (1.0 - y) / 2.0 * quarter;
    const double front = std::cos(rearAngle), rear = std::sin(rearAngle);
    // Front: left -> centre -> right across the wall.
    double l = 0.0, c = 0.0, r = 0.0;
    if (x <= 0.0) {
        const double t = (x + 1.0) * quarter;
        l = std::cos(t);
        c = std::sin(t);
    } else {
        const double t = x * quarter;
        c = std::cos(t);
        r = std::sin(t);
    }
    // Rear: left -> right between the two surrounds.
    const double rt = (x + 1.0) / 2.0 * quarter;
    out[kSurL] = float(front * l);
    out[kSurC] = float(front * c);
    out[kSurR] = float(front * r);
    out[kSurLfe] = 0.0f;
    out[kSurLs] = float(rear * std::cos(rt));
    out[kSurRs] = float(rear * std::sin(rt));
}

/// Gains for the left / right channel of a stereo source placed with @p pan: the two sides
/// are spread around the position (spread 1 - |x|), so a centred stereo track keeps its
/// image on L / R and a track panned hard to one side collapses to a point there. @p mono
/// tracks put both sides on the position.
inline void stereoGains(const SurroundPan& pan, bool mono, float left[kSurroundChannels],
    float right[kSurroundChannels])
{
    const double spread = mono ? 0.0 : 1.0 - std::abs(std::clamp(pan.x, -1.0, 1.0));
    gains(pan.x - spread, pan.y, left);
    gains(pan.x + spread, pan.y, right);
    if (mono) {
        // Both input sides carry the same signal and land on one spot: halve each so the
        // sum has the level of one stereo channel (as the stereo mix of a mono track).
        for (int c = 0; c < kSurroundChannels; ++c) {
            left[c] *= 0.5f;
            right[c] *= 0.5f;
        }
    }
}

/// ITU-R BS.775 downmix of @p frames interleaved 5.1 frames to interleaved stereo.
inline void downmixToStereo(const float* in6, float* out2, int frames)
{
    constexpr float k = 0.70710678f;
    for (int i = 0; i < frames; ++i) {
        const float* f = in6 + size_t(i) * kSurroundChannels;
        out2[size_t(i) * 2] = f[kSurL] + k * f[kSurC] + k * f[kSurLs];
        out2[size_t(i) * 2 + 1] = f[kSurR] + k * f[kSurC] + k * f[kSurRs];
    }
}

} // namespace surround
} // namespace kk
