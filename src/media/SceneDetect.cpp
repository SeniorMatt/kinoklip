// SPDX-License-Identifier: GPL-3.0-or-later
#include "media/SceneDetect.h"

#include "media/VideoDecoder.h"

#include <algorithm>
#include <cmath>

namespace kk::media::scenedetect {

double meanAbsDiff(const QImage& a, const QImage& b)
{
    if (a.isNull() || a.size() != b.size() || a.format() != QImage::Format_Grayscale8
        || b.format() != QImage::Format_Grayscale8)
        return 0.0;
    qint64 sum = 0;
    for (int y = 0; y < a.height(); ++y) {
        const uchar* p = a.constScanLine(y);
        const uchar* q = b.constScanLine(y);
        for (int x = 0; x < a.width(); ++x)
            sum += std::abs(int(p[x]) - int(q[x]));
    }
    return double(sum) / double(std::max<qint64>(1, qint64(a.width()) * a.height()));
}

double sceneScore(double mafd, double previousMafd)
{
    return std::clamp(std::min(mafd, std::abs(mafd - previousMafd)) / 100.0, 0.0, 1.0);
}

QVector<int> cutsFromScores(const QVector<double>& scores, double threshold, int minGapFrames)
{
    QVector<int> cuts;
    int last = -(1 << 30);
    for (int i = 0; i < scores.size(); ++i) {
        if (scores[i] >= threshold && i - last >= std::max(1, minGapFrames)) {
            cuts << i;
            last = i;
        }
    }
    return cuts;
}

QVector<int64_t> detectCuts(const QString& path, int64_t startUs, int64_t endUs, double threshold,
    const std::function<bool()>& stop, const std::function<void(double)>& progress)
{
    QVector<int64_t> out;
    VideoDecoder decoder;
    if (!decoder.open(path) || !decoder.info().hasVideo || endUs <= startUs)
        return out;
    const auto& rate = decoder.info().frameRate;
    const double fps = rate.isValid() ? double(rate.num) / double(rate.den) : 25.0;
    const double stepUs = 1e6 / std::max(1.0, fps);
    QVector<double> scores;
    QVector<int64_t> times;
    QImage previous;
    double previousMafd = 0.0;
    const int64_t count = int64_t(std::ceil(double(endUs - startUs) / stepUs));
    for (int64_t i = 0; i < count; ++i) {
        if (stop && stop())
            break;
        const int64_t t = startUs + int64_t(std::llround(double(i) * stepUs));
        const QImage frame = decoder.frameAt(t, QSize(64, 0))
                                 .convertToFormat(QImage::Format_Grayscale8);
        if (frame.isNull())
            break;
        const int64_t shown = std::max<int64_t>(t, decoder.lastFrameTimeUs());
        if (!previous.isNull() && previous.size() == frame.size()) {
            const double mafd = meanAbsDiff(frame, previous);
            scores << sceneScore(mafd, previousMafd);
            times << shown;
            previousMafd = mafd;
        }
        previous = frame;
        if (progress && (i & 15) == 0)
            progress(double(i) / double(std::max<int64_t>(1, count)));
    }
    for (const int i : cutsFromScores(scores, threshold))
        out << times[i];
    return out;
}

} // namespace kk::media::scenedetect
