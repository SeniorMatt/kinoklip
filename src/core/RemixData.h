// SPDX-License-Identifier: GPL-3.0-or-later
// RemixData — what a piece of a remixed music clip remembers (spec 386, ClipData::remix).
#pragma once

#include <QVector>

#include <cstdint>

namespace kk {

/// A remixed song is a run of ordinary clips of the same source, cut at bar lines, with short
/// crossfades. Every piece carries the group; the first one also the song's bars, so another
/// length or another version can be made without reading the sound again.
struct RemixPart
{
    quint64 group = 0; ///< the same for every piece of one remix (never 0)
    int firstBar = 0; ///< the source bar this piece starts with (for the strip)
    int barCount = 0; ///< how many whole source bars it plays
    bool unsure = false; ///< the beat was not steady: the strip says so
    // ---- First piece only (empty on the others) ----
    QVector<qint64> barsUs; ///< source time of every bar line, and of the end of the last bar
    QVector<float> features; ///< what each bar sounds like, the same number of values per bar
    double bpm = 0.0;
    qint64 sourceInUs = 0; ///< the source range of the song as it was before the remix
    qint64 sourceEndUs = 0;
    int variant = 0; ///< "Another Version" counts up

    friend bool operator==(const RemixPart&, const RemixPart&) = default;
};

} // namespace kk
