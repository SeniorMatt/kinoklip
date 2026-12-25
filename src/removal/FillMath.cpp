// SPDX-License-Identifier: GPL-3.0-or-later
#include "removal/FillMath.h"

#include "compositing/tracking/Homography.h"

#include "removal/FillModel.h"

#include <QCoreApplication>
#include <QPainter>

#include <algorithm>
#include <cmath>
#include <vector>

namespace kk::removal {

QImage grownMask(const QImage& mask, int radius)
{
    if (mask.isNull())
        return {};
    const QImage in = mask.format() == QImage::Format_Grayscale8
        ? mask
        : mask.convertToFormat(QImage::Format_Grayscale8);
    const int w = in.width(), h = in.height(), r = std::max(0, radius);
    // Rows, then columns: a pixel is set if a set one lies within r along the line.
    QImage rows(w, h, QImage::Format_Grayscale8), out(w, h, QImage::Format_Grayscale8);
    for (int y = 0; y < h; ++y) {
        const uchar* s = in.constScanLine(y);
        uchar* d = rows.scanLine(y);
        int last = -1 << 30;
        for (int x = 0; x < w; ++x) {
            if (s[x] >= 128)
                last = x;
            d[x] = x - last <= r ? 255 : 0;
        }
        last = 1 << 30;
        for (int x = w - 1; x >= 0; --x) {
            if (s[x] >= 128)
                last = x;
            if (last - x <= r)
                d[x] = 255;
        }
    }
    std::vector<int> last(size_t(w), -1 << 30);
    for (int y = 0; y < h; ++y) {
        const uchar* s = rows.constScanLine(y);
        uchar* d = out.scanLine(y);
        for (int x = 0; x < w; ++x) {
            if (s[x])
                last[size_t(x)] = y;
            d[x] = y - last[size_t(x)] <= r ? 255 : 0;
        }
    }
    std::fill(last.begin(), last.end(), 1 << 30);
    for (int y = h - 1; y >= 0; --y) {
        const uchar* s = rows.constScanLine(y);
        uchar* d = out.scanLine(y);
        for (int x = 0; x < w; ++x) {
            if (s[x])
                last[size_t(x)] = y;
            if (last[size_t(x)] - y <= r)
                d[x] = 255;
        }
    }
    return out;
}

namespace {

constexpr int kMotionWidth = 320;
constexpr int kBlock = 12, kStep = 18, kSearch = 12;

struct Match
{
    double x, y, u, v; ///< from (x, y) to (u, v)
};

/// Least squares of u = a x - b y + tx, v = b x + a y + ty over the matches with weight 1.
QTransform fitSimilarity(const std::vector<Match>& m, const std::vector<char>& use)
{
    double n = 0, mx = 0, my = 0, mu = 0, mv = 0;
    for (size_t i = 0; i < m.size(); ++i)
        if (use[i]) {
            ++n;
            mx += m[i].x;
            my += m[i].y;
            mu += m[i].u;
            mv += m[i].v;
        }
    if (n == 0)
        return {};
    mx /= n;
    my /= n;
    mu /= n;
    mv /= n;
    double a = 0, b = 0, d = 0;
    for (size_t i = 0; i < m.size(); ++i)
        if (use[i]) {
            const double x = m[i].x - mx, y = m[i].y - my, u = m[i].u - mu, v = m[i].v - mv;
            a += x * u + y * v;
            b += x * v - y * u;
            d += x * x + y * y;
        }
    if (n < 3 || d < 1.0) {
        a = 1;
        b = 0;
    } else {
        a /= d;
        b /= d;
    }
    // A still camera is exactly still: rounding noise would otherwise resample the background.
    if (std::abs(a - 1) < 0.0007 && std::abs(b) < 0.0007) {
        a = 1;
        b = 0;
    }
    double tx = mu - (a * mx - b * my), ty = mv - (b * mx + a * my);
    if (std::abs(tx) < 0.04 && std::abs(ty) < 0.04 && a == 1 && b == 0)
        tx = ty = 0;
    return QTransform(a, b, -b, a, tx, ty);
}

/// Where textured blocks of @p a are in @p b (both Grayscale8 of one size). Blocks that touch a
/// set pixel of @p hole are left out.
std::vector<Match> matchBlocks(const QImage& a, const QImage& b, const QImage& hole)
{
    const int w = a.width(), h = a.height();
    std::vector<Match> matches;
    constexpr int kSpan = 2 * kSearch + 1;
    for (int y0 = kSearch; y0 + kBlock + kSearch <= h; y0 += kStep) {
        for (int x0 = kSearch; x0 + kBlock + kSearch <= w; x0 += kStep) {
            int lo = 255, hi = 0;
            bool masked = false;
            for (int y = 0; y < kBlock && !masked; ++y) {
                const uchar* s = a.constScanLine(y0 + y) + x0;
                for (int x = 0; x < kBlock; ++x) {
                    lo = std::min<int>(lo, s[x]);
                    hi = std::max<int>(hi, s[x]);
                    masked = masked || (!hole.isNull() && hole.constScanLine(y0 + y)[x0 + x] >= 128);
                }
            }
            if (masked || hi - lo < 24)
                continue; // nothing to see there
            int cost[kSpan][kSpan];
            int best = 1 << 30, bx = 0, by = 0;
            for (int dy = -kSearch; dy <= kSearch; ++dy)
                for (int dx = -kSearch; dx <= kSearch; ++dx) {
                    int sum = 0;
                    for (int y = 0; y < kBlock; ++y) {
                        const uchar* s = a.constScanLine(y0 + y) + x0;
                        const uchar* t = b.constScanLine(y0 + y + dy) + x0 + dx;
                        for (int x = 0; x < kBlock; ++x)
                            sum += std::abs(int(s[x]) - int(t[x]));
                    }
                    cost[dy + kSearch][dx + kSearch] = sum;
                    // At a tie the smaller motion wins.
                    if (sum < best
                        || (sum == best && dx * dx + dy * dy < bx * bx + by * by)) {
                        best = sum;
                        bx = dx;
                        by = dy;
                    }
                }
            if (std::abs(bx) == kSearch || std::abs(by) == kSearch)
                continue;
            auto peak = [](int l, int c, int r) {
                const int d = l - 2 * c + r;
                return d > 0 && c > 0 ? std::clamp(0.5 * (l - r) / d, -0.5, 0.5) : 0.0;
            };
            const int cx = bx + kSearch, cy = by + kSearch;
            const double sx = peak(cost[cy][cx - 1], best, cost[cy][cx + 1]);
            const double sy = peak(cost[cy - 1][cx], best, cost[cy + 1][cx]);
            const double px = x0 + kBlock / 2.0, py = y0 + kBlock / 2.0;
            matches.push_back({px, py, px + bx + sx, py + by + sy});
        }
    }
    return matches;
}

} // namespace

QTransform estimateMotion(const QImage& from, const QImage& to, const QImage& excluded)
{
    if (from.isNull() || from.size() != to.size())
        return {};
    const double scale = std::min(1.0, double(kMotionWidth) / from.width());
    const QSize size(std::max(1, int(from.width() * scale)), std::max(1, int(from.height() * scale)));
    auto small = [&](const QImage& i, Qt::TransformationMode mode) {
        return i.scaled(size, Qt::IgnoreAspectRatio, mode)
            .convertToFormat(QImage::Format_Grayscale8);
    };
    const QImage a = small(from, Qt::SmoothTransformation), b = small(to, Qt::SmoothTransformation);
    const QImage hole = excluded.isNull() ? QImage() : small(excluded, Qt::FastTransformation);
    const int w = size.width(), h = size.height();

    const std::vector<Match> matches = matchBlocks(a, b, hole);
    if (matches.empty())
        return {};
    std::vector<char> use(matches.size(), 1);
    // Start from the median shift, so that a second moving object does not pull the first fit.
    std::vector<double> dx, dy;
    for (const Match& m : matches) {
        dx.push_back(m.u - m.x);
        dy.push_back(m.v - m.y);
    }
    auto median = [](std::vector<double> v) {
        std::nth_element(v.begin(), v.begin() + v.size() / 2, v.end());
        return v[v.size() / 2];
    };
    const double mx = median(dx), my = median(dy);
    for (size_t i = 0; i < matches.size(); ++i)
        use[i] = std::hypot(dx[i] - mx, dy[i] - my) < 4.0;
    QTransform fit = fitSimilarity(matches, use);
    for (int round = 0; round < 3; ++round) {
        std::vector<double> error;
        for (const Match& m : matches) {
            const QPointF p = fit.map(QPointF(m.x, m.y));
            error.push_back(std::hypot(p.x() - m.u, p.y() - m.v));
        }
        const double limit = std::max(0.6, 2.0 * median(error));
        for (size_t i = 0; i < matches.size(); ++i)
            use[i] = error[i] <= limit;
        fit = fitSimilarity(matches, use);
    }
    const double s = double(from.width()) / w;
    return QTransform(fit.m11(), fit.m12(), fit.m21(), fit.m22(), fit.dx() * s, fit.dy() * s);
}

namespace {

/// Background pixels in coordinates of their own: frames are placed on it by the camera motion,
/// so a pixel is resampled once when it is put there and once when it is read, however many
/// frames pass in between.
class Canvas
{
public:
    explicit Canvas(QSize frame)
        : m_frame(frame)
        , m_width(frame.width() * 2)
        , m_height(frame.height() * 2)
        , m_colour(size_t(m_width) * m_height, 0)
        , m_stamp(size_t(m_width) * m_height, -1)
        , m_painted(size_t(m_width) * m_height, 0)
        , m_place(QTransform::fromTranslate(frame.width() / 2.0, frame.height() / 2.0))
    { }

    /// The camera moved: @p motion maps the previous frame's pixels to the current one's.
    void advance(const QTransform& motion)
    {
        bool ok = false;
        const QTransform back = motion.inverted(&ok);
        if (!ok)
            return;
        m_place = back * m_place; // current frame -> previous frame -> canvas
        recentre();
    }

    struct Pixel
    {
        QRgb colour = 0;
        int stamp = -1; ///< frame it was seen on; -1 = nothing there
        bool painted = false; ///< made by the model, not seen
    };

    [[nodiscard]] Pixel read(int x, int y) const
    {
        const QPointF p = m_place.map(QPointF(x + 0.5, y + 0.5)) - QPointF(0.5, 0.5);
        const int x0 = int(std::floor(p.x())), y0 = int(std::floor(p.y()));
        const double fx = p.x() - x0, fy = p.y() - y0;
        double r = 0, g = 0, b = 0, total = 0, strongest = 0;
        Pixel out;
        for (int k = 0; k < 4; ++k) {
            const int cx = x0 + (k & 1), cy = y0 + (k >> 1);
            const double w = ((k & 1) ? fx : 1 - fx) * ((k >> 1) ? fy : 1 - fy);
            if (w <= 1e-6 || cx < 0 || cy < 0 || cx >= m_width || cy >= m_height)
                continue;
            const size_t at = size_t(cy) * m_width + cx;
            if (m_stamp[at] < 0)
                continue;
            r += w * qRed(m_colour[at]);
            g += w * qGreen(m_colour[at]);
            b += w * qBlue(m_colour[at]);
            total += w;
            if (w > strongest) {
                strongest = w;
                out.stamp = m_stamp[at];
                out.painted = m_painted[at] != 0;
            }
        }
        if (total < 0.5)
            return {};
        out.colour = qRgb(int(r / total + 0.5), int(g / total + 0.5), int(b / total + 0.5));
        return out;
    }

    /// Puts the current frame's pixels on the canvas: @p what(x, y) says whether that pixel of
    /// the frame goes there (1), only where nothing is yet (2), or not at all (0).
    template <class What>
    void write(const QImage& frame, int stamp, bool painted, What what)
    {
        bool ok = false;
        const QTransform toFrame = m_place.inverted(&ok);
        if (!ok)
            return;
        const QRect area
            = m_place.mapRect(QRectF(QPointF(), m_frame)).toAlignedRect()
                  .intersected(QRect(0, 0, m_width, m_height));
        const int w = m_frame.width(), h = m_frame.height();
        for (int cy = area.top(); cy <= area.bottom(); ++cy) {
            for (int cx = area.left(); cx <= area.right(); ++cx) {
                const QPointF p = toFrame.map(QPointF(cx + 0.5, cy + 0.5)) - QPointF(0.5, 0.5);
                if (p.x() < -0.5 || p.y() < -0.5 || p.x() > w - 0.5 || p.y() > h - 0.5)
                    continue;
                const int nx = std::clamp(int(p.x() + 0.5), 0, w - 1);
                const int ny = std::clamp(int(p.y() + 0.5), 0, h - 1);
                const int how = what(nx, ny);
                const size_t at = size_t(cy) * m_width + cx;
                if (how == 0 || (how == 2 && m_stamp[at] >= 0))
                    continue;
                const int x0 = std::clamp(int(std::floor(p.x())), 0, w - 1);
                const int y0 = std::clamp(int(std::floor(p.y())), 0, h - 1);
                const int x1 = std::min(x0 + 1, w - 1), y1 = std::min(y0 + 1, h - 1);
                const double fx = std::clamp(p.x() - x0, 0.0, 1.0);
                const double fy = std::clamp(p.y() - y0, 0.0, 1.0);
                const QRgb* a = reinterpret_cast<const QRgb*>(frame.constScanLine(y0));
                const QRgb* b = reinterpret_cast<const QRgb*>(frame.constScanLine(y1));
                auto mix = [&](int (*channel)(QRgb)) {
                    return int((channel(a[x0]) * (1 - fx) + channel(a[x1]) * fx) * (1 - fy)
                        + (channel(b[x0]) * (1 - fx) + channel(b[x1]) * fx) * fy + 0.5);
                };
                m_colour[at] = qRgb(mix(qRed), mix(qGreen), mix(qBlue));
                m_stamp[at] = stamp;
                m_painted[at] = painted;
            }
        }
    }

private:
    /// Keeps the frame on the canvas: a shift by whole pixels, which loses nothing.
    void recentre()
    {
        const QRectF at = m_place.mapRect(QRectF(QPointF(), m_frame));
        if (QRectF(0, 0, m_width, m_height).contains(at))
            return;
        const int dx = int(std::lround(m_width / 2.0 - at.center().x()));
        const int dy = int(std::lround(m_height / 2.0 - at.center().y()));
        std::vector<QRgb> colour(m_colour.size(), 0);
        std::vector<int> stamp(m_stamp.size(), -1);
        std::vector<char> painted(m_painted.size(), 0);
        for (int y = std::max(0, -dy); y < std::min(m_height, m_height - dy); ++y) {
            for (int x = std::max(0, -dx); x < std::min(m_width, m_width - dx); ++x) {
                const size_t from = size_t(y) * m_width + x;
                const size_t to = size_t(y + dy) * m_width + x + dx;
                colour[to] = m_colour[from];
                stamp[to] = m_stamp[from];
                painted[to] = m_painted[from];
            }
        }
        m_colour.swap(colour);
        m_stamp.swap(stamp);
        m_painted.swap(painted);
        m_place = m_place * QTransform::fromTranslate(dx, dy);
    }

    QSize m_frame;
    int m_width, m_height;
    std::vector<QRgb> m_colour;
    std::vector<int> m_stamp;
    std::vector<char> m_painted;
    QTransform m_place; ///< frame pixels -> canvas pixels
};

QRect holeBounds(const QImage& hole)
{
    int x0 = hole.width(), y0 = hole.height(), x1 = -1, y1 = -1;
    for (int y = 0; y < hole.height(); ++y) {
        const uchar* row = hole.constScanLine(y);
        for (int x = 0; x < hole.width(); ++x)
            if (row[x] >= 128) {
                x0 = std::min(x0, x);
                x1 = std::max(x1, x);
                y0 = std::min(y0, y);
                y1 = std::max(y1, y);
            }
    }
    return x1 < 0 ? QRect() : QRect(QPoint(x0, y0), QPoint(x1, y1));
}

QImage unionMask(const QImage& a, const QImage& b)
{
    QImage out = a.copy();
    for (int y = 0; y < out.height(); ++y) {
        uchar* d = out.scanLine(y);
        const uchar* s = b.constScanLine(y);
        for (int x = 0; x < out.width(); ++x)
            d[x] = std::max(d[x], s[x]);
    }
    return out;
}

/// Lets the model paint the pixels set in @p missing into @p picture (RGB32): a square around
/// them with as much again around it for context, at the model's size.
bool paintMissing(Inpainter& model, QImage& picture, const QImage& missing)
{
    const QRect bounds = holeBounds(missing);
    if (bounds.isEmpty())
        return true;
    const int side = std::max({bounds.width() * 2, bounds.height() * 2, kFillEdge});
    QRect crop(0, 0, std::min(side, picture.width()), std::min(side, picture.height()));
    crop.moveCenter(bounds.center());
    crop.moveLeft(std::clamp(crop.left(), 0, picture.width() - crop.width()));
    crop.moveTop(std::clamp(crop.top(), 0, picture.height() - crop.height()));
    const QSize square(kFillEdge, kFillEdge);
    const QImage small
        = picture.copy(crop)
              .scaled(square, Qt::IgnoreAspectRatio, Qt::SmoothTransformation)
              .convertToFormat(QImage::Format_RGB888);
    // A thin line of the mask must survive the shrinking.
    const int grow = std::max(1, std::max(crop.width(), crop.height()) / kFillEdge);
    const QImage hole = grownMask(missing.copy(crop), grow)
                            .scaled(square, Qt::IgnoreAspectRatio, Qt::FastTransformation)
                            .convertToFormat(QImage::Format_Grayscale8);
    const QImage painted = model.paint(small, hole);
    if (painted.isNull())
        return false;
    const QImage back = painted.scaled(crop.size(), Qt::IgnoreAspectRatio, Qt::SmoothTransformation)
                            .convertToFormat(QImage::Format_RGB32);
    for (int y = crop.top(); y <= crop.bottom(); ++y) {
        const uchar* m = missing.constScanLine(y);
        QRgb* d = reinterpret_cast<QRgb*>(picture.scanLine(y));
        const QRgb* s = reinterpret_cast<const QRgb*>(back.constScanLine(y - crop.top()));
        for (int x = crop.left(); x <= crop.right(); ++x)
            if (m[x] >= 128)
                d[x] = s[x - crop.left()];
    }
    return true;
}

} // namespace

namespace {

/// @p picture moved by @p to, on a transparent picture of the same size.
QImage warped(const QImage& picture, const QTransform& to)
{
    QImage out(picture.size(), QImage::Format_ARGB32_Premultiplied);
    out.fill(0);
    QPainter p(&out);
    p.setRenderHint(QPainter::SmoothPixmapTransform);
    p.setTransform(to);
    p.drawImage(0, 0, picture);
    return out;
}

/// Improves @p predicted (plate pixels -> pixels of @p picture) by matching the moved plate
/// against the picture and fitting a homography to what is left over. False when the two have
/// too little in common to say.
bool refineOnPlate(
    const QImage& plate, const QImage& picture, const QImage& hole, QTransform* predicted)
{
    const double scale = std::min(1.0, double(kMotionWidth) / picture.width());
    const QSize size(std::max(1, int(picture.width() * scale)),
        std::max(1, int(picture.height() * scale)));
    const QImage moved = warped(plate, *predicted);
    const QImage a = moved.scaled(size, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
    QImage excluded
        = hole.scaled(size, Qt::IgnoreAspectRatio, Qt::FastTransformation)
              .convertToFormat(QImage::Format_Grayscale8);
    for (int y = 0; y < size.height(); ++y) {
        uchar* m = excluded.scanLine(y);
        for (int x = 0; x < size.width(); ++x)
            if (qAlpha(a.pixel(x, y)) < 255)
                m[x] = 255;
    }
    const std::vector<Match> matches = matchBlocks(a.convertToFormat(QImage::Format_Grayscale8),
        picture.scaled(size, Qt::IgnoreAspectRatio, Qt::SmoothTransformation)
            .convertToFormat(QImage::Format_Grayscale8),
        excluded);
    std::vector<tracking::Vec2> from, to;
    const double back = double(picture.width()) / size.width();
    for (const Match& m : matches) {
        from.push_back({m.x * back, m.y * back});
        to.push_back({m.u * back, m.v * back});
    }
    tracking::RansacSettings settings;
    settings.inlierThreshold = back;
    const auto fit = tracking::estimateHomography(from, to, settings);
    if (!fit || fit->inlierCount < 10)
        return false;
    const auto& h = fit->h.m;
    *predicted = *predicted * QTransform(h[0], h[3], h[6], h[1], h[4], h[7], h[2], h[5], h[8]);
    return true;
}

/// The clean plate of a moving camera: the plate frame is laid over every frame the way the
/// camera saw the background there, and fills the hole as far as it reaches.
bool plateSequence(const FillJobInput& in, QString* why)
{
    auto fail = [why](const QString& text) {
        if (why)
            *why = text;
        return false;
    };
    auto tr = [](const char* text) {
        return QCoreApplication::translate("kk::removal", text);
    };
    const int plateAt = std::clamp(in.plate, 0, in.count - 1);
    QImage plate = in.frame(plateAt);
    if (plate.isNull())
        return fail(tr("A frame of the clip could not be decoded."));
    plate = plate.convertToFormat(QImage::Format_RGB32);
    const QSize size = plate.size();
    int done = 0;
    // Outwards from the plate, forwards and then backwards: each frame starts from where its
    // neighbour put the plate, so the camera may move further than the plate and a frame share.
    for (const int direction : {1, -1}) {
        QTransform placed;
        QImage previous = plate, previousHole = in.hole(plateAt, size);
        for (int t = direction > 0 ? plateAt : plateAt - 1; t >= 0 && t < in.count;
            t += direction) {
            QImage picture = in.frame(t);
            if (picture.isNull())
                return fail(tr("A frame of the clip could not be decoded."));
            picture = picture.convertToFormat(QImage::Format_RGB32);
            if (picture.size() != size)
                picture = picture.scaled(size, Qt::IgnoreAspectRatio, Qt::SmoothTransformation)
                              .convertToFormat(QImage::Format_RGB32);
            const QImage hole = in.hole(t, size);
            if (hole.size() != size || previousHole.size() != size)
                return fail(tr("The mask of a frame is missing."));
            if (t != plateAt) {
                placed = placed
                    * estimateMotion(previous, picture, unionMask(previousHole, hole));
                // Twice: the second round starts close and fits more exactly.
                if (refineOnPlate(plate, picture, hole, &placed))
                    refineOnPlate(plate, picture, hole, &placed);
            }
            const QImage moved = t == plateAt ? plate.convertToFormat(
                                     QImage::Format_ARGB32_Premultiplied)
                                              : warped(plate, placed);
            QImage out(size, QImage::Format_ARGB32);
            out.fill(0);
            for (int y = 0; y < size.height(); ++y) {
                const uchar* m = hole.constScanLine(y);
                const QRgb* s = reinterpret_cast<const QRgb*>(moved.constScanLine(y));
                QRgb* d = reinterpret_cast<QRgb*>(out.scanLine(y));
                for (int x = 0; x < size.width(); ++x)
                    if (m[x] >= 128 && qAlpha(s[x]) == 255)
                        d[x] = s[x];
            }
            if (!in.output(t, out))
                return fail(tr("The fill could not be written to disk."));
            previous = picture;
            previousHole = hole;
            done += 2; // as much work as both passes of the other fills
            if (in.progress && !in.progress(done, in.count * 2))
                return fail({});
        }
    }
    return true;
}

} // namespace

bool fillSequence(const FillJobInput& in, QString* why)
{
    auto fail = [why](const QString& text) {
        if (why)
            *why = text;
        return false;
    };
    auto tr = [](const char* text) {
        return QCoreApplication::translate("kk::removal", text);
    };
    if (in.count < 1 || !in.frame || !in.hole || !in.output)
        return fail(tr("There is nothing to fill."));
    if (in.plate >= 0)
        return plateSequence(in, why);
    const int total = in.count * 2;
    int done = 0;
    auto step = [&] {
        ++done;
        return !in.progress || in.progress(done, total);
    };
    auto path = [&](int i) { return in.workDirectory + QStringLiteral("/%1.png").arg(i); };

    // Backwards: what later frames show of the hole. The alpha of the saved picture holds how
    // far ahead it was seen (255 - frames, 0 = never), the motions are kept for the way back.
    std::vector<QTransform> motions(size_t(in.count)); // [t]: from frame t + 1 to frame t
    QSize size;
    std::unique_ptr<Canvas> canvas;
    QImage nextPicture, nextHole;
    const int chunk = std::max(1, in.chunk);
    for (int end = in.count; end > 0; end -= chunk) {
        const int begin = std::max(0, end - chunk);
        std::vector<QImage> pictures;
        for (int i = begin; i < end; ++i) {
            QImage f = in.frame(i);
            if (f.isNull())
                return fail(tr("A frame of the clip could not be decoded."));
            f = f.convertToFormat(QImage::Format_RGB32);
            if (size.isEmpty())
                size = f.size();
            else if (f.size() != size)
                f = f.scaled(size, Qt::IgnoreAspectRatio, Qt::SmoothTransformation)
                        .convertToFormat(QImage::Format_RGB32);
            pictures.push_back(f);
        }
        if (!canvas)
            canvas = std::make_unique<Canvas>(size);
        for (int t = end - 1; t >= begin; --t) {
            const QImage picture = pictures[size_t(t - begin)];
            const QImage hole = in.hole(t, size);
            if (hole.size() != size)
                return fail(tr("The mask of a frame is missing."));
            if (!nextPicture.isNull()) {
                motions[size_t(t)]
                    = estimateMotion(nextPicture, picture, unionMask(hole, nextHole));
                canvas->advance(motions[size_t(t)]);
            }
            QImage seen(size, QImage::Format_ARGB32);
            seen.fill(0);
            for (int y = 0; y < size.height(); ++y) {
                const uchar* m = hole.constScanLine(y);
                QRgb* d = reinterpret_cast<QRgb*>(seen.scanLine(y));
                for (int x = 0; x < size.width(); ++x) {
                    if (m[x] < 128)
                        continue;
                    const Canvas::Pixel p = canvas->read(x, y);
                    if (p.stamp < 0)
                        continue;
                    const int ahead = std::clamp(p.stamp - t, 1, 254);
                    d[x] = qRgba(qRed(p.colour), qGreen(p.colour), qBlue(p.colour), 255 - ahead);
                }
            }
            if (!seen.save(path(t)))
                return fail(tr("The fill could not be written to disk."));
            // Every pixel outside the hole is real background for the frames before.
            canvas->write(picture, t, false,
                [&hole](int x, int y) { return hole.constScanLine(y)[x] < 128 ? 1 : 0; });
            nextPicture = picture;
            nextHole = hole;
            if (!step())
                return fail({});
        }
    }

    // Forwards: what earlier frames showed (or had painted), then the later frames' knowledge,
    // then the model for the rest.
    canvas = std::make_unique<Canvas>(size);
    for (int t = 0; t < in.count; ++t) {
        QImage picture = in.frame(t);
        if (picture.isNull())
            return fail(tr("A frame of the clip could not be decoded."));
        picture = picture.convertToFormat(QImage::Format_RGB32);
        if (picture.size() != size)
            picture = picture.scaled(size, Qt::IgnoreAspectRatio, Qt::SmoothTransformation)
                          .convertToFormat(QImage::Format_RGB32);
        const QImage hole = in.hole(t, size);
        if (t > 0) {
            bool ok = false;
            const QTransform forward = motions[size_t(t - 1)].inverted(&ok);
            canvas->advance(ok ? forward : QTransform());
        }
        const QImage later(path(t));
        if (later.size() != size)
            return fail(tr("The fill could not be written to disk."));
        QImage filled = picture.copy();
        QImage missing(size, QImage::Format_Grayscale8), fromElsewhere(size, QImage::Format_Grayscale8);
        missing.fill(0);
        fromElsewhere.fill(0); // 1 = taken from a later frame, to be put on the canvas
        for (int y = 0; y < size.height(); ++y) {
            const uchar* m = hole.constScanLine(y);
            const QRgb* l = reinterpret_cast<const QRgb*>(later.constScanLine(y));
            QRgb* d = reinterpret_cast<QRgb*>(filled.scanLine(y));
            uchar* miss = missing.scanLine(y);
            uchar* other = fromElsewhere.scanLine(y);
            for (int x = 0; x < size.width(); ++x) {
                if (m[x] < 128)
                    continue;
                const Canvas::Pixel p = canvas->read(x, y);
                const bool ahead = qAlpha(l[x]) > 0;
                const bool preferLater
                    = ahead && (p.stamp < 0 || p.painted || 255 - qAlpha(l[x]) < t - p.stamp);
                if (preferLater) {
                    d[x] = l[x] | 0xff000000u;
                    other[x] = 1;
                } else if (p.stamp >= 0) {
                    d[x] = p.colour;
                } else {
                    miss[x] = 255;
                }
            }
        }
        const bool anyMissing = !holeBounds(missing).isEmpty();
        bool paintedNow = false;
        if (anyMissing && in.inpainter) {
            if (!paintMissing(*in.inpainter, filled, missing))
                return fail(tr("The model could not paint a frame."));
            paintedNow = true;
        }
        // What is new on the canvas is put there once; what it already holds stays as it is, so
        // nothing gets softer from frame to frame.
        canvas->write(picture, t, false,
            [&hole](int x, int y) { return hole.constScanLine(y)[x] < 128 ? 1 : 0; });
        canvas->write(filled, t, false,
            [&fromElsewhere](int x, int y) { return fromElsewhere.constScanLine(y)[x] ? 2 : 0; });
        if (paintedNow)
            canvas->write(filled, t, true,
                [&missing](int x, int y) { return missing.constScanLine(y)[x] ? 2 : 0; });

        QImage out(size, QImage::Format_ARGB32);
        out.fill(0);
        for (int y = 0; y < size.height(); ++y) {
            const uchar* m = hole.constScanLine(y);
            const uchar* miss = missing.constScanLine(y);
            const QRgb* s = reinterpret_cast<const QRgb*>(filled.constScanLine(y));
            QRgb* d = reinterpret_cast<QRgb*>(out.scanLine(y));
            for (int x = 0; x < size.width(); ++x)
                if (m[x] >= 128 && (!miss[x] || paintedNow))
                    d[x] = s[x] | 0xff000000u;
        }
        if (!in.output(t, out))
            return fail(tr("The fill could not be written to disk."));
        if (!step())
            return fail({});
    }
    return true;
}

} // namespace kk::removal
