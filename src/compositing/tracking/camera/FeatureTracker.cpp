// SPDX-License-Identifier: GPL-3.0-or-later
#include "compositing/tracking/camera/FeatureTracker.h"
#include "compositing/tracking/camera/CameraMath.h"

#include <algorithm>
#include <cmath>

namespace kk::camtrack {

using tracking::GrayImage;

namespace {

constexpr int kRadius = 7; ///< of the window that is matched
constexpr int kSide = 2 * kRadius + 1;
constexpr int kLook = 9; ///< radius of the window kept from the first sight of a feature
constexpr int kLookSide = 2 * kLook + 1;

float bilinear(const GrayImage& g, float x, float y)
{
    x = std::clamp(x, 0.0f, float(g.width - 1));
    y = std::clamp(y, 0.0f, float(g.height - 1));
    const int x0 = std::min(int(x), std::max(0, g.width - 2)), y0 = std::min(int(y), std::max(0, g.height - 2));
    const int x1 = std::min(x0 + 1, g.width - 1), y1 = std::min(y0 + 1, g.height - 1);
    const float fx = x - x0, fy = y - y0;
    const float top = g.at(x0, y0) + fx * (g.at(x1, y0) - g.at(x0, y0));
    const float bottom = g.at(x0, y1) + fx * (g.at(x1, y1) - g.at(x0, y1));
    return top + fy * (bottom - top);
}

/// Lucas-Kanade: where the window of @p from around (x, y) is in @p to, coarse to fine.
bool flow(const std::vector<GrayImage>& from, const std::vector<GrayImage>& to, float x, float y,
    float& outX, float& outY)
{
    float dx = 0, dy = 0;
    float t[kSide * kSide], gx[kSide * kSide], gy[kSide * kSide];
    for (int level = int(from.size()) - 1; level >= 0; --level) {
        const float s = float(1 << level);
        // A pixel of a halved picture covers two of the finer one: its centre is half a pixel in.
        const float cx = (x + 0.5f) / s - 0.5f, cy = (y + 0.5f) / s - 0.5f;
        const GrayImage &a = from[size_t(level)], &b = to[size_t(level)];
        float a11 = 0, a12 = 0, a22 = 0, meanT = 0;
        for (int j = 0, k = 0; j < kSide; ++j) {
            for (int i = 0; i < kSide; ++i, ++k) {
                const float px = cx + i - kRadius, py = cy + j - kRadius;
                t[k] = bilinear(a, px, py);
                gx[k] = 0.5f * (bilinear(a, px + 1, py) - bilinear(a, px - 1, py));
                gy[k] = 0.5f * (bilinear(a, px, py + 1) - bilinear(a, px, py - 1));
                meanT += t[k];
                a11 += gx[k] * gx[k];
                a12 += gx[k] * gy[k];
                a22 += gy[k] * gy[k];
            }
        }
        meanT /= kSide * kSide;
        const float d = a11 * a22 - a12 * a12;
        if (d < 1e-7f)
            return false;
        float w[kSide * kSide];
        for (int it = 0; it < 20; ++it) {
            float meanW = 0;
            for (int j = 0, k = 0; j < kSide; ++j) {
                for (int i = 0; i < kSide; ++i, ++k) {
                    w[k] = bilinear(b, cx + dx / s + i - kRadius, cy + dy / s + j - kRadius);
                    meanW += w[k];
                }
            }
            meanW /= kSide * kSide;
            float bx = 0, by = 0;
            for (int k = 0; k < kSide * kSide; ++k) {
                const float e = (t[k] - meanT) - (w[k] - meanW);
                bx += e * gx[k];
                by += e * gy[k];
            }
            const float ux = (a22 * bx - a12 * by) / d, uy = (a11 * by - a12 * bx) / d;
            dx += ux * s;
            dy += uy * s;
            if (std::abs(ux) < 0.01f && std::abs(uy) < 0.01f)
                break;
            if (!std::isfinite(dx) || !std::isfinite(dy) || std::abs(dx) > a.width * s || std::abs(dy) > a.height * s)
                return false;
        }
    }
    outX = x + dx;
    outY = y + dy;
    return true;
}

/// Normalised correlation of the two windows.
float correlation(const GrayImage& a, float ax, float ay, const GrayImage& b, float bx, float by)
{
    float sa = 0, sb = 0, saa = 0, sbb = 0, sab = 0;
    for (int j = -kRadius; j <= kRadius; ++j) {
        for (int i = -kRadius; i <= kRadius; ++i) {
            const float u = bilinear(a, ax + i, ay + j), v = bilinear(b, bx + i, by + j);
            sa += u;
            sb += v;
            saa += u * u;
            sbb += v * v;
            sab += u * v;
        }
    }
    const float n = kSide * kSide;
    const float va = saa - sa * sa / n, vb = sbb - sb * sb / n;
    return va > 1e-6f && vb > 1e-6f ? (sab - sa * sb / n) / std::sqrt(va * vb) : 0.0f;
}

/// Zero mean, unit length; false for a flat window.
bool normalise(std::vector<float>& v)
{
    float mean = 0, squares = 0;
    for (float x : v)
        mean += x;
    mean /= float(v.size());
    for (float& x : v) {
        x -= mean;
        squares += x * x;
    }
    if (squares < 1e-5f)
        return false;
    const float s = 1 / std::sqrt(squares);
    for (float& x : v)
        x *= s;
    return true;
}

/// Finds the first look of a feature around (x, y) of @p image, allowing for the affine change
/// of shape a moving camera causes (Shi and Tomasi, "Good features to track"). Frame-to-frame
/// steps add up their errors; matching the first look does not. False when it does not look
/// like it any more (hidden, or a corner made by one thing in front of another).
bool matchLook(const GrayImage& image, const std::vector<float>& look, float& x, float& y,
    std::array<float, 4>& shape)
{
    double a[4] = {shape[0], shape[1], shape[2], shape[3]};
    double px = x, py = y;
    std::vector<float> now(look.size()), gx(look.size()), gy(look.size());
    double likeness = 0;
    for (int it = 0; it < 12; ++it) {
        for (int j = -kLook, k = 0; j <= kLook; ++j) {
            for (int i = -kLook; i <= kLook; ++i, ++k) {
                const float u = float(px + a[0] * i + a[1] * j), v = float(py + a[2] * i + a[3] * j);
                now[size_t(k)] = bilinear(image, u, v);
                gx[size_t(k)] = 0.5f * (bilinear(image, u + 1, v) - bilinear(image, u - 1, v));
                gy[size_t(k)] = 0.5f * (bilinear(image, u, v + 1) - bilinear(image, u, v - 1));
            }
        }
        float mean = 0, squares = 0;
        for (float v : now)
            mean += v;
        mean /= float(now.size());
        for (float v : now)
            squares += (v - mean) * (v - mean);
        if (squares < 1e-5f)
            return false;
        const double length = std::sqrt(double(squares));
        std::vector<double> jtj(36, 0.0), jtr(6, 0.0);
        likeness = 0;
        for (int j = -kLook, k = 0; j <= kLook; ++j) {
            for (int i = -kLook; i <= kLook; ++i, ++k) {
                const double value = (now[size_t(k)] - mean) / length;
                likeness += value * look[size_t(k)];
                const double r = look[size_t(k)] - value;
                const double ix = gx[size_t(k)] / length, iy = gy[size_t(k)] / length;
                const double row[6] = {ix * i, ix * j, iy * i, iy * j, ix, iy};
                for (int m = 0; m < 6; ++m) {
                    jtr[size_t(m)] += row[m] * r;
                    for (int n = 0; n <= m; ++n)
                        jtj[size_t(6 * m + n)] += row[m] * row[n];
                }
            }
        }
        for (int m = 0; m < 6; ++m)
            jtj[size_t(7 * m)] *= 1.001;
        if (!choleskySolve(jtj, jtr))
            return false;
        for (int m = 0; m < 4; ++m)
            a[m] += jtr[size_t(m)];
        px += jtr[4];
        py += jtr[5];
        if (!std::isfinite(px) || !std::isfinite(py) || std::hypot(px - x, py - y) > 2.0)
            return false;
        if (std::hypot(jtr[4], jtr[5]) < 0.005)
            break;
    }
    const double area = a[0] * a[3] - a[1] * a[2];
    if (likeness < 0.9 || area < 0.5 || area > 2.0)
        return false;
    x = float(px);
    y = float(py);
    shape = {float(a[0]), float(a[1]), float(a[2]), float(a[3])};
    return true;
}

bool excluded(const GrayImage* mask, float x, float y, int width, int height)
{
    if (!mask || mask->isEmpty())
        return false;
    const int mx = std::clamp(int((x + 0.5f) * mask->width / width), 0, mask->width - 1);
    const int my = std::clamp(int((y + 0.5f) * mask->height / height), 0, mask->height - 1);
    return mask->at(mx, my) > 0.5f;
}

/// Follows (x, y) from one picture to the next; false when it is lost.
bool follow(const std::vector<GrayImage>& from, const std::vector<GrayImage>& to, float& x, float& y,
    const GrayImage* exclude)
{
    float nx = 0, ny = 0, bx = 0, by = 0;
    const int w = to.front().width, h = to.front().height;
    if (!flow(from, to, x, y, nx, ny) || nx < kRadius || ny < kRadius || nx > w - 1 - kRadius
        || ny > h - 1 - kRadius || excluded(exclude, nx, ny, w, h))
        return false;
    if (!flow(to, from, nx, ny, bx, by) || std::hypot(bx - x, by - y) > 0.5f
        || correlation(from.front(), x, y, to.front(), nx, ny) < 0.75f)
        return false;
    x = nx;
    y = ny;
    return true;
}

} // namespace

FeatureTracker::FeatureTracker(int maxFeatures)
    : m_maxFeatures(std::max(20, maxFeatures))
{
}

FeatureTracker::Pyramid FeatureTracker::pyramid(const GrayImage& frame)
{
    Pyramid p {frame};
    while (p.size() < 4 && std::min(p.back().width, p.back().height) > 8 * kSide)
        p.push_back(p.back().halved());
    return p;
}

void FeatureTracker::detect(const GrayImage* exclude)
{
    const GrayImage& g = m_previous.front();
    const int w = g.width, h = g.height;
    const int cell = std::max(8, int(std::sqrt(double(w) * h / m_maxFeatures)));
    const int cols = w / cell + 1, rows = h / cell + 1;
    std::vector<char> taken(size_t(cols) * rows, 0);
    for (const Active& a : m_active)
        taken[size_t(int(a.y) / cell) * cols + int(a.x) / cell] = 1;

    struct Corner
    {
        float x, y, score;
    };
    std::vector<Corner> found;
    const auto score = [&](int x, int y) {
        float a11 = 0, a12 = 0, a22 = 0;
        for (int j = -3; j <= 3; ++j) {
            for (int i = -3; i <= 3; ++i) {
                const float gx = 0.5f * (g.at(x + i + 1, y + j) - g.at(x + i - 1, y + j));
                const float gy = 0.5f * (g.at(x + i, y + j + 1) - g.at(x + i, y + j - 1));
                a11 += gx * gx;
                a12 += gx * gy;
                a22 += gy * gy;
            }
        }
        return 0.5f * (a11 + a22 - std::sqrt((a11 - a22) * (a11 - a22) + 4 * a12 * a12));
    };
    const int margin = kRadius + 2;
    float strongest = 0;
    for (int cy = 0; cy < rows; ++cy) {
        for (int cx = 0; cx < cols; ++cx) {
            if (taken[size_t(cy) * cols + cx])
                continue;
            Corner best {0, 0, 0};
            for (int y = std::max(margin, cy * cell); y < std::min(h - margin, (cy + 1) * cell); y += 2) {
                for (int x = std::max(margin, cx * cell); x < std::min(w - margin, (cx + 1) * cell); x += 2) {
                    const float s = score(x, y);
                    if (s > best.score && !excluded(exclude, float(x), float(y), w, h))
                        best = {float(x), float(y), s};
                }
            }
            if (best.score > 0) {
                strongest = std::max(strongest, best.score);
                found.push_back(best);
            }
        }
    }
    std::sort(found.begin(), found.end(), [](const Corner& a, const Corner& b) { return a.score > b.score; });
    for (const Corner& c : found) {
        if (int(m_active.size()) >= m_maxFeatures || c.score < std::max(3e-3f, 0.01f * strongest))
            break;
        const bool close = std::any_of(m_active.begin(), m_active.end(), [&](const Active& a) {
            return std::hypot(a.x - c.x, a.y - c.y) < cell * 0.6f;
        });
        if (close)
            continue;
        Track t;
        t.id = int(m_set.tracks.size());
        t.first = m_previousIndex;
        t.xy = {c.x + 0.5f, c.y + 0.5f};
        std::vector<float> look;
        for (int j = -kLook; j <= kLook; ++j)
            for (int i = -kLook; i <= kLook; ++i)
                look.push_back(bilinear(g, c.x + i, c.y + j));
        if (!normalise(look))
            continue;
        m_active.push_back({m_set.tracks.size(), c.x, c.y});
        m_set.tracks.push_back(std::move(t));
        m_looks.push_back(std::move(look));
    }
}

bool FeatureTracker::advance(Active& a, const Pyramid& next, const GrayImage* exclude) const
{
    Active moved = a;
    if (!follow(m_previous, next, moved.x, moved.y, exclude)
        || !matchLook(next.front(), m_looks[a.track], moved.x, moved.y, moved.shape))
        return false;
    a = moved;
    return true;
}

void FeatureTracker::addFrame(const GrayImage& frame, const GrayImage* exclude)
{
    if (frame.isEmpty())
        return;
    Pyramid next = pyramid(frame);
    if (m_set.frames == 0) {
        m_set.width = frame.width;
        m_set.height = frame.height;
    } else {
        std::vector<Active> kept;
        for (Active a : m_active) {
            if (advance(a, next, exclude)) {
                Track& t = m_set.tracks[a.track];
                t.xy.push_back(a.x + 0.5f);
                t.xy.push_back(a.y + 0.5f);
                kept.push_back(a);
            }
        }
        m_active = std::move(kept);
    }
    m_previous = std::move(next);
    m_previousIndex = m_set.frames++;
    detect(exclude);
}

void FeatureTracker::addEarlierFrame(int index, const GrayImage& frame, const GrayImage* exclude)
{
    if (frame.isEmpty() || frame.width != m_set.width || frame.height != m_set.height)
        return;
    Pyramid next = pyramid(frame);
    if (!m_backward) {
        m_active.clear();
        m_backward = true;
    }
    // The features that start at the frame just passed join the ones being followed back.
    for (size_t i = 0; i < m_set.tracks.size(); ++i) {
        const Track& t = m_set.tracks[i];
        if (t.first == m_previousIndex
            && std::none_of(m_active.begin(), m_active.end(), [i](const Active& a) { return a.track == i; }))
            m_active.push_back({i, t.xy[0] - 0.5f, t.xy[1] - 0.5f});
    }
    std::vector<Active> kept;
    for (Active a : m_active) {
        if (advance(a, next, exclude)) {
            Track& t = m_set.tracks[a.track];
            t.xy.insert(t.xy.begin(), {a.x + 0.5f, a.y + 0.5f});
            t.first = index;
            kept.push_back(a);
        }
    }
    m_active = std::move(kept);
    m_previous = std::move(next);
    m_previousIndex = index;
}

TrackSet FeatureTracker::tracks(int minLength) const
{
    TrackSet out = m_set;
    std::erase_if(out.tracks, [minLength](const Track& t) { return t.length() < std::max(2, minLength); });
    return out;
}

} // namespace kk::camtrack
