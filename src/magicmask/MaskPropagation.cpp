// SPDX-License-Identifier: GPL-3.0-or-later
#include "magicmask/MaskPropagation.h"

#include "matting/MatteMath.h"

#include <algorithm>
#include <climits>
#include <cmath>
#include <vector>

namespace kk::magicmask {

namespace {
constexpr uchar kOn = 128;
/// The mask size change from one frame to the next that counts as a drift.
constexpr double kDriftLow = 0.4, kDriftHigh = 2.5;
/// Distance transform is taken on a picture at most this wide: the point only needs to be deep
/// inside the mask, not exact.
constexpr int kDistanceEdge = 160;
} // namespace

double coverage(const QImage& mask)
{
    if (mask.isNull() || mask.format() != QImage::Format_Grayscale8)
        return 0.0;
    qint64 on = 0;
    for (int y = 0; y < mask.height(); ++y) {
        const uchar* row = mask.constScanLine(y);
        for (int x = 0; x < mask.width(); ++x)
            on += row[x] >= kOn;
    }
    return double(on) / (double(mask.width()) * mask.height());
}

double maskIou(const QImage& a, const QImage& b)
{
    if (a.isNull() || b.isNull() || a.size() != b.size() || a.format() != QImage::Format_Grayscale8
        || b.format() != QImage::Format_Grayscale8)
        return 0.0;
    qint64 inter = 0, uni = 0;
    for (int y = 0; y < a.height(); ++y) {
        const uchar* ra = a.constScanLine(y);
        const uchar* rb = b.constScanLine(y);
        for (int x = 0; x < a.width(); ++x) {
            const bool pa = ra[x] >= kOn, pb = rb[x] >= kOn;
            inter += pa && pb;
            uni += pa || pb;
        }
    }
    return uni == 0 ? 0.0 : double(inter) / double(uni);
}

PromptSet promptsFromMask(const QImage& mask, int growPercent)
{
    PromptSet out;
    if (mask.isNull() || mask.format() != QImage::Format_Grayscale8)
        return out;
    int x0 = INT_MAX, y0 = INT_MAX, x1 = -1, y1 = -1;
    for (int y = 0; y < mask.height(); ++y) {
        const uchar* row = mask.constScanLine(y);
        for (int x = 0; x < mask.width(); ++x)
            if (row[x] >= kOn) {
                x0 = std::min(x0, x);
                x1 = std::max(x1, x);
                y0 = std::min(y0, y);
                y1 = std::max(y1, y);
            }
    }
    if (x1 < 0)
        return out;
    const int gx = (x1 - x0 + 1) * growPercent / 100, gy = (y1 - y0 + 1) * growPercent / 100;
    out.box = QRect(QPoint(std::max(0, x0 - gx), std::max(0, y0 - gy)),
        QPoint(std::min(mask.width() - 1, x1 + gx), std::min(mask.height() - 1, y1 + gy)));

    // Deepest point: two-pass chamfer distance to the nearest off pixel, on a small copy.
    const double scale
        = std::min(1.0, double(kDistanceEdge) / std::max(mask.width(), mask.height()));
    const int w = std::max(1, int(mask.width() * scale)),
              h = std::max(1, int(mask.height() * scale));
    const QImage small
        = scale < 1.0 ? mask.scaled(w, h, Qt::IgnoreAspectRatio, Qt::FastTransformation) : mask;
    std::vector<int> d(size_t(w) * h);
    constexpr int kBig = 1 << 20;
    for (int y = 0; y < h; ++y) {
        const uchar* row = small.constScanLine(y);
        for (int x = 0; x < w; ++x)
            d[size_t(y) * w + x] = row[x] >= kOn ? kBig : 0;
    }
    auto at = [&](int x, int y) { return d[size_t(y) * w + x]; };
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            int& v = d[size_t(y) * w + x];
            if (v == 0)
                continue;
            // The picture border counts as background.
            v = std::min(
                {v, x == 0 || y == 0 ? 1 : at(x - 1, y) + 1, x == 0 ? 1 : at(x, y - 1) + 1});
            if (y == 0)
                v = 1;
        }
    for (int y = h - 1; y >= 0; --y)
        for (int x = w - 1; x >= 0; --x) {
            int& v = d[size_t(y) * w + x];
            if (v == 0)
                continue;
            v = std::min({v, x == w - 1 || y == h - 1 ? 1 : at(x + 1, y) + 1,
                y == h - 1 ? 1 : at(x, y + 1) + 1});
        }
    int best = 0;
    QPoint bestAt;
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x)
            if (at(x, y) > best && at(x, y) < kBig) {
                best = at(x, y);
                bestAt = {x, y};
            }
    if (best > 0)
        out.points.push_back(
            {QPoint(int((bestAt.x() + 0.5) / scale), int((bestAt.y() + 0.5) / scale)), true});
    else
        out.points.push_back({out.box.center(), true});
    return out;
}

QImage softenedMask(const QImage& mask, double softness)
{
    if (mask.isNull() || softness <= 0.0)
        return mask;
    // 100 = a 16th of the size: an edge about 3 % of the picture wide.
    const double factor = 1.0 + std::clamp(softness, 0.0, 100.0) * 0.15;
    const int w = std::max(2, int(mask.width() / factor)),
              h = std::max(2, int(mask.height() / factor));
    return mask.scaled(w, h, Qt::IgnoreAspectRatio, Qt::SmoothTransformation)
        .scaled(mask.size(), Qt::IgnoreAspectRatio, Qt::SmoothTransformation)
        .convertToFormat(QImage::Format_Grayscale8);
}

std::vector<float> samMaskHint(const QImage& prior, int width, int height, float* hasHint)
{
    std::vector<float> hint(size_t(kSamHint) * kSamHint, -kSamHintLogit);
    if (hasHint)
        *hasHint = 0.0f;
    if (prior.isNull() || prior.format() != QImage::Format_Grayscale8 || width < 1 || height < 1)
        return std::vector<float>(size_t(kSamHint) * kSamHint, 0.0f);
    const double toHint = double(kSamHint) / std::max(width, height);
    const int hw = std::clamp(int(width * toHint + 0.5), 1, kSamHint);
    const int hh = std::clamp(int(height * toHint + 0.5), 1, kSamHint);
    const QImage s = prior.scaled(hw, hh, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
    for (int y = 0; y < hh; ++y)
        for (int x = 0; x < hw; ++x)
            hint[size_t(y) * kSamHint + x] = (s.constScanLine(y)[x] / 255.0f - 0.5f) * 2.0f * kSamHintLogit;
    if (hasHint)
        *hasHint = 1.0f;
    return hint;
}

QImage keepWithinBand(const QImage& refined, const QImage& original, int radius)
{
    if (refined.isNull() || refined.size() != original.size() || radius < 1
        || refined.format() != QImage::Format_Grayscale8
        || original.format() != QImage::Format_Grayscale8)
        return refined;
    const int w = refined.width(), h = refined.height();
    // Running minimum and maximum of the original over (2r+1) x (2r+1), rows then columns.
    std::vector<uchar> lo(size_t(w) * h), hi(size_t(w) * h), tlo(size_t(w) * h), thi(size_t(w) * h);
    for (int y = 0; y < h; ++y) {
        const uchar* s = original.constScanLine(y);
        for (int x = 0; x < w; ++x) {
            const int a = std::max(0, x - radius), b = std::min(w - 1, x + radius);
            const auto [mn, mx] = std::minmax_element(s + a, s + b + 1);
            tlo[size_t(y) * w + x] = *mn;
            thi[size_t(y) * w + x] = *mx;
        }
    }
    for (int x = 0; x < w; ++x) {
        for (int y = 0; y < h; ++y) {
            const int a = std::max(0, y - radius), b = std::min(h - 1, y + radius);
            uchar mn = 255, mx = 0;
            for (int k = a; k <= b; ++k) {
                mn = std::min(mn, tlo[size_t(k) * w + x]);
                mx = std::max(mx, thi[size_t(k) * w + x]);
            }
            lo[size_t(y) * w + x] = mn;
            hi[size_t(y) * w + x] = mx;
        }
    }
    QImage out(w, h, QImage::Format_Grayscale8);
    for (int y = 0; y < h; ++y) {
        const uchar* r = refined.constScanLine(y);
        uchar* d = out.scanLine(y);
        for (int x = 0; x < w; ++x)
            d[x] = std::clamp(r[x], lo[size_t(y) * w + x], hi[size_t(y) * w + x]);
    }
    return out;
}

QImage matteEdges(const QImage& mask, const QImage& matte, int radius)
{
    if (mask.isNull() || matte.isNull() || matte.size() != mask.size() || radius < 1
        || mask.format() != QImage::Format_Grayscale8
        || matte.format() != QImage::Format_Grayscale8)
        return {};
    // Agreement is measured in the box of the mask only: a matting model also finds other
    // people elsewhere in the picture.
    const PromptSet around = promptsFromMask(mask, 10);
    if (around.box.isNull())
        return {};
    if (maskIou(mask.copy(around.box), matte.copy(around.box)) < 0.7)
        return {};
    return keepWithinBand(matte, mask, radius);
}

QMap<int, QImage> propagate(MaskSegmenter& segmenter, const FrameSource& frames,
    const PromptSet& prompts, Direction direction, const PropagateOptions& o,
    const ProgressFn& progress)
{
    QMap<int, QImage> result;
    const int step = direction == Direction::Forward ? 1 : -1;
    const int end = direction == Direction::Forward ? o.lastFrame : o.firstFrame;
    const int total = std::abs(end - o.startFrame) + 1;
    PromptSet current = prompts;
    QImage prior;
    int done = 0;
    bool memory = false;
    // Frames on which a remembered subject was out of sight: kept until it comes back.
    QMap<int, QImage> gone;
    auto keep = [&](int f, const QImage& m) {
        result.insert(f, m);
        if (o.onMask)
            o.onMask(f, m);
    };
    for (int f = o.startFrame; step > 0 ? f <= end : f >= end; f += step) {
        const QImage picture = frames(f);
        if (picture.isNull() || !segmenter.setImage(picture))
            break;
        QImage m;
        if (memory) {
            m = segmenter.follow();
        } else {
            // The first frame carries the user's prompts as they are; later frames are guided by
            // the neighbour's mask.
            m = segmenter.mask(current, prior);
        }
        if (m.isNull())
            break;
        // A model without a memory that drifts onto a part of the subject (or the background)
        // shows as a sudden change of the mask's size: ask again with the box alone and no hint,
        // keep the answer that is closer to the neighbour's size.
        if (!memory && !prior.isNull() && !current.box.isNull()) {
            const double before = coverage(prior);
            auto deviation = [before](double c) {
                return c <= 0.0 || before <= 0.0 ? 1e9 : std::abs(std::log(c / before));
            };
            const double after = coverage(m);
            if (before > 0.0 && (after < before * kDriftLow || after > before * kDriftHigh)) {
                PromptSet boxOnly;
                boxOnly.box = current.box;
                const QImage alt = segmenter.mask(boxOnly, QImage());
                if (!alt.isNull() && deviation(coverage(alt)) < deviation(after))
                    m = alt;
            }
        }
        if (f == o.startFrame && coverage(m) >= o.minCoverage)
            memory = segmenter.remember();
        if (o.refineRadius > 0) {
            const QImage model = m.convertToFormat(QImage::Format_Grayscale8);
            m = keepWithinBand(
                matting::refineMatte(model, picture, o.refineRadius, o.refineEps), model,
                o.refineRadius);
        }
        const bool visible = coverage(m) >= o.minCoverage;
        if (visible && o.refineEdges) {
            const QImage soft = o.refineEdges(picture, m);
            if (!soft.isNull())
                m = soft;
        }
        if (!visible) {
            if (!memory || gone.size() >= o.maxFramesGone)
                break;
            gone.insert(f, m);
        } else {
            for (auto it = gone.cbegin(); it != gone.cend(); ++it)
                keep(it.key(), it.value());
            gone.clear();
            keep(f, m);
            prior = m;
            if (!memory)
                current = promptsFromMask(m);
        }
        ++done;
        if (progress && !progress(done, total))
            break;
    }
    return result;
}

} // namespace kk::magicmask
