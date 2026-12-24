// SPDX-License-Identifier: GPL-3.0-or-later
// MoreFx — De-Hummer, Multiband Compressor, Modulation and Stereo Fixer (spec 386): 48 kHz
// stereo, sample by sample (any block size gives the same samples), no allocation while running,
// no delay to make up for. Each leaves the sound untouched at its default settings.
#pragma once

#include "core/TimelineData.h"
#include "render/Biquad.h"

#include <array>
#include <cstdint>
#include <vector>

namespace kk::dsp {

inline constexpr int kMaxHumHarmonics = 8;

/// De-Hummer: narrow cuts at the mains frequency and its harmonics.
struct DeHummerSettings
{
    double frequencyHz = 50.0;
    int harmonics = 4;
    double amountPercent = 0.0; ///< 0 = off, 100 = 48 dB deep
    [[nodiscard]] static DeHummerSettings from(const ParamSet& p);
    [[nodiscard]] bool active() const { return amountPercent > 0.0; }
    /// The cut of harmonic @p n (1 = the mains frequency).
    [[nodiscard]] BiquadCoeffs notch(int n) const;
    /// Gain (dB) of the whole filter at @p hz (the Inspector's curve).
    [[nodiscard]] double responseDb(double hz) const;
};

class DeHummer
{
public:
    void configure(const DeHummerSettings& s);
    void reset();
    void process(float* io, int frames);

private:
    DeHummerSettings m_s;
    std::array<BiquadCoeffs, kMaxHumHarmonics> m_c {};
    std::array<std::array<BiquadState, 2>, kMaxHumHarmonics> m_z {};
};

/// Multiband Compressor: three bands (Linkwitz-Riley crossovers that add up flat), each with
/// its own threshold, ratio and makeup gain.
struct MultibandSettings
{
    struct Band
    {
        double thresholdDb = 0.0; ///< 0 = never reached
        double ratio = 4.0;
        double makeupDb = 0.0;
    };
    double lowHz = 200.0;
    double highHz = 3000.0;
    double attackMs = 10.0;
    double releaseMs = 150.0;
    std::array<Band, 3> bands {};
    [[nodiscard]] static MultibandSettings from(const ParamSet& p);
    [[nodiscard]] bool active() const;
    /// The static level (dB) band @p band gives for a steady level of @p inDb.
    [[nodiscard]] double outputDb(int band, double inDb) const;
};

class MultibandCompressor
{
public:
    void configure(const MultibandSettings& s);
    void reset();
    void process(float* io, int frames);
    /// Strongest gain reduction of @p band (dB, >= 0) in the last block.
    [[nodiscard]] double reductionDb(int band) const { return m_reduction[size_t(band)]; }

private:
    /// Two second-order sections in a row for each channel.
    struct Lr4
    {
        BiquadCoeffs c;
        BiquadState z[2][2];
        double run(int ch, double x) { return z[1][ch].process(c, z[0][ch].process(c, x)); }
    };
    MultibandSettings m_s;
    Lr4 m_lowLp, m_lowHp, m_highLp, m_highHp;
    Lr4 m_alignLp, m_alignHp; ///< the low band passes the upper crossover too (same phase)
    std::array<double, 3> m_env {}; ///< gain reduction of each band (dB)
    std::array<double, 3> m_reduction {};
    bool m_running = false;
};

enum class ModulationMode { Tremolo, AutoPan, Vibrato };

/// Modulation: a slow wave moves the level (Tremolo), the balance (Auto Pan) or the pitch
/// (Vibrato).
struct ModulationSettings
{
    ModulationMode mode = ModulationMode::Tremolo;
    double rateHz = 5.0;
    double depthPercent = 0.0;
    [[nodiscard]] static ModulationSettings from(const ParamSet& p);
};

class Modulation
{
public:
    void configure(const ModulationSettings& s);
    void reset();
    void process(float* io, int frames);

private:
    ModulationSettings m_s;
    double m_phase = 0.0; ///< cycles since the reset
    std::vector<float> m_line; ///< the vibrato's delay line (stereo)
    int m_write = 0;
};

enum class StereoFixMode { Stereo, Swap, Left, Right, Mono };

/// Stereo Fixer: repairs how the two channels of a recording are used, and their balance.
struct StereoFixSettings
{
    StereoFixMode mode = StereoFixMode::Stereo;
    double balancePercent = 0.0; ///< -100 (left only) ... +100 (right only)
    [[nodiscard]] static StereoFixSettings from(const ParamSet& p);
    void process(float* io, int frames) const;
};

} // namespace kk::dsp
