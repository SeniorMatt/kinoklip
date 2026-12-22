// SPDX-License-Identifier: GPL-3.0-or-later
// WaveformData — audio peaks and RMS for drawing waveforms (+ computing and (de)serialising
// them, and a multi-resolution summary for per-pixel-column queries).
#pragma once

#include <QString>
#include <QVector>
#include <QtGlobal>

#include <array>
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

namespace kk::media {

/// Full scale of the stored values: a sample of ±1.0 (0 dBFS) is stored as ±kWaveformScale.
inline constexpr int kWaveformScale = 32767;

/// Peak and RMS amplitude of a stretch of audio, linear, 0..1 of full scale (0 dBFS = 1).
struct WaveformColumn
{
    float peak = 0.0f; ///< largest |sample| of both channels
    float rms = 0.0f; ///< root mean square of both channels
};

/// RMS of the three frequency bands of a stretch of audio, linear 0..1 of full scale: bass
/// (below 250 Hz), mids and highs (above 4 kHz).
struct WaveformBands
{
    float low = 0.0f;
    float mid = 0.0f;
    float high = 0.0f;
};

/// Audio overview for waveform drawing. Per channel, the minimum and maximum sample and the RMS
/// of every 1/peaksPerSecond-second block of the 48 kHz decoded audio, linear, scaled from
/// [-1, 1] to [-kWaveformScale, kWaveformScale] (never normalised: 0 dBFS is full scale).
/// Block `i` covers media time [i / peaksPerSecond, (i + 1) / peaksPerSecond) s. Mono files
/// have identical L and R. Immutable once published (shared as
/// `std::shared_ptr<const WaveformData>`), so it can be read from any thread.
struct WaveformData
{
    int peaksPerSecond = 200;
    QVector<qint16> minL, maxL, minR, maxR;
    QVector<qint16> rmsL, rmsR;
    /// RMS of each band per block over both channels, stored as sqrt(rms) * 255 (one byte per
    /// block and band keeps quiet highs apart). Empty when not measured.
    QVector<quint8> bandLow, bandMid, bandHigh;
    /// Mean squares of the bands, 4, 16, 64 ... blocks per entry (made by buildLevels()).
    std::vector<std::vector<std::array<float, 3>>> bandLevels;

    /// Both channels merged, per block (levels[0]) and every next level 4 times coarser: the
    /// largest |sample| and the mean square of each 4^level blocks. Not stored on disk; made
    /// by buildLevels().
    struct Level
    {
        std::vector<float> peak;
        std::vector<float> meanSquare;
    };
    std::vector<Level> levels;

    /// Number of blocks (all six vectors have this size).
    int size() const { return int(minL.size()); }

    /// (Re)builds `levels` from the per-channel vectors. Call once before publishing.
    void buildLevels();

    /// Peak and RMS of the media time [t0Us, t1Us): exact over the blocks the range covers
    /// (O(log n) blocks read thanks to the levels, so any zoom level is cheap). A range
    /// shorter than a block is interpolated between the neighbouring blocks, so zoomed-in
    /// views are smooth instead of stair steps. Requires buildLevels().
    WaveformColumn range(double t0Us, double t1Us) const;

    bool hasBands() const
    {
        return size() > 0 && bandLow.size() == size() && bandMid.size() == size()
            && bandHigh.size() == size();
    }
    /// Band RMS of the media time [t0Us, t1Us), like range(). Zero without bands.
    WaveformBands bandRange(double t0Us, double t1Us) const;

    /// Approximate memory use in bytes (for cache budgets).
    qint64 memoryBytes() const;
};

/// Default resolution of computed waveforms (blocks per second of audio; 240 samples each).
inline constexpr int kWaveformPeaksPerSecond = 200;

/// Most blocks a computed waveform may have; longer audio gets coarser blocks (see
/// waveformPeaksPerSecond()) so the memory of one waveform stays around 25 MB even for a day of audio.
inline constexpr int kMaxWaveformBlocks = 1000000;

/// Blocks per second used for audio of @p lengthSamples 48 kHz frames: kWaveformPeaksPerSecond
/// (200) while that stays within kMaxWaveformBlocks, else the next of 100, 50, 25, 10, 5, 2, 1
/// that does. Always a divisor of 48000. A 5-hour clip gets 50 (900 000 blocks).
int waveformPeaksPerSecond(int64_t lengthSamples);

/// Called by computeWaveform() with the part computed so far (blocks from media time 0, levels
/// built, immutable): about every @p progressIntervalMs (default 700 ms), so a long file can be drawn while it is analysed.
using WaveformProgress = std::function<void(std::shared_ptr<const WaveformData>)>;

/// Decodes the whole audio stream of `path` and computes its waveform. Slow (decodes the
/// entire file — roughly 50-200× real time); call it from a worker thread.
/// `cancel` (optional) is polled regularly; when it becomes true the function returns nullptr.
/// @return nullptr (with `*error` set) if the file has no decodable audio or was cancelled.
/// @param audioTrack the file's audio track to measure (AudioDecoder::open()); -1 = primary.
std::shared_ptr<WaveformData> computeWaveform(const QString& path,
    const std::atomic<bool>* cancel = nullptr, QString* error = nullptr, int audioTrack = -1,
    const WaveformProgress& progress = {}, int progressIntervalMs = 700);

/// The "path" a waveform request uses for audio track @p audioTrack of @p path (MediaCache::
/// waveform() and the timeline's WaveformProvider): @p path itself for the primary stream
/// (-1), else the path with the track appended after a separator.
[[nodiscard]] inline QString waveformPath(const QString& path, int audioTrack)
{
    return audioTrack < 0 || path.isEmpty()
        ? path
        : path + QChar(0x1f) + QString::number(audioTrack);
}
/// Splits a waveformPath() into the file and its audio track (-1).
inline void splitWaveformPath(const QString& qualified, QString* path, int* audioTrack)
{
    const qsizetype at = qualified.lastIndexOf(QChar(0x1f));
    *path = at < 0 ? qualified : qualified.left(at);
    *audioTrack = at < 0 ? -1 : qualified.mid(at + 1).toInt();
}

/// Writes `data` to `filePath` in Kinoklip's small binary waveform format. Returns success.
bool saveWaveform(const WaveformData& data, const QString& filePath);

/// Reads a file written by saveWaveform() (levels built). @return nullptr if missing, corrupt
/// or of an older format version (the caller then computes it again).
std::shared_ptr<WaveformData> loadWaveform(const QString& filePath);

} // namespace kk::media
