// SPDX-License-Identifier: GPL-3.0-or-later
#include "reframe/SubjectFinder.h"

#include <algorithm>
#include <cmath>

namespace kk::reframe {

void SubjectFinder::reset()
{
    m_previous.clear();
    m_histogram.clear();
    m_hasLast = false;
}

Subject SubjectFinder::find(const QImage& picture, bool* cut)
{
    if (cut)
        *cut = false;
    if (picture.isNull())
        return m_hasLast ? m_last : Subject {};
    const QImage img
        = picture.scaled(96, 96, Qt::KeepAspectRatio, Qt::SmoothTransformation)
              .convertToFormat(QImage::Format_RGB32);
    const int w = img.width(), h = img.height(), n = w * h;
    std::vector<float> grey(n), hist(64, 0.0f);
    double mean[3] = {0, 0, 0};
    for (int y = 0; y < h; ++y) {
        const auto* line = reinterpret_cast<const QRgb*>(img.constScanLine(y));
        for (int x = 0; x < w; ++x) {
            const int r = qRed(line[x]), g = qGreen(line[x]), b = qBlue(line[x]);
            grey[y * w + x] = float(0.299 * r + 0.587 * g + 0.114 * b);
            hist[(r >> 6) * 16 + (g >> 6) * 4 + (b >> 6)] += 1.0f / n;
            mean[0] += r;
            mean[1] += g;
            mean[2] += b;
        }
    }
    for (double& m : mean)
        m /= n;

    bool isCut = false;
    std::vector<float> motion(n, 0.0f);
    if (m_previous.size() == grey.size()) {
        double histogram = 0, change = 0;
        for (int i = 0; i < 64; ++i)
            histogram += std::abs(hist[i] - m_histogram[i]) / 2;
        for (int i = 0; i < n; ++i)
            change += std::abs(grey[i] - m_previous[i]);
        change /= n;
        isCut = (histogram > 0.4 && change > 20) || change > 70;
        if (!isCut) {
            for (int i = 0; i < n; ++i) // the average change (a fade, noise) does not count
                motion[i] = std::clamp(
                    float(std::abs(grey[i] - m_previous[i]) - change - 8) / 40.0f, 0.0f, 1.0f);
        }
    }
    m_previous = grey;
    m_histogram = hist;
    if (isCut)
        m_hasLast = false;
    if (cut)
        *cut = isCut;

    std::vector<float> score(n);
    float best = 0;
    for (int y = 0; y < h; ++y) {
        const auto* line = reinterpret_cast<const QRgb*>(img.constScanLine(y));
        for (int x = 0; x < w; ++x) {
            const int i = y * w + x;
            const int r = qRed(line[x]), g = qGreen(line[x]), b = qBlue(line[x]);
            // Colour that differs from the picture's average (Achanta et al., frequency-tuned
            // saliency, without the blur).
            const double contrast = std::sqrt((r - mean[0]) * (r - mean[0])
                + (g - mean[1]) * (g - mean[1]) + (b - mean[2]) * (b - mean[2]));
            // Skin-like chroma (Chai and Ngan's Cb/Cr box).
            const double cb = 128 - 0.169 * r - 0.331 * g + 0.5 * b;
            const double cr = 128 + 0.5 * r - 0.419 * g - 0.081 * b;
            const bool skin = cb >= 77 && cb <= 127 && cr >= 137 && cr <= 173 && grey[i] > 50;
            const double dx = (x + 0.5) / w - 0.5, dy = (y + 0.5) / h - 0.5;
            const double centre = 0.55 + 0.45 * std::exp(-(dx * dx + dy * dy) / 0.18);
            score[i] = float(
                (std::min(1.0, contrast / 160) + (skin ? 0.35 : 0.0) + 0.8 * motion[i]) * centre);
            best = std::max(best, score[i]);
        }
    }

    // The strongest connected area (two separate things are not averaged into the gap).
    Subject found;
    double bestValue = 0;
    if (best > 0.15f) {
        const float threshold = best * 0.55f;
        std::vector<char> done(n, 0);
        std::vector<int> stack;
        for (int start = 0; start < n; ++start) {
            if (done[start] || score[start] < threshold)
                continue;
            double sum = 0, sx = 0, sy = 0;
            stack.assign(1, start);
            done[start] = 1;
            while (!stack.empty()) {
                const int i = stack.back();
                stack.pop_back();
                const int x = i % w, y = i / w;
                sum += score[i];
                sx += score[i] * (x + 0.5);
                sy += score[i] * (y + 0.5);
                const int next[4] = {x > 0 ? i - 1 : -1, x + 1 < w ? i + 1 : -1,
                    y > 0 ? i - w : -1, y + 1 < h ? i + w : -1};
                for (const int j : next) {
                    if (j >= 0 && !done[j] && score[j] >= threshold) {
                        done[j] = 1;
                        stack.push_back(j);
                    }
                }
            }
            const double cx = sx / sum / w, cy = sy / sum / h;
            double value = sum;
            if (m_hasLast) { // stay with the same thing
                const double d = (cx - m_last.x) * (cx - m_last.x)
                    + (cy - m_last.y) * (cy - m_last.y);
                value *= 1.0 + 2.0 * std::exp(-d / 0.02);
            }
            if (value > bestValue) {
                bestValue = value;
                found = {cx, cy, std::min(1.0, double(best))};
            }
        }
    }
    if (found.weight <= 0 && m_hasLast)
        found = {m_last.x, m_last.y, 0.0};
    m_last = found;
    m_hasLast = true;
    return found;
}

} // namespace kk::reframe
