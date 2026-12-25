// SPDX-License-Identifier: GPL-3.0-or-later
// MusicRemix — fits a piece of music to another length by rearranging its bars (spec 386).
// No AI model: the tempo comes from the autocorrelation of the onsets, the bars from the beat
// grid, and places that may follow each other from how alike the bars sound. Everything is
// deterministic.
#pragma once

#include <QVector>

#include <cstdint>
#include <vector>

namespace kk::remix {

struct Analysis
{
    double bpm = 0.0; ///< 0: no steady beat found
    int beatsPerBar = 4; ///< 3 or 4
    /// 0 ... 1: how well the whole song keeps to the grid (a free tempo scores low).
    double confidence = 0.0;
    [[nodiscard]] bool unsure() const { return confidence < kSureConfidence; }
    QVector<qint64> barStarts; ///< samples (48 kHz) of every bar line, the last bar's end last
    QVector<float> features; ///< kFeatures values per bar
    [[nodiscard]] int bars() const { return int(barStarts.size()) - 1; }
    [[nodiscard]] bool valid() const { return bpm > 0.0 && bars() >= 4; }
    static constexpr double kSureConfidence = 0.6;
};

/// Values per bar: for each quarter of it 12 pitch classes, 4 band levels and the loudness.
inline constexpr int kFeatures = 4 * 17;

/// Tempo, bar lines (3/4 or 4/4) and bar features of @p frames frames of 48 kHz interleaved
/// stereo. An opening or an ending without the beat is left outside the bars.
[[nodiscard]] Analysis analyze(const float* stereo, int64_t frames);

/// How differently bars @p a and @p b sound (0 = alike, about 1 or more = unrelated).
[[nodiscard]] double barDistance(const QVector<float>& features, int a, int b);

/// The source bars to play, in order, for a song of @p count bars out of the @p bars of the
/// source: it starts with the first bar, ends with the last, and jumps only where the music
/// matches. @p variant picks another good answer (0 = the best). count is clamped to
/// [2, 4 * bars].
[[nodiscard]] std::vector<int> arrange(
    const QVector<float>& features, int bars, int count, int variant);

} // namespace kk::remix
