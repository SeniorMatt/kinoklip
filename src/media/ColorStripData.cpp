// SPDX-License-Identifier: GPL-3.0-or-later
// ColorStripData — colour choice, keyframe sampling and the cache file.
#include "media/ColorStripData.h"

#include "media/VideoDecoder.h"

#include <QDataStream>
#include <QElapsedTimer>
#include <QFile>
#include <QSaveFile>

#include <algorithm>
#include <array>

namespace kk::media {

namespace {

constexpr quint32 kMagic = 0x4B4B4353; // "KKCS"
constexpr quint32 kVersion = 1;

constexpr int kHueBins = 12;
constexpr int kGreyBins = 3;
/// Below this difference of the largest and smallest channel a pixel counts as grey.
constexpr int kGreyChroma = 24;
/// Weight of a grey pixel; a coloured one weighs this plus its chroma (0..1).
constexpr double kGreyWeight = 0.04;

struct Bin
{
    double weight = 0, r = 0, g = 0, b = 0;
    void add(QRgb c, double w)
    {
        weight += w;
        r += w * qRed(c);
        g += w * qGreen(c);
        b += w * qBlue(c);
    }
    void add(const Bin& o, double share)
    {
        weight += o.weight * share;
        r += o.r * share;
        g += o.g * share;
        b += o.b * share;
    }
    QRgb color() const
    {
        return qRgb(qRound(r / weight), qRound(g / weight), qRound(b / weight));
    }
};

} // namespace

QRgb prominentColor(const QImage& source)
{
    if (source.isNull())
        return qRgb(0, 0, 0);
    QImage image = source;
    if (image.width() > 64 || image.height() > 64)
        image = image.scaled(64, 64, Qt::KeepAspectRatio, Qt::FastTransformation);
    image = image.convertToFormat(QImage::Format_ARGB32);
    std::array<Bin, kHueBins> hues {};
    std::array<Bin, kGreyBins> greys {};
    for (int y = 0; y < image.height(); ++y) {
        const QRgb* line = reinterpret_cast<const QRgb*>(image.constScanLine(y));
        for (int x = 0; x < image.width(); ++x) {
            const QRgb c = line[x];
            if (qAlpha(c) < 32)
                continue;
            const int r = qRed(c), g = qGreen(c), b = qBlue(c);
            const int mx = std::max({r, g, b});
            const int chroma = mx - std::min({r, g, b});
            if (chroma < kGreyChroma) {
                greys[size_t(std::min(kGreyBins - 1, qGray(c) * kGreyBins / 256))].add(
                    c, kGreyWeight);
                continue;
            }
            double hue = mx == r ? double(g - b) / chroma
                : mx == g        ? 2.0 + double(b - r) / chroma
                                 : 4.0 + double(r - g) / chroma;
            if (hue < 0)
                hue += 6;
            hues[size_t(int(hue * kHueBins / 6.0 + 0.5) % kHueBins)].add(
                c, kGreyWeight + chroma / 255.0);
        }
    }
    Bin best;
    // A hue counts with half of its two neighbours, so a colour on a border is not split.
    for (int i = 0; i < kHueBins; ++i) {
        Bin sum = hues[size_t(i)];
        sum.add(hues[size_t((i + 1) % kHueBins)], 0.5);
        sum.add(hues[size_t((i + kHueBins - 1) % kHueBins)], 0.5);
        if (sum.weight > best.weight)
            best = sum;
    }
    for (const Bin& grey : greys)
        if (grey.weight > best.weight)
            best = grey;
    return best.weight > 0 ? best.color() : qRgb(0, 0, 0);
}

QRgb ColorStripData::colorAt(int64_t us) const
{
    if (timesUs.empty() || colors.size() != timesUs.size())
        return qRgb(0, 0, 0);
    const auto it = std::upper_bound(timesUs.begin(), timesUs.end(), us);
    if (it == timesUs.begin())
        return colors.front();
    if (it == timesUs.end())
        return colors.back();
    const size_t i = size_t(it - timesUs.begin());
    const double f = double(us - timesUs[i - 1]) / double(timesUs[i] - timesUs[i - 1]);
    const QRgb a = colors[i - 1], b = colors[i];
    const auto mix = [f](int x, int y) { return int(x + (y - x) * f + 0.5); };
    return qRgb(mix(qRed(a), qRed(b)), mix(qGreen(a), qGreen(b)), mix(qBlue(a), qBlue(b)));
}

std::shared_ptr<ColorStripData> computeColorStrip(const QString& path,
    const std::function<bool()>& keepGoing,
    const std::function<void(std::shared_ptr<const ColorStripData>)>& progress)
{
    VideoDecoder decoder;
    decoder.setThreadCount(1);
    decoder.setHwAccel(HwAccelMode::Off);
    if (!decoder.open(path))
        return nullptr;
    // Colours do not need every frame.
    decoder.setSkipNonReference(true);
    const MediaInfo info = decoder.info();
    const QSize small(64, 36);
    auto data = std::make_shared<ColorStripData>();
    const int64_t duration = info.isStillImage ? 0 : std::max<int64_t>(info.durationUs, 0);
    const int64_t step = std::max<int64_t>(1'000'000, duration / 300);
    const int64_t coarse = std::max<int64_t>(5'000'000, duration / 48);
    int64_t extraFrames = 0;
    QElapsedTimer sinceProgress;
    sinceProgress.start();
    for (int64_t t = 0; t == 0 || t < duration; t += step) {
        if (keepGoing && !keepGoing())
            return nullptr;
        QImage image = decoder.frameAt(t, small, VideoDecoder::Accuracy::NearestKeyframe);
        int64_t at = decoder.lastFrameTimeUs();
        if (!data->timesUs.empty() && at <= data->timesUs.back()
            && t - data->timesUs.back() >= coarse && extraFrames < kColorStripExtraFrames) {
            // No keyframe for a while: decode up to this point.
            const int64_t before = decoder.decodedFrameCount();
            const int64_t left = kColorStripExtraFrames - extraFrames;
            const bool ready = decoder.prepareFrame(t, [&] {
                return decoder.decodedFrameCount() - before > left
                    || (keepGoing && !keepGoing());
            });
            extraFrames += std::max<int64_t>(1, decoder.decodedFrameCount() - before);
            if (ready) {
                image = decoder.frameAt(t, small);
                at = decoder.lastFrameTimeUs();
            }
        }
        if (image.isNull() || (!data->timesUs.empty() && at <= data->timesUs.back()))
            continue;
        data->timesUs.push_back(std::max<int64_t>(at, 0));
        data->colors.push_back(prominentColor(image));
        if (progress && sinceProgress.elapsed() >= 1000) {
            sinceProgress.restart();
            progress(std::make_shared<ColorStripData>(*data));
        }
    }
    if (data->timesUs.empty())
        return nullptr;
    return data;
}

bool saveColorStrip(const ColorStripData& data, const QString& filePath)
{
    QSaveFile file(filePath);
    if (!file.open(QIODevice::WriteOnly))
        return false;
    QDataStream out(&file);
    out.setVersion(QDataStream::Qt_6_4);
    out << kMagic << kVersion << qint32(data.size());
    for (size_t i = 0; i < data.timesUs.size(); ++i)
        out << qint64(data.timesUs[i]) << quint32(data.colors[i]);
    return out.status() == QDataStream::Ok && file.commit();
}

std::shared_ptr<ColorStripData> loadColorStrip(const QString& filePath)
{
    QFile file(filePath);
    if (!file.open(QIODevice::ReadOnly))
        return nullptr;
    QDataStream in(&file);
    in.setVersion(QDataStream::Qt_6_4);
    quint32 magic = 0, version = 0;
    qint32 count = 0;
    in >> magic >> version >> count;
    if (magic != kMagic || version != kVersion || count <= 0 || count > 100000)
        return nullptr;
    auto data = std::make_shared<ColorStripData>();
    for (qint32 i = 0; i < count; ++i) {
        qint64 time = 0;
        quint32 color = 0;
        in >> time >> color;
        if (in.status() != QDataStream::Ok || (i > 0 && time <= data->timesUs.back()))
            return nullptr;
        data->timesUs.push_back(time);
        data->colors.push_back(color);
    }
    return data;
}

} // namespace kk::media
