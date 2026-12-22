// SPDX-License-Identifier: GPL-3.0-or-later
// Surround — the bus formats (mono, stereo, 5.1, 7.1), the per-track surround panner and the stereo downmix.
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
enum class BusFormat { Stereo = 0, Surround51 = 1, Surround71 = 2, Mono = 3 };

/// Channels of @p format.
[[nodiscard]] inline constexpr int busChannels(BusFormat format)
{
    switch (format) {
    case BusFormat::Mono:
        return 1;
    case BusFormat::Surround51:
        return 6;
    case BusFormat::Surround71:
        return 8;
    case BusFormat::Stereo:
        break;
    }
    return 2;
}

/// True for the formats whose tracks are panned in a room (5.1, 7.1).
[[nodiscard]] inline constexpr bool isSurround(BusFormat format)
{
    return busChannels(format) > 2;
}

/// Most channels a bus can have.
inline constexpr int kMaxBusChannels = 8;

/// Channel order of a 5.1 buffer (FFmpeg's "5.1" layout: FL FR FC LFE SL SR).
enum SurroundChannel { kSurL = 0, kSurR, kSurC, kSurLfe, kSurLs, kSurRs, kSurroundChannels };

/// Channel order of a 7.1 buffer (FFmpeg's "7.1" layout: FL FR FC LFE BL BR SL SR, that is
/// L R C LFE Lb Rb Ls Rs). The first four are those of 5.1; Lb / Rb are the rear speakers and
/// Ls / Rs the side ones.
enum Surround71Channel { k71Lb = 4, k71Rb, k71Ls, k71Rs, k71Channels };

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

/// gains() of the 7.1 room, order L R C LFE Lb Rb Ls Rs: front wall L - C - R at y = +1, the side
/// speakers Ls - Rs in the middle (y = 0), the rear speakers Lb - Rb on the back wall (y = -1).
/// y crossfades the two neighbouring rows, x the speakers of a row; equal power everywhere.
inline void gains71(double x, double y, float out[k71Channels])
{
    x = std::clamp(x, -1.0, 1.0);
    y = std::clamp(y, -1.0, 1.0);
    const double quarter = std::numbers::pi / 2.0;
    double front = 0.0, side = 0.0, rear = 0.0;
    if (y >= 0.0) {
        front = std::cos((1.0 - y) * quarter);
        side = std::sin((1.0 - y) * quarter);
    } else {
        side = std::cos(-y * quarter);
        rear = std::sin(-y * quarter);
    }
    double l = 0.0, c = 0.0, r = 0.0;
    if (x <= 0.0) {
        l = std::cos((x + 1.0) * quarter);
        c = std::sin((x + 1.0) * quarter);
    } else {
        c = std::cos(x * quarter);
        r = std::sin(x * quarter);
    }
    const double pl = std::cos((x + 1.0) / 2.0 * quarter), pr = std::sin((x + 1.0) / 2.0 * quarter);
    out[kSurL] = float(front * l);
    out[kSurC] = float(front * c);
    out[kSurR] = float(front * r);
    out[kSurLfe] = 0.0f;
    out[k71Ls] = float(side * pl);
    out[k71Rs] = float(side * pr);
    out[k71Lb] = float(rear * pl);
    out[k71Rb] = float(rear * pr);
}

/// Gains for the left / right channel of a stereo source placed with @p pan: the two sides
/// are spread around the position (spread 1 - |x|), so a centred stereo track keeps its
/// image on L / R and a track panned hard to one side collapses to a point there. @p mono
/// tracks put both sides on the position. @p left / @p right take @p channels values (6 or 8).
inline void stereoGains(const SurroundPan& pan, bool mono, float* left, float* right,
    int channels = kSurroundChannels)
{
    const double spread = mono ? 0.0 : 1.0 - std::abs(std::clamp(pan.x, -1.0, 1.0));
    if (channels == k71Channels) {
        gains71(pan.x - spread, pan.y, left);
        gains71(pan.x + spread, pan.y, right);
    } else {
        gains(pan.x - spread, pan.y, left);
        gains(pan.x + spread, pan.y, right);
    }
    if (mono) {
        // Both input sides carry the same signal and land on one spot: halve each so the
        // sum has the level of one stereo channel (as the stereo mix of a mono track).
        for (int c = 0; c < channels; ++c) {
            left[c] *= 0.5f;
            right[c] *= 0.5f;
        }
    }
}

/// ITU-R BS.775 downmix of @p frames interleaved 5.1 (@p channels 6) or 7.1 (8) frames to
/// interleaved stereo: the centre and every surround speaker of a side at -3 dB, no LFE.
inline void downmixToStereo(const float* in, float* out2, int frames, int channels = kSurroundChannels)
{
    constexpr float k = 0.70710678f;
    if (channels == k71Channels) {
        for (int i = 0; i < frames; ++i) {
            const float* f = in + size_t(i) * k71Channels;
            out2[size_t(i) * 2] = f[kSurL] + k * f[kSurC] + k * f[k71Ls] + k * f[k71Lb];
            out2[size_t(i) * 2 + 1] = f[kSurR] + k * f[kSurC] + k * f[k71Rs] + k * f[k71Rb];
        }
        return;
    }
    for (int i = 0; i < frames; ++i) {
        const float* f = in + size_t(i) * kSurroundChannels;
        out2[size_t(i) * 2] = f[kSurL] + k * f[kSurC] + k * f[kSurLs];
        out2[size_t(i) * 2 + 1] = f[kSurR] + k * f[kSurC] + k * f[kSurRs];
    }
}

/// Speaker name of channel @p channel of a bus with @p channels channels (6 or 8).
[[nodiscard]] inline const char* channelName(int channels, int channel)
{
    static constexpr const char* five[] = {"L", "R", "C", "LFE", "Ls", "Rs"};
    static constexpr const char* seven[] = {"L", "R", "C", "LFE", "Lb", "Rb", "Ls", "Rs"};
    if (channel < 0 || channel >= channels)
        return "";
    return channels == k71Channels ? seven[channel] : five[channel];
}

} // namespace surround
} // namespace kk
