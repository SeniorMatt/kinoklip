// SPDX-License-Identifier: GPL-3.0-or-later
// Turns the timeline's mixed audio into the 16 kHz mono float stream the speech model reads.
#pragma once

#include "core/TimelineData.h"
#include "render/RenderTypes.h"

#include <QString>

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

namespace kk::transcribe {

/// Streaming 48 kHz stereo -> 16 kHz mono converter: channels are averaged, then a windowed-sinc
/// low-pass (cut-off just under 8 kHz) is applied while decimating by 3.
class Resampler48to16 {
public:
    Resampler48to16();
    /// Appends the converted samples of @p frames stereo frames (interleaved) to @p out.
    void push(const float* stereo, int frames, std::vector<float>& out);
    /// Flushes the filter tail into @p out. The object can be reused after reset().
    void finish(std::vector<float>& out);
    void reset();

private:
    void feed(float mono, std::vector<float>& out);
    std::vector<float> m_taps;
    std::vector<float> m_history; ///< ring of the last taps.size() mono samples
    size_t m_pos = 0;
    int m_phase = 0;
};

/// Mixes @p timeline (frames [firstFrame, endFrame)) exactly as playback hears it and returns
/// 16 kHz mono samples. Returns an empty vector and sets @p error when cancelled (error is
/// "cancelled"), the range is empty, or the mix is silent ("no audible audio").
std::vector<float> renderAudio16k(const TimelineData& timeline, std::shared_ptr<const MediaPathMap> media,
    int64_t firstFrame, int64_t endFrame, const std::atomic<bool>* cancel,
    const std::function<void(double)>& progress, QString* error);

} // namespace kk::transcribe
