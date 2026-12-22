// SPDX-License-Identifier: GPL-3.0-or-later
// The project and the picture / waveform sources of the timeline speed and repaint tests.
#pragma once

#include "TimelineTestUtils.h"
#include "core/MediaPool.h"
#include "ui/timeline/TimelineWidget.h"

#include <QFile>
#include <QImage>
#include <QRandomGenerator>
#include <QTemporaryDir>

#include <cmath>

namespace kk::test {

/// @p clips clips spread over @p tracks tracks (half video, half audio): media with pictures
/// and sound, titles, transitions, keyframes, markers, effects and fades.
inline void buildProject(TimelineFixture& f, int clips, int tracks, quint32 seed)
{
    // The files exist (empty), so the clips are not drawn as offline.
    static const QTemporaryDir dir;
    QStringList media;
    for (int i = 0; i < 8; ++i) {
        MediaItem item;
        item.path = dir.filePath(QStringLiteral("media%1.mp4").arg(i));
        QFile(item.path).open(QIODevice::WriteOnly);
        item.info.valid = item.info.hasVideo = item.info.hasAudio = true;
        item.info.width = 1920;
        item.info.height = 1080;
        media << f.project.mediaPool()->addItem(item);
    }
    QRandomGenerator rng(seed);
    f.project.beginEdit(QStringLiteral("build"));
    TimelineData& d = f.data();
    const int video = std::max(1, tracks / 2);
    while (int(d.videoTracks.size()) < video)
        editops::addTrack(d, TrackType::Video);
    while (int(d.audioTracks.size()) < tracks - video)
        editops::addTrack(d, TrackType::Audio);
    std::vector<int64_t> at(size_t(tracks), 0);
    for (int i = 0; i < clips; ++i) {
        const int t = i % tracks;
        const bool isVideo = t < video;
        const int64_t len = 20 + rng.bounded(100);
        ClipData c = solidClip(at[size_t(t)], len, QStringLiteral("Holiday take %1.mp4").arg(i));
        if (isVideo && i % 10 == 0) {
            c = titleClip(at[size_t(t)], len, QStringLiteral("Chapter %1").arg(i));
        } else {
            c.kind = ClipKind::Media;
            c.mediaId = media[rng.bounded(int(media.size()))];
        }
        c.id = d.allocateId();
        if (i % 9 == 0)
            c.effects.append(EffectInstance {d.allocateId(), QStringLiteral("gaussian_blur")});
        if (i % 13 == 0)
            c.transitionIn = TransitionData {};
        if (i % 7 == 0) {
            AnimatedValue& v = isVideo ? c.transform.values[keys::Opacity]
                                       : c.audio.values[keys::VolumeDb];
            v.base = isVideo ? 100.0 : 0.0;
            v.keys = {Keyframe {2, isVideo ? 20.0 : -12.0}, Keyframe {len - 3, isVideo ? 100.0 : 0.0}};
        }
        if (i % 11 == 0)
            c.markers.append(Marker {len / 2, QString(), QColor(0xd0, 0x50, 0x50)});
        if (i % 17 == 0)
            c.fadeInFrames = 10;
        c.enabled = i % 23 != 5;
        TrackData& track = isVideo ? d.videoTracks[size_t(t)] : d.audioTracks[size_t(t - video)];
        track.clips.push_back(c);
        at[size_t(t)] += len + (i % 5 == 0 ? 6 : 0);
    }
    for (int i = 0; i < 40; ++i)
        d.markers.append(Marker {i * 97, QString(), QColor(0x50, 0x90, 0xd0)});
    d.markIn = 300;
    d.markOut = 1200;
    d.videoTracks.back().locked = true;
    f.project.endEdit();
}

/// Pictures of about the height asked for (so they are scaled, as cached ones are) and a
/// waveform that depends only on the source time.
inline void setProviders(TimelineWidget& w)
{
    static QHash<int, QImage> images;
    w.setThumbnailProvider([](const QString&, int64_t, int height) {
        const int h = height <= 48 ? 48 : height <= 64 ? 64 : height <= 96 ? 96 : 128;
        QImage& image = images[h];
        if (image.isNull()) {
            image = QImage(h * 16 / 9, h, QImage::Format_RGB32);
            for (int y = 0; y < image.height(); ++y) {
                for (int x = 0; x < image.width(); ++x)
                    image.setPixel(x, y, qRgb(x * 2 % 256, y * 3 % 256, (x + y) % 256));
            }
        }
        return image;
    });
    w.setWaveformProvider([](const QString&, double startUs, double usPerColumn, int columns,
                              float* peaks, float* rms) {
        for (int i = 0; i < columns; ++i) {
            const auto bucket = int64_t(std::floor((startUs + i * usPerColumn) / 2000.0));
            peaks[i] = float((bucket * 2654435761u) % 1000) / 1100.0f;
            rms[i] = 0.5f * peaks[i];
        }
        return true;
    });
}

inline void flush()
{
    QCoreApplication::sendPostedEvents(nullptr, QEvent::UpdateRequest);
}

} // namespace kk::test
