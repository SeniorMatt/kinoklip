// SPDX-License-Identifier: GPL-3.0-or-later
// MoreFx — processors and their parameter reading.
#include "render/MoreFx.h"

#include "core/AudioEffectKeys.h"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace kk::dsp {

namespace {

constexpr double kRate = 48000.0;
constexpr double kHumQ = 30.0; ///< narrow: the voice and music beside the hum stay
constexpr double kHumDepthDb = 48.0;
constexpr double kButterworth = 0.70710678;
constexpr double kVibratoMs = 3.0; ///< the longest delay of the vibrato
constexpr int kLine = 512; ///< frames, more than kVibratoMs

double get(const ParamSet& p, const char* key, double def, double lo, double hi)
{
    return std::clamp(p.value(QLatin1String(key), 0, def), lo, hi);
}

QString choiceOf(const ParamSet& p, const char* key, const char* def)
{
    return p.staticValue(QLatin1String(key), QLatin1String(def)).toString();
}

} // namespace

// ---- De-Hummer ----

DeHummerSettings DeHummerSettings::from(const ParamSet& p)
{
    namespace k = afxkeys;
    DeHummerSettings s;
    s.frequencyHz = get(p, k::FrequencyHz, 50, 20, 500);
    s.harmonics = int(std::lround(get(p, k::Harmonics, 4, 1, kMaxHumHarmonics)));
    s.amountPercent = get(p, k::DeAmount, 0, 0, 100);
    return s;
}

BiquadCoeffs DeHummerSettings::notch(int n) const
{
    const double gain = -kHumDepthDb * amountPercent / 100.0;
    // The width stays the same in Hz for every harmonic.
    return designBand(EqBandType::Bell, frequencyHz * n, gain, kHumQ * std::sqrt(double(n)), kRate);
}

double DeHummerSettings::responseDb(double hz) const
{
    double db = 0.0;
    for (int n = 1; active() && n <= harmonics; ++n)
        db += magnitudeDb(notch(n), hz, kRate);
    return db;
}

void DeHummer::configure(const DeHummerSettings& s)
{
    if (s.frequencyHz == m_s.frequencyHz && s.harmonics == m_s.harmonics
        && s.amountPercent == m_s.amountPercent)
        return;
    m_s = s;
    for (int n = 0; n < kMaxHumHarmonics; ++n)
        m_c[size_t(n)] = s.notch(n + 1);
    if (!s.active())
        reset();
}

void DeHummer::reset()
{
    m_z = {};
}

void DeHummer::process(float* io, int frames)
{
    if (!m_s.active())
        return;
    for (int i = 0; i < frames; ++i) {
        for (int ch = 0; ch < 2; ++ch) {
            double x = io[i * 2 + ch];
            for (int n = 0; n < m_s.harmonics; ++n)
                x = m_z[size_t(n)][size_t(ch)].process(m_c[size_t(n)], x);
            io[i * 2 + ch] = float(x);
        }
    }
}

// ---- Multiband Compressor ----

MultibandSettings MultibandSettings::from(const ParamSet& p)
{
    namespace k = afxkeys;
    MultibandSettings s;
    s.lowHz = get(p, k::LowCrossHz, 200, 40, 1000);
    s.highHz = get(p, k::HighCrossHz, 3000, 1200, 12000);
    s.attackMs = get(p, k::AttackMs, 10, 0.1, 200);
    s.releaseMs = get(p, k::ReleaseMs, 150, 5, 2000);
    const char* const thresholds[] = {k::LowThreshDb, k::MidThreshDb, k::HighThreshDb};
    const char* const ratios[] = {k::LowRatio, k::MidRatio, k::HighRatio};
    const char* const makeups[] = {k::LowGainDb, k::MidGainDb, k::HighGainDb};
    for (size_t b = 0; b < 3; ++b) {
        s.bands[b].thresholdDb = get(p, thresholds[b], 0, -60, 0);
        s.bands[b].ratio = get(p, ratios[b], 4, 1, 20);
        s.bands[b].makeupDb = get(p, makeups[b], 0, -24, 24);
    }
    return s;
}

bool MultibandSettings::active() const
{
    return std::any_of(bands.begin(), bands.end(), [](const Band& b) {
        return (b.thresholdDb < 0.0 && b.ratio > 1.0) || b.makeupDb != 0.0;
    });
}

double MultibandSettings::outputDb(int band, double inDb) const
{
    const Band& b = bands[size_t(band)];
    const double over = std::max(0.0, inDb - b.thresholdDb);
    return inDb - over * (1.0 - 1.0 / b.ratio) + b.makeupDb;
}

void MultibandCompressor::configure(const MultibandSettings& s)
{
    m_s = s;
    auto design = [](EqBandType type, double hz) {
        return designBand(type, hz, 0.0, kButterworth, kRate);
    };
    m_lowLp.c = design(EqBandType::LowPass, s.lowHz);
    m_lowHp.c = design(EqBandType::HighPass, s.lowHz);
    m_highLp.c = m_alignLp.c = design(EqBandType::LowPass, s.highHz);
    m_highHp.c = m_alignHp.c = design(EqBandType::HighPass, s.highHz);
    if (!s.active() && m_running)
        reset();
}

void MultibandCompressor::reset()
{
    for (Lr4* f : {&m_lowLp, &m_lowHp, &m_highLp, &m_highHp, &m_alignLp, &m_alignHp}) {
        for (auto& section : f->z) {
            for (BiquadState& z : section)
                z.reset();
        }
    }
    m_env = {};
    m_reduction = {};
    m_running = false;
}

void MultibandCompressor::process(float* io, int frames)
{
    m_reduction = {};
    if (!m_s.active())
        return;
    m_running = true;
    const double attack = std::exp(-1.0 / (m_s.attackMs * 1e-3 * kRate));
    const double release = std::exp(-1.0 / (m_s.releaseMs * 1e-3 * kRate));
    for (int i = 0; i < frames; ++i) {
        double band[3][2];
        for (int ch = 0; ch < 2; ++ch) {
            const double x = io[i * 2 + ch];
            const double low = m_lowLp.run(ch, x);
            const double rest = m_lowHp.run(ch, x);
            band[0][ch] = m_alignLp.run(ch, low) + m_alignHp.run(ch, low);
            band[1][ch] = m_highLp.run(ch, rest);
            band[2][ch] = m_highHp.run(ch, rest);
        }
        double out[2] = {0.0, 0.0};
        for (size_t b = 0; b < 3; ++b) {
            const MultibandSettings::Band& s = m_s.bands[b];
            const double peak = std::max(std::abs(band[b][0]), std::abs(band[b][1]));
            const double over = peak > 0.0 ? 20.0 * std::log10(peak) - s.thresholdDb : -1.0;
            const double want = over > 0.0 ? over * (1.0 - 1.0 / s.ratio) : 0.0;
            const double coef = want > m_env[b] ? attack : release;
            m_env[b] = want + (m_env[b] - want) * coef;
            m_reduction[b] = std::max(m_reduction[b], m_env[b]);
            const double gain = std::pow(10.0, (s.makeupDb - m_env[b]) / 20.0);
            out[0] += band[b][0] * gain;
            out[1] += band[b][1] * gain;
        }
        io[i * 2] = float(out[0]);
        io[i * 2 + 1] = float(out[1]);
    }
}

// ---- Modulation ----

ModulationSettings ModulationSettings::from(const ParamSet& p)
{
    namespace k = afxkeys;
    ModulationSettings s;
    const QString mode = choiceOf(p, k::DistMode, afxchoice::ModTremolo);
    s.mode = mode == QLatin1String(afxchoice::ModAutoPan) ? ModulationMode::AutoPan
        : mode == QLatin1String(afxchoice::ModVibrato)    ? ModulationMode::Vibrato
                                                          : ModulationMode::Tremolo;
    s.rateHz = get(p, k::RateHz, 5, 0.05, 20);
    s.depthPercent = get(p, k::DepthPercent, 0, 0, 100);
    return s;
}

void Modulation::configure(const ModulationSettings& s)
{
    m_s = s;
    if (s.mode == ModulationMode::Vibrato && m_line.empty())
        m_line.assign(kLine * 2, 0.0f); // once, when the mode is first chosen
}

void Modulation::reset()
{
    m_phase = 0.0;
    m_write = 0;
    std::fill(m_line.begin(), m_line.end(), 0.0f);
}

void Modulation::process(float* io, int frames)
{
    const double depth = m_s.depthPercent / 100.0;
    const double step = m_s.rateHz / kRate;
    for (int i = 0; i < frames; ++i) {
        const double wave = std::sin(2.0 * std::numbers::pi * m_phase);
        m_phase += step;
        m_phase -= std::floor(m_phase);
        float& l = io[i * 2];
        float& r = io[i * 2 + 1];
        if (m_s.mode == ModulationMode::Tremolo) {
            const float g = float(1.0 - depth * 0.5 * (1.0 + wave));
            l *= g;
            r *= g;
        } else if (m_s.mode == ModulationMode::AutoPan) {
            l *= float(1.0 - depth * std::max(0.0, wave));
            r *= float(1.0 - depth * std::max(0.0, -wave));
        } else if (!m_line.empty()) {
            m_line[size_t(m_write) * 2] = l;
            m_line[size_t(m_write) * 2 + 1] = r;
            const double delay = depth * 0.5 * (1.0 + wave) * kVibratoMs * 1e-3 * kRate;
            double at = m_write - delay;
            if (at < 0)
                at += kLine;
            const int a = int(at) % kLine, b = (a + 1) % kLine;
            const float f = float(at - std::floor(at));
            l = m_line[size_t(a) * 2] * (1 - f) + m_line[size_t(b) * 2] * f;
            r = m_line[size_t(a) * 2 + 1] * (1 - f) + m_line[size_t(b) * 2 + 1] * f;
            m_write = (m_write + 1) % kLine;
        }
    }
}

// ---- Stereo Fixer ----

StereoFixSettings StereoFixSettings::from(const ParamSet& p)
{
    namespace k = afxkeys;
    StereoFixSettings s;
    const QString mode = choiceOf(p, k::DistMode, afxchoice::FixStereo);
    s.mode = mode == QLatin1String(afxchoice::FixSwap) ? StereoFixMode::Swap
        : mode == QLatin1String(afxchoice::FixLeft)    ? StereoFixMode::Left
        : mode == QLatin1String(afxchoice::FixRight)   ? StereoFixMode::Right
        : mode == QLatin1String(afxchoice::FixMono)    ? StereoFixMode::Mono
                                                       : StereoFixMode::Stereo;
    s.balancePercent = get(p, k::Balance, 0, -100, 100);
    return s;
}

void StereoFixSettings::process(float* io, int frames) const
{
    const float left = float(1.0 - std::max(0.0, balancePercent) / 100.0);
    const float right = float(1.0 + std::min(0.0, balancePercent) / 100.0);
    for (int i = 0; i < frames; ++i) {
        float l = io[i * 2], r = io[i * 2 + 1];
        switch (mode) {
        case StereoFixMode::Stereo:
            break;
        case StereoFixMode::Swap:
            std::swap(l, r);
            break;
        case StereoFixMode::Left:
            r = l;
            break;
        case StereoFixMode::Right:
            l = r;
            break;
        case StereoFixMode::Mono:
            l = r = 0.5f * (l + r);
            break;
        }
        io[i * 2] = l * left;
        io[i * 2 + 1] = r * right;
    }
}

} // namespace kk::dsp
