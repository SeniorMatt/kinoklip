// SPDX-License-Identifier: GPL-3.0-or-later
// MixLevels — the meter readings of one AudioMixer::mix() call (per track, per bus, output)
// and MeterFrame, the time-stamped copy the playback engine hands to the meters.
#pragma once

#include "render/Spectrum.h"

#include <QtGlobal>

#include <array>
#include <cstdint>

namespace kk {

/// Peak level of one mixer channel over a mix block.
struct ChannelLevel
{
    quint64 id = 0; ///< TrackData::id or BusData::id
    float peak[2] = {0.0f, 0.0f}; ///< linear sample peak per side (post fader)
    float gainReductionDb = 0.0f; ///< dynamics reduction at the end of the block (>= 0)
    bool mono = false; ///< mono channel: both sides hold the louder side's peak (the bar shows peak[0])
};

/// Fixed-capacity list of channel levels (no allocation in the audio path).
template<int Capacity>
struct LevelList
{
    std::array<ChannelLevel, Capacity> items {};
    int count = 0;

    void clear() { count = 0; }
    /// Appends (silently drops entries beyond the capacity).
    ChannelLevel* add()
    {
        if (count >= Capacity)
            return nullptr;
        items[size_t(count)] = ChannelLevel {};
        return &items[size_t(count++)];
    }
    /// The entry with @p id, or nullptr.
    [[nodiscard]] const ChannelLevel* find(quint64 id) const
    {
        for (int i = 0; i < count; ++i) {
            if (items[size_t(i)].id == id)
                return &items[size_t(i)];
        }
        return nullptr;
    }
};

/// Most audio tracks / buses metered (more are mixed but not metered).
inline constexpr int kMaxMeteredTracks = 64;
inline constexpr int kMaxMeteredBuses = 16;

/// Meter readings of one mix() call of the master mixer (AudioMixer::setLevels()).
struct MixLevels
{
    LevelList<kMaxMeteredTracks> tracks;
    LevelList<kMaxMeteredBuses> buses;
    float output[2] = {0.0f, 0.0f}; ///< linear peak of what the mixer returned (stereo monitor)
    /// 5.1 / 7.1 master bus: peaks of the six or eight channels (L R C LFE Ls Rs, or L R C LFE
    /// Lb Rb Ls Rs) before the monitor downmix; `surround` is false for mono and stereo.
    bool surround = false;
    int surroundChannels = 0; ///< 6 or 8 while `surround`
    float outputSurround[8] = {};
    bool monoOutput = false; ///< mono master bus: output[0] == output[1], one bar

    /// Clears for the next block.
    void clear()
    {
        tracks.clear();
        buses.clear();
        output[0] = output[1] = 0.0f;
        surround = false;
        surroundChannels = 0;
        monoOutput = false;
        for (float& p : outputSurround)
            p = 0.0f;
    }
    /// Merges @p other in (the larger peak per entry; entries missing here are added).
    void merge(const MixLevels& other);
};

/// What the meters show for the audio heard at one moment: the levels of one mix block of
/// the playback engine plus the loudness of the output up to that block.
struct MeterFrame
{
    int64_t sample = -1; ///< timeline sample (48 kHz) at the start of the block; -1 = none
    MixLevels levels;
    double momentaryLufs = -200.0;
    double shortTermLufs = -200.0;
    double integratedLufs = -200.0;
    double loudnessRange = 0.0; ///< LRA since the last loudness reset (LU)
    double truePeakDb = -200.0; ///< of this block (dBTP)
    double truePeakMaxDb = -200.0; ///< since the last loudness reset (dBTP)
    // Analysers of the main mix, or of the strip chosen with AudioFeeder::setSpectrumSource()
    // (spec 141); filled for every block of normal-speed playback.
    bool hasAnalysis = false;
    std::array<float, dsp::kSpectrumBands> spectrumDb {}; ///< dBFS per display band
    float correlation = 0.0f; ///< -1 .. +1, of the main mix
    std::array<float, 2 * dsp::kGoniometerPoints> gonio {}; ///< (x, y) pairs of the main mix
};

} // namespace kk
