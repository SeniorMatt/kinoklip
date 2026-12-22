// SPDX-License-Identifier: GPL-3.0-or-later
// MediaCache-backed implementations of the timeline media providers.
#include "ui/timeline/TimelineMedia.h"

#include "media/MediaCache.h"

#include <QObject>


namespace kk {

ThumbnailProvider mediaCacheThumbnails()
{
    return [](const QString& path, int64_t timeUs, int height) {
        return media::MediaCache::instance().thumbnailOrNearest(path, timeUs, height);
    };
}

WaveformProvider mediaCacheWaveforms()
{
    return [](const QString& path, double startUs, double usPerColumn, int columns,
               float* peaks, float* rms) -> bool {
        const auto wave = media::MediaCache::instance().waveform(path);
        if (!wave || wave->size() == 0)
            return false;
        for (int c = 0; c < columns; ++c) {
            const double t0 = startUs + c * usPerColumn;
            const media::WaveformColumn v = wave->range(t0, t0 + usPerColumn);
            peaks[c] = v.peak;
            rms[c] = v.rms;
        }
        return true;
    };
}

WaveBandsProvider mediaCacheWaveBands()
{
    return [](const QString& path, double startUs, double usPerColumn, int columns, float* low,
               float* mid, float* high) -> bool {
        const auto wave = media::MediaCache::instance().waveform(path);
        if (!wave || !wave->hasBands())
            return false;
        for (int c = 0; c < columns; ++c) {
            const double t0 = startUs + c * usPerColumn;
            const media::WaveformBands v = wave->bandRange(t0, t0 + usPerColumn);
            low[c] = v.low;
            mid[c] = v.mid;
            high[c] = v.high;
        }
        return true;
    };
}

ColorStripProvider mediaCacheColorStrips()
{
    return [](const QString& path) { return media::MediaCache::instance().colorStrip(path); };
}

void connectMediaCache(QObject* receiver, const std::function<void()>& onReady)
{
    media::MediaCache& cache = media::MediaCache::instance();
    QObject::connect(
        &cache, &media::MediaCache::thumbnailReady, receiver, [onReady] { onReady(); });
    QObject::connect(&cache, &media::MediaCache::waveformReady, receiver, [onReady] { onReady(); });
    QObject::connect(
        &cache, &media::MediaCache::colorStripReady, receiver, [onReady] { onReady(); });
}

} // namespace kk
