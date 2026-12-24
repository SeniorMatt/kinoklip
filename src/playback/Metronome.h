// SPDX-License-Identifier: GPL-3.0-or-later
// Metronome of the Audio page: clicks on the beats of the timeline while it plays at normal
// speed. Added to what the sound device plays only, after the meters; never exported.
#pragma once

#include <atomic>
#include <cstdint>

namespace kk {

class Metronome
{
public:
    static constexpr double kMinBpm = 30.0;
    static constexpr double kMaxBpm = 300.0;
    static constexpr int kMaxBeats = 16;

    /// The one instance the GUI and the audio feeder share.
    [[nodiscard]] static Metronome& shared();

    void setOn(bool on) { m_on.store(on, std::memory_order_relaxed); }
    void setBpm(double bpm);
    void setBeatsPerBar(int beats);
    /// Loudness of the click, 0 - 1.
    void setLevel(double level);
    [[nodiscard]] bool on() const { return m_on.load(std::memory_order_relaxed); }
    [[nodiscard]] double bpm() const { return m_bpm.load(std::memory_order_relaxed); }
    [[nodiscard]] int beatsPerBar() const { return m_beats.load(std::memory_order_relaxed); }
    [[nodiscard]] double level() const { return m_level.load(std::memory_order_relaxed); }

    /// Stores and reads tempo, bar and level (not whether it is on).
    void save() const;
    void load();

    /// The click at timeline sample @p sample (@p sampleRate per second), 0 between beats.
    /// Bars start at the start of the timeline; the first beat of a bar sounds higher.
    [[nodiscard]] float valueAt(int64_t sample, int sampleRate) const;
    /// Adds the clicks to @p frames interleaved frames of @p channels starting at @p sample.
    void addTo(float* samples, int frames, int channels, int64_t sample, int sampleRate) const;

private:
    std::atomic<bool> m_on {false};
    std::atomic<double> m_bpm {120.0};
    std::atomic<int> m_beats {4};
    std::atomic<double> m_level {0.5};
};

} // namespace kk
