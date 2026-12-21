// SPDX-License-Identifier: GPL-3.0-or-later
#include "transcribe/AudioPrep.h"

#include "core/Rational.h"
#include "render/AudioMixer.h"

#include <algorithm>
#include <cmath>

namespace kk::transcribe {

namespace {
constexpr int kTaps = 49; // odd, symmetric
constexpr int kDecimation = 3;
constexpr int kBlock = 4800; // 100 ms at 48 kHz: cheap cancel checks
} // namespace

Resampler48to16::Resampler48to16()
{
    const double pi = 3.14159265358979323846;
    const double cutoff = 7600.0 / 48000.0; // cycles per input sample
    m_taps.resize(kTaps);
    const int mid = kTaps / 2;
    double sum = 0.0;
    for (int i = 0; i < kTaps; ++i) {
        const double x = double(i - mid);
        const double sinc = x == 0.0 ? 2.0 * cutoff : std::sin(2.0 * pi * cutoff * x) / (pi * x);
        const double hann = 0.5 - 0.5 * std::cos(2.0 * pi * double(i) / double(kTaps - 1));
        m_taps[size_t(i)] = float(sinc * hann);
        sum += sinc * hann;
    }
    for (float& t : m_taps)
        t = float(double(t) / sum); // unity gain at DC
    m_history.assign(kTaps, 0.0f);
}

void Resampler48to16::reset()
{
    std::fill(m_history.begin(), m_history.end(), 0.0f);
    m_pos = 0;
    m_phase = 0;
}

void Resampler48to16::feed(float mono, std::vector<float>& out)
{
    m_history[m_pos] = mono;
    m_pos = (m_pos + 1) % m_history.size();
    if (++m_phase < kDecimation)
        return;
    m_phase = 0;
    float acc = 0.0f;
    size_t idx = m_pos; // oldest sample
    for (int i = 0; i < kTaps; ++i) {
        acc += m_history[idx] * m_taps[size_t(kTaps - 1 - i)];
        idx = (idx + 1) % m_history.size();
    }
    out.push_back(acc);
}

void Resampler48to16::push(const float* stereo, int frames, std::vector<float>& out)
{
    out.reserve(out.size() + size_t(frames / kDecimation) + 1);
    for (int i = 0; i < frames; ++i)
        feed(0.5f * (stereo[2 * i] + stereo[2 * i + 1]), out);
}

void Resampler48to16::finish(std::vector<float>& out)
{
    // Push silence so the last real samples leave the filter.
    for (int i = 0; i < kTaps / 2 + kDecimation; ++i)
        feed(0.0f, out);
}

std::vector<float> renderAudio16k(const TimelineData& timeline, std::shared_ptr<const MediaPathMap> media,
    int64_t firstFrame, int64_t endFrame, const std::atomic<bool>* cancel,
    const std::function<void(double)>& progress, QString* error)
{
    auto fail = [&](const QString& why) {
        if (error)
            *error = why;
        return std::vector<float>();
    };
    if (!timeline.fps.isValid() || endFrame <= firstFrame)
        return fail(QStringLiteral("no audio"));
    const int64_t first = framesToSamples48k(firstFrame, timeline.fps);
    const int64_t last = framesToSamples48k(endFrame, timeline.fps);
    const int64_t total = last - first;
    AudioMixer mixer;
    mixer.setMediaPaths(std::move(media));
    constexpr int ch = AudioMixer::kChannels;
    std::vector<float> block(size_t(kBlock) * ch);
    std::vector<float> pcm;
    pcm.reserve(size_t(total / kDecimation) + 64);
    Resampler48to16 resampler;
    float peak = 0.0f;
    for (int64_t at = first; at < last; at += kBlock) {
        if (cancel && cancel->load(std::memory_order_relaxed))
            return fail(QStringLiteral("cancelled"));
        const int frames = int(std::min<int64_t>(kBlock, last - at));
        mixer.mix(timeline, at, frames, block.data());
        for (int i = 0; i < frames * ch; ++i)
            peak = std::max(peak, std::abs(block[size_t(i)]));
        resampler.push(block.data(), frames, pcm);
        if (progress && total > 0)
            progress(double(at + frames - first) / double(total));
    }
    resampler.finish(pcm);
    // The filter delay is (taps-1)/2 input samples = 8 output samples; drop them so times line up.
    const size_t delay = size_t((kTaps / 2) / kDecimation);
    if (pcm.size() > delay)
        pcm.erase(pcm.begin(), pcm.begin() + std::ptrdiff_t(delay));
    const size_t want = size_t(total / kDecimation);
    if (pcm.size() > want)
        pcm.resize(want);
    if (peak < 1e-4f)
        return fail(QStringLiteral("no audible audio"));
    return pcm;
}

} // namespace kk::transcribe
