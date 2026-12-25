// SPDX-License-Identifier: GPL-3.0-or-later
// MusicRemix — beat, bar and similarity analysis, and the arrangement search.
#include "core/MusicRemix.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <limits>
#include <numbers>

namespace kk::remix {

namespace {

constexpr double kRate = 48000.0;
constexpr int kFft = 2048;
constexpr int kHop = 480; ///< 10 ms
constexpr int kParts = 4; ///< slices of a bar in its features
constexpr double kMinBpm = 70.0;
constexpr double kMaxBpm = 200.0;

/// In-place radix-2 FFT of kFft points.
void fft(std::array<std::complex<float>, kFft>& x)
{
    for (size_t i = 1, j = 0; i < kFft; ++i) {
        size_t bit = kFft >> 1;
        for (; j & bit; bit >>= 1)
            j ^= bit;
        j |= bit;
        if (i < j)
            std::swap(x[i], x[j]);
    }
    for (size_t len = 2; len <= kFft; len <<= 1) {
        const double angle = -2.0 * std::numbers::pi / double(len);
        const std::complex<float> step(float(std::cos(angle)), float(std::sin(angle)));
        for (size_t i = 0; i < kFft; i += len) {
            std::complex<float> w(1.0f, 0.0f);
            for (size_t k = 0; k < len / 2; ++k) {
                const std::complex<float> a = x[i + k], b = x[i + k + len / 2] * w;
                x[i + k] = a + b;
                x[i + k + len / 2] = a - b;
                w *= step;
            }
        }
    }
}

struct Frame
{
    float onset = 0.0f; ///< how much louder the spectrum got
    float low = 0.0f; ///< the same below 150 Hz (the kick drum, the bass)
    std::array<float, 17> feature {}; ///< 12 pitch classes, 4 bands, loudness
};

std::vector<Frame> frames(const float* stereo, int64_t count)
{
    const int n = count < kFft ? 0 : int((count - kFft) / kHop) + 1;
    std::vector<Frame> out(static_cast<size_t>(n));
    std::array<float, kFft> window;
    for (int i = 0; i < kFft; ++i)
        window[size_t(i)] = float(0.5 - 0.5 * std::cos(2.0 * std::numbers::pi * i / kFft));
    std::array<std::complex<float>, kFft> x;
    std::vector<float> last(kFft / 2, 0.0f);
    for (int f = 0; f < n; ++f) {
        const float* in = stereo + int64_t(f) * kHop * 2;
        for (int i = 0; i < kFft; ++i)
            x[size_t(i)] = 0.5f * (in[i * 2] + in[i * 2 + 1]) * window[size_t(i)];
        fft(x);
        Frame& frame = out[size_t(f)];
        float loud = 0.0f;
        for (int bin = 1; bin < kFft / 2; ++bin) {
            const float magnitude = std::abs(x[size_t(bin)]) * (4.0f / kFft);
            const float level = std::log1p(100.0f * magnitude);
            const float rise = std::max(0.0f, level - last[size_t(bin)]);
            last[size_t(bin)] = level;
            const double hz = bin * kRate / kFft;
            frame.onset += rise;
            if (hz < 150.0)
                frame.low += rise;
            if (hz >= 55.0 && hz < 2000.0) {
                const int note = int(std::lround(12.0 * std::log2(hz / 440.0))) + 9;
                frame.feature[size_t(((note % 12) + 12) % 12)] += magnitude;
            }
            const int band = hz < 200 ? 0 : hz < 1000 ? 1 : hz < 4000 ? 2 : 3;
            frame.feature[size_t(12 + band)] += magnitude;
            loud += magnitude;
        }
        frame.feature[16] = loud;
    }
    return out;
}

/// The value of @p v at the fractional index @p at.
float sample(const std::vector<float>& v, double at)
{
    const int i = int(at);
    if (at < 0 || i + 1 >= int(v.size()))
        return 0.0f;
    const float t = float(at - i);
    return v[size_t(i)] * (1 - t) + v[size_t(i + 1)] * t;
}

/// The mean of @p v on the grid phase, phase + period, ...
double comb(const std::vector<float>& v, double phase, double period)
{
    double sum = 0.0;
    int n = 0;
    for (double at = phase; at + 1 < double(v.size()); at += period, ++n)
        sum += sample(v, at);
    return n > 0 ? sum / n : 0.0;
}

/// 3 or 4: the count of beats after which the harmony and the accents come round again.
int meter(const std::vector<Frame>& all, const std::vector<float>& accent, double phase,
    double period)
{
    constexpr int kValues = 18; // accent, low attack, 12 pitch classes, 4 bands
    std::vector<std::array<float, kValues>> beats;
    for (double at = phase; at + period <= double(all.size()); at += period) {
        std::array<float, kValues> v {};
        for (int i = std::max(0, int(at)); i < int(at + period); ++i) {
            v[1] += all[size_t(i)].low / float(period);
            for (int k = 0; k < 16; ++k)
                v[size_t(k) + 2] += all[size_t(i)].feature[size_t(k)] / float(period);
        }
        for (int d = -3; d <= 3; ++d)
            v[0] = std::max(v[0], sample(accent, at + d));
        beats.push_back(v);
    }
    const int n = int(beats.size());
    if (n < 24)
        return 4;
    std::array<float, kValues> mean {}, deviation {};
    for (const auto& b : beats) {
        for (int k = 0; k < kValues; ++k)
            mean[size_t(k)] += b[size_t(k)] / float(n);
    }
    for (const auto& b : beats) {
        for (int k = 0; k < kValues; ++k)
            deviation[size_t(k)] += (b[size_t(k)] - mean[size_t(k)]) * (b[size_t(k)] - mean[size_t(k)]) / float(n);
    }
    auto alike = [&](int lag) {
        double sum = 0.0;
        for (int i = 0; i + lag < n; ++i) {
            for (int k = 0; k < kValues; ++k) {
                if (deviation[size_t(k)] > 1e-9f) {
                    sum += double(beats[size_t(i)][size_t(k)] - mean[size_t(k)])
                        * (beats[size_t(i + lag)][size_t(k)] - mean[size_t(k)]) / deviation[size_t(k)];
                }
            }
        }
        return sum / (double(n - lag) * kValues);
    };
    return alike(3) + alike(6) > alike(4) + alike(8) + 0.04 ? 3 : 4;
}

/// The share of 8-bar stretches whose own best beat phase is the song's (within 40 ms).
double steadiness(const std::vector<float>& onset, double phase, double period)
{
    const int window = int(period * 32);
    int steady = 0, total = 0;
    for (int from = 0; from + window / 2 < int(onset.size()); from += window / 2) {
        const int to = std::min(int(onset.size()), from + window);
        double best = -1.0, shift = 0.0;
        for (double d = -period / 2; d < period / 2; d += 1.0) {
            double sum = 0.0;
            int n = 0;
            double at = phase + d + std::ceil((from - phase - d) / period) * period;
            for (; at < to; at += period, ++n)
                sum += sample(onset, at);
            if (n > 0 && sum / n > best) {
                best = sum / n;
                shift = d;
            }
        }
        steady += std::abs(shift) <= 4.0 ? 1 : 0;
        ++total;
    }
    return total > 0 ? double(steady) / total : 0.0;
}

} // namespace

Analysis analyze(const float* stereo, int64_t count)
{
    Analysis result;
    const std::vector<Frame> all = frames(stereo, count);
    const int n = int(all.size());
    if (n < 400) // four seconds
        return result;
    std::vector<float> onset(static_cast<size_t>(n));
    double mean = 0.0;
    for (int i = 0; i < n; ++i)
        mean += (onset[size_t(i)] = all[size_t(i)].onset);
    mean /= n;
    double power = 0.0;
    std::vector<float> centred(static_cast<size_t>(n));
    for (int i = 0; i < n; ++i) {
        centred[size_t(i)] = float(onset[size_t(i)] - mean);
        power += double(centred[size_t(i)]) * centred[size_t(i)];
    }
    if (power <= 1e-6)
        return result;

    // Tempo: the lag at which the onsets repeat best, itself and two, three or four beats on
    // (a dotted or triplet lag repeats once, but not over the bar), with a mild wish for 120 BPM.
    const double framesPerMinute = 60.0 * kRate / kHop;
    const int minLag = int(framesPerMinute / kMaxBpm), maxLag = int(framesPerMinute / kMinBpm) + 1;
    const int lags = std::min(n / 2, maxLag * 4 + 8);
    std::vector<double> repeats(static_cast<size_t>(std::max(lags, 0)), 0.0);
    for (int lag = minLag; lag < lags; ++lag) {
        double sum = 0.0;
        for (int i = 0; i + lag < n; ++i)
            sum += double(centred[size_t(i)]) * centred[size_t(i + lag)];
        repeats[size_t(lag)] = sum / (n - lag) / (power / n);
    }
    auto around = [&](int lag, int slack) {
        double best = 0.0;
        for (int l = std::max(0, lag - slack); l <= std::min(lags - 1, lag + slack); ++l)
            best = std::max(best, repeats[size_t(l)]);
        return best;
    };
    double bestScore = 0.0;
    int bestLag = 0;
    for (int lag = minLag; lag <= maxLag && lag < n / 4; ++lag) {
        const double octaves = std::log2(framesPerMinute / lag / 120.0);
        const double score = (repeats[size_t(lag)] + 0.5 * around(2 * lag, 2)
                                 + 0.5 * std::max(around(3 * lag, 3), around(4 * lag, 4)))
            * std::exp(-0.5 * octaves * octaves);
        if (score > bestScore) {
            bestScore = score;
            bestLag = lag;
        }
    }
    if (bestLag == 0 || repeats[size_t(bestLag)] < 0.05)
        return result; // nothing repeats: speech, noise, a drone

    // The exact period and phase: a comb over the whole song.
    double period = bestLag, phase = 0.0, best = -1.0;
    for (double p = bestLag - 1.0; p <= bestLag + 1.0; p += 0.01) {
        for (double at = 0.0; at < p; at += 0.5) {
            const double score = comb(onset, at, p);
            if (score > best) {
                best = score;
                period = p;
                phase = at;
            }
        }
    }

    // How sure: the onsets repeat clearly and every stretch of the song keeps the same grid.
    const double repeat = repeats[size_t(bestLag)];
    result.confidence = steadiness(onset, phase, period) * std::clamp(repeat / 0.15, 0.0, 1.0);

    // The downbeat: the beat of the bar with the strongest low attacks and changes.
    std::vector<float> accent(static_cast<size_t>(n));
    for (int i = 0; i < n; ++i)
        accent[size_t(i)] = all[size_t(i)].onset + 3.0f * all[size_t(i)].low;
    result.beatsPerBar = meter(all, accent, phase, period);
    const int beats = result.beatsPerBar;
    int down = 0;
    double strongest = -1.0;
    for (int b = 0; b < beats; ++b) {
        const double score = comb(accent, phase + b * period, period * beats);
        if (score > strongest * 1.02) {
            strongest = score;
            down = b;
        }
    }
    result.bpm = framesPerMinute / period;

    // A frame's onset peaks when the attack is in the middle of the window's rising half.
    constexpr double kAttackOffset = kFft - 1.5 * kHop;
    const double barFrames = period * beats;
    double start = phase + down * period;
    while (start - barFrames + kAttackOffset / kHop >= -period / 4) // a bar at the very start
        start -= barFrames;
    for (int bar = 0;; ++bar) {
        const double at = start + bar * barFrames;
        const int64_t s = std::max<int64_t>(0, std::llround(at * kHop + kAttackOffset));
        if (s > count + kHop)
            break;
        result.barStarts.append(std::min<int64_t>(s, count));
    }

    // An opening or an ending in free time stays outside the bars: it is played as it is.
    std::vector<double> strength;
    for (int bar = 0; bar < result.bars(); ++bar) {
        double sum = 0.0;
        for (int beat = 0; beat < beats; ++beat) {
            const double at = start + bar * barFrames + beat * period;
            float peak = 0.0f;
            for (int d = -4; d <= 4; ++d)
                peak = std::max(peak, sample(onset, at + d));
            sum += peak;
        }
        strength.push_back(sum / beats);
    }
    int first = 0, last = int(strength.size());
    if (!strength.empty()) {
        std::vector<double> sorted = strength;
        std::sort(sorted.begin(), sorted.end());
        const double weak = 0.3 * sorted[sorted.size() / 2];
        while (first + 1 < last && strength[size_t(first)] < weak)
            ++first;
        while (last - 1 > first && strength[size_t(last - 1)] < weak)
            --last;
        result.barStarts = result.barStarts.mid(first, last - first + 1);
    }
    start += first * barFrames;

    for (int bar = 0; bar < result.bars(); ++bar) {
        for (int part = 0; part < kParts; ++part) {
            const double slice = barFrames / kParts;
            const double from = start + bar * barFrames + part * slice;
            std::array<float, 17> sum {};
            for (int i = std::max(0, int(from)); i < std::min(n, int(from + slice)); ++i) {
                for (int k = 0; k < 17; ++k)
                    sum[size_t(k)] += all[size_t(i)].feature[size_t(k)] / float(slice);
            }
            // Pitch classes and bands by their shape, the loudness by itself.
            auto unit = [&](int from_, int to) {
                float length = 0.0f;
                for (int k = from_; k < to; ++k)
                    length += sum[size_t(k)] * sum[size_t(k)];
                length = std::sqrt(length);
                for (int k = from_; k < to; ++k)
                    result.features.append(length > 1e-6f ? sum[size_t(k)] / length : 0.0f);
            };
            unit(0, 12);
            unit(12, 16);
            result.features.append(std::log1p(sum[16]));
        }
    }
    return result;
}

double barDistance(const QVector<float>& features, int a, int b)
{
    const float* x = features.constData() + qsizetype(a) * kFeatures;
    const float* y = features.constData() + qsizetype(b) * kFeatures;
    double sum = 0.0;
    for (int i = 0; i < kFeatures; ++i) {
        const double d = double(x[i]) - y[i];
        sum += d * d;
    }
    return std::sqrt(sum / kParts);
}

namespace {
/// How differently quarter @p p of bar @p a and of bar @p b sound, the loudness counted twice.
double sliceDistance(const QVector<float>& features, int a, int b, int p)
{
    constexpr int size = kFeatures / kParts;
    const float* x = features.constData() + qsizetype(a) * kFeatures + p * size;
    const float* y = features.constData() + qsizetype(b) * kFeatures + p * size;
    double sum = 0.0;
    for (int i = 0; i < size; ++i) {
        const double d = double(x[i]) - y[i];
        sum += (i + 1 == size ? 2.0 : 1.0) * d * d;
    }
    return std::sqrt(sum);
}
} // namespace

std::vector<int> arrange(const QVector<float>& features, int bars, int count, int variant)
{
    if (bars < 2 || features.size() < qsizetype(bars) * kFeatures)
        return {};
    count = std::clamp(count, 2, 4 * bars);
    if (count == bars && variant == 0) {
        std::vector<int> same(static_cast<size_t>(bars));
        for (int i = 0; i < bars; ++i)
            same[size_t(i)] = i;
        return same;
    }
    // Cost of going from bar i on to bar j instead of i + 1: bar j should sound like the bar
    // that would have come, and i like the bar that would have led to j. A jump that keeps the
    // place inside a phrase of four or eight bars is preferred.
    std::vector<double> jump(size_t(bars) * size_t(bars), 0.0);
    for (int i = 0; i < bars; ++i) {
        for (int j = 0; j < bars; ++j) {
            if (j == i + 1)
                continue;
            const int next = std::min(i + 1, bars - 1), before = std::max(j - 1, 0);
            double cost = 0.3 + barDistance(features, next, j) + barDistance(features, i, before)
                // What is heard right at the cut: the start of the new bar, the end of the old.
                + sliceDistance(features, next, j, 0)
                + sliceDistance(features, i, before, kParts - 1);
            const int shift = std::abs(j - (i + 1));
            cost += shift % 8 == 0 ? 0.0 : shift % 4 == 0 ? 0.1 : shift % 2 == 0 ? 0.4 : 0.8;
            if (j == i)
                cost += 0.5; // the same bar again and again sounds stuck
            jump[size_t(i) * size_t(bars) + size_t(j)] = cost;
        }
    }
    std::vector<int> path;
    for (int round = 0; round <= std::max(0, variant % 8); ++round) {
        // The cheapest way of every length: best[i] = cost of ending at bar i.
        constexpr double kNever = std::numeric_limits<double>::max();
        std::vector<double> best(static_cast<size_t>(bars), kNever), next(best);
        std::vector<int> from(size_t(count) * size_t(bars), 0);
        best[0] = 0.0;
        for (int step = 1; step < count; ++step) {
            std::fill(next.begin(), next.end(), kNever);
            for (int i = 0; i < bars; ++i) {
                if (best[size_t(i)] == kNever)
                    continue;
                for (int j = 0; j < bars; ++j) {
                    const double cost = best[size_t(i)] + jump[size_t(i) * size_t(bars) + size_t(j)];
                    if (cost < next[size_t(j)]) {
                        next[size_t(j)] = cost;
                        from[size_t(step) * size_t(bars) + size_t(j)] = i;
                    }
                }
            }
            best.swap(next);
        }
        path.assign(static_cast<size_t>(count), bars - 1);
        for (int step = count - 1; step > 0; --step)
            path[size_t(step - 1)] = from[size_t(step) * size_t(bars) + size_t(path[size_t(step)])];
        // The next version avoids the jumps this one took.
        for (int step = 1; step < count; ++step) {
            const int i = path[size_t(step - 1)], j = path[size_t(step)];
            if (j != i + 1)
                jump[size_t(i) * size_t(bars) + size_t(j)] += 1.0;
        }
    }
    return path;
}

} // namespace kk::remix
