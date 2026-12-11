// SPDX-License-Identifier: GPL-3.0-or-later
// Preprocess implementation. See the header.
#include "compositing/tracking/Preprocess.h"

#include "core/Animation.h"
#include "core/NodeRegistry.h"

#include <algorithm>
#include <cmath>

namespace kk::tracking {

namespace {

constexpr double kNormalizeFloor = 1e-4; ///< variance floor: flat areas stay grey, noise is not boosted

/// Gaussian blur, separable, edges repeat the border pixel.
GrayImage gaussianBlur(const GrayImage& in, double sigma)
{
    const int radius = std::max(1, int(std::ceil(3.0 * sigma)));
    std::vector<float> kernel(size_t(2 * radius + 1));
    double sum = 0;
    for (int i = -radius; i <= radius; ++i) {
        const double v = std::exp(-0.5 * double(i) * double(i) / (sigma * sigma));
        kernel[size_t(i + radius)] = float(v);
        sum += v;
    }
    for (float& k : kernel)
        k = float(k / sum);
    GrayImage tmp = in, out = in;
    for (int y = 0; y < in.height; ++y) {
        for (int x = 0; x < in.width; ++x) {
            float acc = 0;
            for (int i = -radius; i <= radius; ++i)
                acc += kernel[size_t(i + radius)] * in.at(std::clamp(x + i, 0, in.width - 1), y);
            tmp.data[size_t(y) * size_t(in.width) + size_t(x)] = acc;
        }
    }
    for (int y = 0; y < in.height; ++y) {
        for (int x = 0; x < in.width; ++x) {
            float acc = 0;
            for (int i = -radius; i <= radius; ++i)
                acc += kernel[size_t(i + radius)] * tmp.at(x, std::clamp(y + i, 0, in.height - 1));
            out.data[size_t(y) * size_t(in.width) + size_t(x)] = acc;
        }
    }
    return out;
}

/// Box mean over (2 r + 1)^2 pixels, edges repeat the border pixel (running sums).
std::vector<double> boxMean(const std::vector<double>& in, int w, int h, int r)
{
    std::vector<double> tmp(in.size()), out(in.size());
    const double n = 2.0 * r + 1.0;
    for (int y = 0; y < h; ++y) {
        const double* row = in.data() + size_t(y) * size_t(w);
        double acc = 0;
        for (int i = -r; i <= r; ++i)
            acc += row[std::clamp(i, 0, w - 1)];
        for (int x = 0; x < w; ++x) {
            tmp[size_t(y) * size_t(w) + size_t(x)] = acc / n;
            acc += row[std::clamp(x + r + 1, 0, w - 1)] - row[std::clamp(x - r, 0, w - 1)];
        }
    }
    for (int x = 0; x < w; ++x) {
        double acc = 0;
        for (int i = -r; i <= r; ++i)
            acc += tmp[size_t(std::clamp(i, 0, h - 1)) * size_t(w) + size_t(x)];
        for (int y = 0; y < h; ++y) {
            out[size_t(y) * size_t(w) + size_t(x)] = acc / n;
            acc += tmp[size_t(std::clamp(y + r + 1, 0, h - 1)) * size_t(w) + size_t(x)]
                - tmp[size_t(std::clamp(y - r, 0, h - 1)) * size_t(w) + size_t(x)];
        }
    }
    return out;
}

/// Local contrast normalisation: (v - local mean) / local standard deviation, mapped so that
/// +-2 standard deviations span the 0 .. 1 range.
void normalizeLocally(GrayImage& g)
{
    const int r = std::max(4, std::min(g.width, g.height) / 24);
    std::vector<double> v(g.data.begin(), g.data.end()), v2(g.data.size());
    for (size_t i = 0; i < v.size(); ++i)
        v2[i] = v[i] * v[i];
    const std::vector<double> mean = boxMean(v, g.width, g.height, r);
    const std::vector<double> meanSq = boxMean(v2, g.width, g.height, r);
    for (size_t i = 0; i < v.size(); ++i) {
        const double var = std::max(0.0, meanSq[i] - mean[i] * mean[i]);
        const double z = (v[i] - mean[i]) / std::sqrt(var + kNormalizeFloor);
        g.data[i] = float(std::clamp(0.5 + z * 0.25, 0.0, 1.0));
    }
}

} // namespace

GrayImage channelImage(const QImage& image, TrackChannel channel)
{
    if (channel == TrackChannel::Luma)
        return grayFromImage(image);
    GrayImage out;
    if (image.isNull())
        return out;
    const QImage rgb = image.format() == QImage::Format_ARGB32_Premultiplied
        ? image
        : image.convertToFormat(QImage::Format_ARGB32_Premultiplied);
    out.width = rgb.width();
    out.height = rgb.height();
    out.data.resize(size_t(out.width) * size_t(out.height));
    for (int y = 0; y < out.height; ++y) {
        const auto* line = reinterpret_cast<const QRgb*>(rgb.constScanLine(y));
        for (int x = 0; x < out.width; ++x) {
            const QRgb c = line[x];
            const int v = channel == TrackChannel::Red ? qRed(c)
                : channel == TrackChannel::Green       ? qGreen(c)
                                                       : qBlue(c);
            out.data[size_t(y) * size_t(out.width) + size_t(x)] = float(v) / 255.0f;
        }
    }
    return out;
}

GrayImage preprocessGray(const GrayImage& gray, const Preprocess& pre)
{
    Preprocess plain = pre;
    plain.channel = TrackChannel::Luma;
    if (gray.isEmpty() || plain.isDefault())
        return gray;
    GrayImage g = pre.blur > 0.01 ? gaussianBlur(gray, pre.blur) : gray;
    if (pre.normalize)
        normalizeLocally(g);
    const bool levels = pre.blackPoint != 0 || pre.whitePoint != 1 || pre.gamma != 1;
    if (levels) {
        const double black = pre.blackPoint;
        const double range = std::max(1e-3, pre.whitePoint - pre.blackPoint);
        const double inv = 1.0 / std::max(0.01, pre.gamma);
        for (float& v : g.data) {
            const double t = std::clamp((double(v) - black) / range, 0.0, 1.0);
            v = float(inv == 1.0 ? t : std::pow(t, inv));
        }
    }
    if (pre.threshold) {
        for (float& v : g.data)
            v = v >= pre.thresholdLevel ? 1.0f : 0.0f;
    }
    if (pre.invert) {
        for (float& v : g.data)
            v = 1.0f - v;
    }
    return g;
}

GrayImage preprocessedImage(const QImage& image, const Preprocess& pre)
{
    return preprocessGray(channelImage(image, pre.channel), pre);
}

QImage grayToImage(const GrayImage& gray)
{
    if (gray.isEmpty())
        return {};
    QImage out(gray.width, gray.height, QImage::Format_ARGB32_Premultiplied);
    for (int y = 0; y < gray.height; ++y) {
        auto* line = reinterpret_cast<QRgb*>(out.scanLine(y));
        for (int x = 0; x < gray.width; ++x) {
            const int v = std::clamp(int(std::lround(gray.at(x, y) * 255.0f)), 0, 255);
            line[x] = qRgb(v, v, v);
        }
    }
    return out;
}

QImage showPreprocessed(const QImage& image, const Preprocess& pre)
{
    if (image.isNull() || pre.isDefault())
        return image;
    QImage out = grayToImage(preprocessedImage(image, pre));
    // Keep the transparency of the picture (the grey values are not premultiplied by it).
    const QImage src = image.convertToFormat(QImage::Format_ARGB32_Premultiplied);
    for (int y = 0; y < out.height(); ++y) {
        auto* line = reinterpret_cast<QRgb*>(out.scanLine(y));
        const auto* in = reinterpret_cast<const QRgb*>(src.constScanLine(y));
        for (int x = 0; x < out.width(); ++x) {
            const int a = qAlpha(in[x]);
            line[x] = qRgba(qRed(line[x]) * a / 255, qGreen(line[x]) * a / 255,
                qBlue(line[x]) * a / 255, a);
        }
    }
    return out;
}

QString channelId(TrackChannel channel)
{
    switch (channel) {
    case TrackChannel::Red:
        return QStringLiteral("red");
    case TrackChannel::Green:
        return QStringLiteral("green");
    case TrackChannel::Blue:
        return QStringLiteral("blue");
    case TrackChannel::Luma:
        break;
    }
    return QStringLiteral("luma");
}

TrackChannel channelFromId(const QString& id)
{
    if (id == QLatin1String("red"))
        return TrackChannel::Red;
    if (id == QLatin1String("green"))
        return TrackChannel::Green;
    if (id == QLatin1String("blue"))
        return TrackChannel::Blue;
    return TrackChannel::Luma;
}

Preprocess preprocessFromParams(const ParamSet& p)
{
    namespace k = nodekeys;
    Preprocess pre;
    pre.channel = channelFromId(p.staticValue(k::PpChannel, QStringLiteral("luma")).toString());
    pre.normalize = p.staticValue(k::PpNormalize, false).toBool();
    pre.blackPoint = p.value(k::PpBlack, 0, 0.0);
    pre.whitePoint = p.value(k::PpWhite, 0, 1.0);
    pre.gamma = p.value(k::PpGamma, 0, 1.0);
    pre.threshold = p.staticValue(k::PpThreshold, false).toBool();
    pre.thresholdLevel = p.value(k::PpThresholdLevel, 0, 0.5);
    pre.invert = p.staticValue(k::PpInvert, false).toBool();
    pre.blur = p.value(k::PpBlur, 0, 0.0);
    return pre;
}

} // namespace kk::tracking
