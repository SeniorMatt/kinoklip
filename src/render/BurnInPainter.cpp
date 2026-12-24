// SPDX-License-Identifier: GPL-3.0-or-later
#include "render/BurnInPainter.h"

#include "core/Multicam.h"

#include <QDate>
#include <QFileInfo>
#include <QFont>
#include <QFontMetricsF>
#include <QImageReader>
#include <QPainter>

#include <algorithm>
#include <cmath>
#include <mutex>

namespace kk::render {

namespace {

QString timecodeText(int64_t frames, Rational fps)
{
    const int rate = std::max(1, int(std::lround(fps.toDouble())));
    const int64_t f = std::max<int64_t>(0, frames);
    const int64_t s = f / rate;
    const auto two = [](int64_t v) {
        return QStringLiteral("%1").arg(v, 2, 10, QLatin1Char('0'));
    };
    return two(s / 3600) + QLatin1Char(':') + two(s / 60 % 60) + QLatin1Char(':') + two(s % 60)
        + QLatin1Char(':') + two(f % rate);
}

/// The top clip with a picture at @p frame, or nullptr.
const ClipData* topClip(const TimelineData& t, int64_t frame)
{
    for (auto track = t.videoTracks.rbegin(); track != t.videoTracks.rend(); ++track) {
        if (!track->enabled)
            continue;
        const ClipData* c = track->clipAt(frame);
        if (c && c->enabled && (c->kind == ClipKind::Media || c->kind == ClipKind::Nested))
            return c;
    }
    return nullptr;
}

/// The logo, read once per file version (a few are kept).
QImage logoPicture(const QString& path)
{
    static std::mutex mutex;
    static QHash<QString, QImage> cache;
    const QFileInfo file(path);
    const QString key
        = path + QLatin1Char('|') + QString::number(file.lastModified().toMSecsSinceEpoch());
    const std::lock_guard lock(mutex);
    if (const auto it = cache.constFind(key); it != cache.cend())
        return *it;
    QImageReader reader(path);
    reader.setAutoTransform(true);
    const QImage image = reader.read().convertToFormat(QImage::Format_ARGB32_Premultiplied);
    if (cache.size() >= 4)
        cache.clear();
    cache.insert(key, image);
    return image;
}

} // namespace

bool hasBurnIn(const TimelineData& timeline)
{
    if (timeline.burnIn.isActive())
        return true;
    for (const TrackData& track : timeline.videoTracks) {
        for (const ClipData& c : track.clips) {
            if (c.burnIn && c.burnIn->isActive())
                return true;
        }
    }
    return false;
}

QVector<BurnInBox> burnInBoxes(const TimelineData& timeline, int64_t frame, QSize size,
    const QHash<QString, QString>* media)
{
    QVector<BurnInBox> boxes;
    const ClipData* clip = topClip(timeline, frame);
    const BurnInSettings& s = clip && clip->burnIn ? *clip->burnIn : timeline.burnIn;
    if (!s.isActive() || size.isEmpty())
        return boxes;

    QFont font;
    font.setPixelSize(std::max(6, int(std::lround(size.height() * s.size / 100.0))));
    const QFontMetricsF metrics(font);
    const int pad = std::max(2, font.pixelSize() / 4);
    const int margin = std::max(2, int(std::lround(size.height() * 0.025)));
    std::array<int, kBurnInPlaces> used {}; // height taken per place

    for (int i = 0; i < kBurnInItems; ++i) {
        const BurnInField& field = s.items[size_t(i)];
        if (!field.on)
            continue;
        QString text;
        QImage logo;
        switch (BurnInItem(i)) {
        case BurnInItem::Timecode:
            text = timecodeText(timeline.startTimecode + frame, timeline.fps);
            break;
        case BurnInItem::SourceTimecode:
            if (clip && clip->kind == ClipKind::Media) {
                const int64_t us = clip->sourceTimecodeUs
                    + std::max<int64_t>(0, clip->sourceTimeUsAt(frame, timeline.fps));
                text = timecodeText(usToFrames(us, timeline.fps), timeline.fps);
            }
            break;
        case BurnInItem::FrameNumber: text = QString::number(frame); break;
        case BurnInItem::ClipName:
            if (clip)
                text = clip->name;
            break;
        case BurnInItem::FileName:
            if (clip && media)
                text = QFileInfo(media->value(clip->mediaId)).fileName();
            break;
        case BurnInItem::Date: text = QDate::currentDate().toString(Qt::ISODate); break;
        case BurnInItem::CustomText: text = s.text; break;
        case BurnInItem::Logo:
            if (!s.logoPath.isEmpty())
                logo = logoPicture(s.logoPath);
            break;
        }
        QSize box;
        if (!logo.isNull()) {
            const int w = std::max(1, int(std::lround(size.width() * s.logoSize / 100.0)));
            box = QSize(w, std::max(1, int(std::lround(double(w) * logo.height() / logo.width()))));
        } else if (!text.isEmpty()) {
            text = metrics.elidedText(text, Qt::ElideMiddle, size.width() - 2 * (margin + pad));
            box = QSize(int(std::ceil(metrics.horizontalAdvance(text))) + 2 * pad,
                int(std::ceil(metrics.height())) + pad);
        } else {
            continue;
        }
        QImage image(box, QImage::Format_ARGB32_Premultiplied);
        image.fill(Qt::transparent);
        {
            QPainter p(&image);
            p.setOpacity(s.opacity);
            if (!logo.isNull()) {
                p.setRenderHint(QPainter::SmoothPixmapTransform);
                p.drawImage(QRect(QPoint(0, 0), box), logo);
            } else {
                p.fillRect(image.rect(), QColor(0, 0, 0, int(std::lround(s.background * 255))));
                p.setFont(font);
                p.setPen(Qt::white);
                p.drawText(image.rect(), Qt::AlignCenter, text);
            }
        }
        const int place = std::clamp(field.place, 0, kBurnInPlaces - 1);
        const int column = place % 3;
        const int row = place / 3;
        const int x = column == 0 ? margin
            : column == 1         ? (size.width() - box.width()) / 2
                                  : size.width() - margin - box.width();
        // Two items in one place stack: down from the top and the middle, up from the bottom.
        int& taken = used[size_t(place)];
        const int y = row == 0 ? margin + taken
            : row == 1         ? (size.height() - box.height()) / 2 + taken
                               : size.height() - margin - box.height() - taken;
        taken += box.height() + 2;
        boxes.append({std::move(image), QPoint(x, y)});
    }
    return boxes;
}

} // namespace kk::render
