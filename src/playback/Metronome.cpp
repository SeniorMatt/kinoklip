// SPDX-License-Identifier: GPL-3.0-or-later
#include "playback/Metronome.h"

#include <QSettings>

#include <algorithm>
#include <cmath>
#include <numbers>

namespace kk {

namespace {
constexpr double kClickSeconds = 0.03;
constexpr const char* kBpmKey = "audio/metronomeBpm";
constexpr const char* kBeatsKey = "audio/metronomeBeats";
constexpr const char* kLevelKey = "audio/metronomeLevel";
} // namespace

Metronome& Metronome::shared()
{
    static Metronome metronome;
    return metronome;
}

void Metronome::setBpm(double bpm)
{
    m_bpm.store(std::clamp(bpm, kMinBpm, kMaxBpm), std::memory_order_relaxed);
}

void Metronome::setBeatsPerBar(int beats)
{
    m_beats.store(std::clamp(beats, 1, kMaxBeats), std::memory_order_relaxed);
}

void Metronome::setLevel(double level)
{
    m_level.store(std::clamp(level, 0.0, 1.0), std::memory_order_relaxed);
}

void Metronome::save() const
{
    QSettings s;
    s.setValue(QLatin1String(kBpmKey), bpm());
    s.setValue(QLatin1String(kBeatsKey), beatsPerBar());
    s.setValue(QLatin1String(kLevelKey), level());
}

void Metronome::load()
{
    const QSettings s;
    setBpm(s.value(QLatin1String(kBpmKey), bpm()).toDouble());
    setBeatsPerBar(s.value(QLatin1String(kBeatsKey), beatsPerBar()).toInt());
    setLevel(s.value(QLatin1String(kLevelKey), level()).toDouble());
}

float Metronome::valueAt(int64_t sample, int sampleRate) const
{
    if (sample < 0 || sampleRate <= 0)
        return 0.0f;
    const double beatSamples = double(sampleRate) * 60.0 / bpm();
    const auto beat = int64_t(std::floor((double(sample) + 0.5) / beatSamples));
    // The beat starts on a whole sample.
    const double since = double(sample - std::llround(double(beat) * beatSamples)) / sampleRate;
    if (since < 0.0 || since >= kClickSeconds)
        return 0.0f;
    const double pitch = beat % beatsPerBar() == 0 ? 1500.0 : 1000.0;
    const double fade = 1.0 - since / kClickSeconds;
    return float(level() * fade * fade * std::sin(2.0 * std::numbers::pi * pitch * since));
}

void Metronome::addTo(
    float* samples, int frames, int channels, int64_t sample, int sampleRate) const
{
    if (!on())
        return;
    for (int i = 0; i < frames; ++i) {
        const float v = valueAt(sample + i, sampleRate);
        for (int c = 0; c < channels; ++c)
            samples[size_t(i) * size_t(channels) + size_t(c)] += v;
    }
}

} // namespace kk
