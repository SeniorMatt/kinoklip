// SPDX-License-Identifier: GPL-3.0-or-later
// Puppet implementation. See the header for the method.
#include "compositing/puppet/Puppet.h"

#include <QByteArray>
#include <QStringList>

#include <algorithm>
#include <cmath>

namespace kk::puppet {

namespace {

constexpr int kOutlineSide = 192; ///< outline cells along the longer side
constexpr int kOutlineAlpha = 8; ///< a pixel above this alpha belongs to the picture
constexpr double kPinWeight = 1000.0; ///< a pin against an edge of the mesh (weight 1)
constexpr double kAngleWeight = 100.0; ///< the points around a turning pin
constexpr double kAngleRadius = 1.5; ///< cells around a turning pin that turn with it
constexpr double kStiffReach = 0.15; ///< stiffness reaches this far, of the mesh's longer side
constexpr double kStiffGain = 60.0; ///< edge weight added at the pin by full stiffness
constexpr double kAnchor = 1e-6; ///< keeps a system with one pin solvable
constexpr int kIterations = 12;

/// A symmetric positive definite matrix stored from the first non-zero of every row to the
/// diagonal (the vertices of a grid mesh are numbered row by row, so that stretch is short),
/// factored as L D L^T.
class Skyline
{
public:
    void reset(const std::vector<int>& first)
    {
        m_first = first;
        m_start.assign(first.size() + 1, 0);
        for (size_t i = 0; i < first.size(); ++i)
            m_start[i + 1] = m_start[i] + i - size_t(first[i]) + 1;
        m_values.assign(m_start.back(), 0.0);
    }
    /// Adds @p v at (i, j); only the lower half is kept (call once per pair).
    void add(int i, int j, double v)
    {
        if (j > i)
            std::swap(i, j);
        at(i, j) += v;
    }
    void factor()
    {
        const int n = int(m_first.size());
        for (int i = 0; i < n; ++i) {
            double* row = m_values.data() + m_start[size_t(i)] - m_first[size_t(i)];
            for (int j = m_first[size_t(i)]; j < i; ++j) {
                const double* other = m_values.data() + m_start[size_t(j)] - m_first[size_t(j)];
                double sum = row[j];
                for (int k = std::max(m_first[size_t(i)], m_first[size_t(j)]); k < j; ++k)
                    sum -= row[k] * other[k]; // row[k] is still L(i,k) D(k)
                row[j] = sum;
            }
            double diagonal = row[i];
            for (int j = m_first[size_t(i)]; j < i; ++j) {
                const double scaled = row[j] / at(j, j);
                diagonal -= row[j] * scaled;
                row[j] = scaled;
            }
            row[i] = std::max(diagonal, 1e-12);
        }
    }
    void solve(std::vector<double>& b) const
    {
        const int n = int(m_first.size());
        for (int i = 0; i < n; ++i) {
            const double* row = m_values.data() + m_start[size_t(i)] - m_first[size_t(i)];
            double sum = b[size_t(i)];
            for (int k = m_first[size_t(i)]; k < i; ++k)
                sum -= row[k] * b[size_t(k)];
            b[size_t(i)] = sum;
        }
        for (int i = 0; i < n; ++i)
            b[size_t(i)] /= m_values[m_start[size_t(i) + 1] - 1];
        for (int i = n - 1; i >= 0; --i) {
            const double* row = m_values.data() + m_start[size_t(i)] - m_first[size_t(i)];
            for (int k = m_first[size_t(i)]; k < i; ++k)
                b[size_t(k)] -= row[k] * b[size_t(i)];
        }
    }

private:
    double& at(int i, int j)
    {
        return m_values[m_start[size_t(i)] + size_t(j - m_first[size_t(i)])];
    }
    std::vector<int> m_first;
    std::vector<size_t> m_start;
    std::vector<double> m_values;
};

/// A weighted point of the mesh (up to three vertices) that a pin pulls to a place.
struct Hold
{
    int vertex[3] = {0, 0, 0};
    double b[3] = {1, 0, 0};
    double weight = kPinWeight;
    int pin = 0;
    QPointF offset; ///< from the pin, at rest (turns with the pin)
};

struct Edge
{
    int i = 0;
    int j = 0;
    double weight = 1;
};

double cross(QPointF a, QPointF b)
{
    return a.x() * b.y() - a.y() * b.x();
}

int root(std::vector<int>& parent, int i)
{
    while (parent[size_t(i)] != i)
        i = parent[size_t(i)] = parent[size_t(parent[size_t(i)])];
    return i;
}

} // namespace

Outline outlineFromAlpha(const QImage& picture)
{
    Outline out;
    if (picture.isNull() || !picture.hasAlphaChannel())
        return out;
    const QImage image = picture.convertToFormat(QImage::Format_ARGB32);
    const int longer = std::max(image.width(), image.height());
    out.cols = std::max(1, int(std::lround(double(kOutlineSide) * image.width() / longer)));
    out.rows = std::max(1, int(std::lround(double(kOutlineSide) * image.height() / longer)));
    out.filled.assign(size_t(out.cols) * size_t(out.rows), false);
    bool transparent = false;
    for (int y = 0; y < image.height(); ++y) {
        const auto* line = reinterpret_cast<const QRgb*>(image.constScanLine(y));
        const int row = int(int64_t(y) * out.rows / image.height());
        for (int x = 0; x < image.width(); ++x) {
            if (qAlpha(line[x]) > kOutlineAlpha)
                out.filled[size_t(row) * size_t(out.cols)
                    + size_t(int64_t(x) * out.cols / image.width())]
                    = true;
            else
                transparent = true;
        }
    }
    if (!transparent)
        return {};
    return out;
}

QString encodeOutline(const Outline& o)
{
    if (o.isEmpty())
        return {};
    QByteArray bits((o.cols * o.rows + 7) / 8, '\0');
    for (size_t i = 0; i < o.filled.size(); ++i) {
        if (o.filled[i])
            bits[qsizetype(i / 8)] = char(bits[qsizetype(i / 8)] | (1 << (i % 8)));
    }
    return QStringLiteral("%1 %2 %3")
        .arg(o.cols)
        .arg(o.rows)
        .arg(QString::fromLatin1(bits.toBase64()));
}

Outline decodeOutline(const QString& text)
{
    const QStringList parts = text.split(QLatin1Char(' '));
    if (parts.size() != 3)
        return {};
    Outline o;
    o.cols = parts[0].toInt();
    o.rows = parts[1].toInt();
    if (o.cols < 1 || o.rows < 1 || o.cols > 4096 || o.rows > 4096)
        return {};
    const QByteArray bits = QByteArray::fromBase64(parts[2].toLatin1());
    if (bits.size() < (o.cols * o.rows + 7) / 8)
        return {};
    o.filled.resize(size_t(o.cols) * size_t(o.rows));
    for (size_t i = 0; i < o.filled.size(); ++i)
        o.filled[i] = (bits[qsizetype(i / 8)] >> (i % 8)) & 1;
    return o;
}

Mesh buildMesh(double width, double height, int density, const Outline& outline, double expand)
{
    Mesh mesh;
    if (width < 1 || height < 1)
        return mesh;
    density = std::clamp(density, 4, 100);
    const double side = std::max(width, height) / density;
    const int cols = std::max(1, int(std::lround(width / side)));
    const int rows = std::max(1, int(std::lround(height / side)));
    const double cw = width / cols, ch = height / rows;
    mesh.cell = std::max(cw, ch);

    std::vector<bool> keep(size_t(cols) * size_t(rows), outline.isEmpty());
    if (!outline.isEmpty()) {
        const double ow = width / outline.cols, oh = height / outline.rows;
        const double grow = std::max(0.0, expand);
        for (int r = 0; r < outline.rows; ++r) {
            for (int c = 0; c < outline.cols; ++c) {
                if (!outline.filled[size_t(r) * size_t(outline.cols) + size_t(c)])
                    continue;
                const int c0 = std::max(0, int(std::floor((c * ow - grow) / cw)));
                const int c1 = std::min(cols - 1, int(std::ceil(((c + 1) * ow + grow) / cw)) - 1);
                const int r0 = std::max(0, int(std::floor((r * oh - grow) / ch)));
                const int r1 = std::min(rows - 1, int(std::ceil(((r + 1) * oh + grow) / ch)) - 1);
                for (int y = r0; y <= r1; ++y)
                    for (int x = c0; x <= c1; ++x)
                        keep[size_t(y) * size_t(cols) + size_t(x)] = true;
            }
        }
    }
    std::vector<int> index(size_t(cols + 1) * size_t(rows + 1), -1);
    const auto kept = [&](int c, int r) {
        return c >= 0 && r >= 0 && c < cols && r < rows && keep[size_t(r) * size_t(cols) + size_t(c)];
    };
    for (int r = 0; r <= rows; ++r) {
        for (int c = 0; c <= cols; ++c) {
            if (kept(c, r) || kept(c - 1, r) || kept(c, r - 1) || kept(c - 1, r - 1)) {
                index[size_t(r) * size_t(cols + 1) + size_t(c)] = int(mesh.vertices.size());
                mesh.vertices.emplace_back(c * cw, r * ch);
            }
        }
    }
    for (int r = 0; r < rows; ++r) {
        for (int c = 0; c < cols; ++c) {
            if (!kept(c, r))
                continue;
            const int a = index[size_t(r) * size_t(cols + 1) + size_t(c)];
            const int b = index[size_t(r) * size_t(cols + 1) + size_t(c + 1)];
            const int e = index[size_t(r + 1) * size_t(cols + 1) + size_t(c)];
            const int f = index[size_t(r + 1) * size_t(cols + 1) + size_t(c + 1)];
            // Alternate the diagonal so the mesh has no preferred direction.
            if ((c + r) % 2 == 0)
                mesh.triangles.insert(mesh.triangles.end(), {a, b, f, a, f, e});
            else
                mesh.triangles.insert(mesh.triangles.end(), {a, b, e, b, f, e});
        }
    }
    return mesh;
}

struct Deformer::Data
{
    Mesh mesh;
    std::vector<PinRest> pins;
    std::vector<Edge> edges;
    std::vector<Hold> holds;
    std::vector<int> solved; ///< vertex -> unknown, -1: a part without pins (stays)
    std::vector<int> vertexOf; ///< unknown -> vertex
    Skyline similarity; ///< 2 unknowns per vertex
    Skyline rigid; ///< 1 unknown per vertex, shared by x and y
    /// The triangles as v2 = v0 + a (v1 - v0) + b perp(v1 - v0), three ways round.
    struct Shape
    {
        int v0 = 0, v1 = 0, v2 = 0;
        double a = 0, b = 0;
    };
    std::vector<Shape> shapes;
};

Deformer::Deformer(Mesh mesh, std::vector<PinRest> pins)
    : d(std::make_unique<Data>())
{
    d->mesh = std::move(mesh);
    d->pins = std::move(pins);
    const Mesh& m = d->mesh;
    const int count = int(m.vertices.size());

    // Edges, each once.
    std::vector<std::pair<int, int>> pairs;
    pairs.reserve(m.triangles.size());
    std::vector<int> parent(static_cast<size_t>(count));
    for (int i = 0; i < count; ++i)
        parent[size_t(i)] = i;
    for (size_t t = 0; t + 2 < m.triangles.size(); t += 3) {
        for (int k = 0; k < 3; ++k) {
            const int i = m.triangles[t + size_t(k)], j = m.triangles[t + size_t((k + 1) % 3)];
            pairs.emplace_back(std::min(i, j), std::max(i, j));
            parent[size_t(root(parent, i))] = root(parent, j);
        }
    }
    std::sort(pairs.begin(), pairs.end());
    pairs.erase(std::unique(pairs.begin(), pairs.end()), pairs.end());

    // Where every pin holds the mesh: the triangle it is in, else the nearest vertex.
    double extent = 0;
    for (const QPointF& v : m.vertices)
        extent = std::max({extent, v.x(), v.y()});
    for (size_t p = 0; p < d->pins.size() && count > 0; ++p) {
        const PinRest& pin = d->pins[p];
        Hold hold;
        hold.pin = int(p);
        bool inside = false;
        for (size_t t = 0; t + 2 < m.triangles.size() && !inside; t += 3) {
            const QPointF a = m.vertices[size_t(m.triangles[t])];
            const QPointF b = m.vertices[size_t(m.triangles[t + 1])];
            const QPointF c = m.vertices[size_t(m.triangles[t + 2])];
            const double area = cross(b - a, c - a);
            if (std::abs(area) < 1e-12)
                continue;
            const double wb = cross(pin.position - a, c - a) / area;
            const double wc = cross(b - a, pin.position - a) / area;
            if (wb < -1e-9 || wc < -1e-9 || wb + wc > 1 + 1e-9)
                continue;
            inside = true;
            for (int k = 0; k < 3; ++k)
                hold.vertex[k] = m.triangles[t + size_t(k)];
            hold.b[0] = 1 - wb - wc;
            hold.b[1] = wb;
            hold.b[2] = wc;
        }
        int nearest = 0;
        for (int i = 1; i < count; ++i) {
            if (QPointF::dotProduct(m.vertices[size_t(i)] - pin.position,
                    m.vertices[size_t(i)] - pin.position)
                < QPointF::dotProduct(m.vertices[size_t(nearest)] - pin.position,
                    m.vertices[size_t(nearest)] - pin.position))
                nearest = i;
        }
        if (!inside) {
            hold.vertex[0] = hold.vertex[1] = hold.vertex[2] = nearest;
            hold.offset = m.vertices[size_t(nearest)] - pin.position;
        }
        d->holds.push_back(hold);
        if (pin.turns) {
            const double reach = kAngleRadius * m.cell;
            for (int i = 0; i < count; ++i) {
                const QPointF offset = m.vertices[size_t(i)] - pin.position;
                if (std::hypot(offset.x(), offset.y()) > reach)
                    continue;
                Hold around;
                around.pin = int(p);
                around.vertex[0] = around.vertex[1] = around.vertex[2] = i;
                around.weight = kAngleWeight;
                around.offset = offset;
                d->holds.push_back(around);
            }
        }
    }

    // Parts of the mesh with a pin are solved; the rest stays.
    std::vector<bool> held(size_t(count), false);
    for (const Hold& h : d->holds)
        held[size_t(root(parent, h.vertex[0]))] = true;
    d->solved.assign(size_t(count), -1);
    for (int i = 0; i < count; ++i) {
        if (held[size_t(root(parent, i))]) {
            d->solved[size_t(i)] = int(d->vertexOf.size());
            d->vertexOf.push_back(i);
        }
    }
    const int n = int(d->vertexOf.size());
    if (n == 0)
        return;

    const double reach = std::max(m.cell, kStiffReach * extent);
    for (const auto& [i, j] : pairs) {
        if (d->solved[size_t(i)] < 0)
            continue;
        Edge e {i, j, 1.0};
        const QPointF mid = (m.vertices[size_t(i)] + m.vertices[size_t(j)]) / 2;
        for (const PinRest& pin : d->pins) {
            const QPointF off = mid - pin.position;
            const double falloff = 1 - std::hypot(off.x(), off.y()) / reach;
            if (falloff > 0)
                e.weight += kStiffGain * std::clamp(pin.stiffness, 0.0, 1.0) * falloff;
        }
        d->edges.push_back(e);
    }
    for (size_t t = 0; t + 2 < m.triangles.size(); t += 3) {
        if (d->solved[size_t(m.triangles[t])] < 0)
            continue;
        for (int k = 0; k < 3; ++k) {
            Data::Shape s;
            s.v0 = m.triangles[t + size_t(k)];
            s.v1 = m.triangles[t + size_t((k + 1) % 3)];
            s.v2 = m.triangles[t + size_t((k + 2) % 3)];
            const QPointF e = m.vertices[size_t(s.v1)] - m.vertices[size_t(s.v0)];
            const QPointF r = m.vertices[size_t(s.v2)] - m.vertices[size_t(s.v0)];
            const double len = QPointF::dotProduct(e, e);
            if (len < 1e-12)
                continue;
            s.a = QPointF::dotProduct(r, e) / len;
            s.b = cross(e, r) / len;
            d->shapes.push_back(s);
        }
    }

    // The first system (unknowns x0 y0 x1 y1 ...).
    std::vector<int> first(size_t(2 * n));
    std::vector<int> lowest(static_cast<size_t>(n));
    for (int i = 0; i < n; ++i)
        lowest[size_t(i)] = i;
    for (size_t t = 0; t + 2 < m.triangles.size(); t += 3) {
        if (d->solved[size_t(m.triangles[t])] < 0)
            continue;
        const int a = d->solved[size_t(m.triangles[t])], b = d->solved[size_t(m.triangles[t + 1])],
                  c = d->solved[size_t(m.triangles[t + 2])];
        const int low = std::min({a, b, c});
        for (int u : {a, b, c})
            lowest[size_t(u)] = std::min(lowest[size_t(u)], low);
    }
    for (int i = 0; i < n; ++i)
        first[size_t(2 * i)] = first[size_t(2 * i + 1)] = 2 * lowest[size_t(i)];
    d->similarity.reset(first);
    d->rigid.reset(lowest);
    for (const Data::Shape& s : d->shapes) {
        const int u0 = 2 * d->solved[size_t(s.v0)], u1 = 2 * d->solved[size_t(s.v1)],
                  u2 = 2 * d->solved[size_t(s.v2)];
        // x2 - x0 - a (x1 - x0) + b (y1 - y0) = 0 and y2 - y0 - a (y1 - y0) - b (x1 - x0) = 0
        const int ix[5] = {u2, u0, u1, u1 + 1, u0 + 1};
        const double cx[5] = {1, s.a - 1, -s.a, s.b, -s.b};
        const int iy[5] = {u2 + 1, u0 + 1, u1 + 1, u1, u0};
        const double cy[5] = {1, s.a - 1, -s.a, -s.b, s.b};
        for (int p = 0; p < 5; ++p) {
            for (int q = 0; q <= p; ++q) {
                d->similarity.add(ix[p], ix[q], cx[p] * cx[q] * (ix[p] == ix[q] && p != q ? 2 : 1));
                d->similarity.add(iy[p], iy[q], cy[p] * cy[q] * (iy[p] == iy[q] && p != q ? 2 : 1));
            }
        }
    }
    for (const Edge& e : d->edges) {
        const int i = d->solved[size_t(e.i)], j = d->solved[size_t(e.j)];
        d->rigid.add(i, i, e.weight);
        d->rigid.add(j, j, e.weight);
        d->rigid.add(i, j, -e.weight);
    }
    for (const Hold& h : d->holds) {
        for (int p = 0; p < 3; ++p) {
            for (int q = 0; q < 3; ++q) {
                const int i = d->solved[size_t(h.vertex[p])], j = d->solved[size_t(h.vertex[q])];
                if (i < j || h.b[p] * h.b[q] == 0)
                    continue;
                const double v = h.weight * h.b[p] * h.b[q];
                d->rigid.add(i, j, v);
                d->similarity.add(2 * i, 2 * j, v);
                d->similarity.add(2 * i + 1, 2 * j + 1, v);
            }
        }
    }
    for (int i = 0; i < n; ++i) {
        d->rigid.add(i, i, kAnchor);
        d->similarity.add(2 * i, 2 * i, kAnchor);
        d->similarity.add(2 * i + 1, 2 * i + 1, kAnchor);
    }
    d->similarity.factor();
    d->rigid.factor();
}

Deformer::~Deformer() = default;

const Mesh& Deformer::mesh() const
{
    return d->mesh;
}

std::vector<QPointF> Deformer::solve(const std::vector<PinNow>& now) const
{
    std::vector<QPointF> out = d->mesh.vertices;
    const int n = int(d->vertexOf.size());
    if (n == 0 || now.size() != d->pins.size())
        return out;

    std::vector<QPointF> targets;
    targets.reserve(d->holds.size());
    for (const Hold& h : d->holds) {
        const PinNow& pin = now[size_t(h.pin)];
        const double a = d->pins[size_t(h.pin)].turns ? pin.angle : 0;
        const double c = std::cos(a), s = std::sin(a);
        targets.push_back(pin.position
            + QPointF(c * h.offset.x() - s * h.offset.y(), s * h.offset.x() + c * h.offset.y()));
    }
    QPointF shift;
    for (size_t p = 0; p < now.size(); ++p)
        shift += (now[p].position - d->pins[p].position) / double(now.size());

    // 1. Every triangle may turn and scale.
    std::vector<double> xy(size_t(2 * n), 0.0);
    for (int i = 0; i < n; ++i) {
        const QPointF v = d->mesh.vertices[size_t(d->vertexOf[size_t(i)])] + shift;
        xy[size_t(2 * i)] = kAnchor * v.x();
        xy[size_t(2 * i + 1)] = kAnchor * v.y();
    }
    for (size_t k = 0; k < d->holds.size(); ++k) {
        const Hold& h = d->holds[k];
        for (int p = 0; p < 3; ++p) {
            const int i = d->solved[size_t(h.vertex[p])];
            xy[size_t(2 * i)] += h.weight * h.b[p] * targets[k].x();
            xy[size_t(2 * i + 1)] += h.weight * h.b[p] * targets[k].y();
        }
    }
    d->similarity.solve(xy);
    for (int i = 0; i < n; ++i)
        out[size_t(d->vertexOf[size_t(i)])] = QPointF(xy[size_t(2 * i)], xy[size_t(2 * i + 1)]);

    // 2. As rigid as possible: fit a rotation around every vertex, then solve the positions.
    const size_t all = d->mesh.vertices.size();
    std::vector<double> dots(all), crosses(all), cs(all), sn(all);
    std::vector<double> bx(static_cast<size_t>(n)), by(static_cast<size_t>(n));
    for (int iteration = 0; iteration < kIterations; ++iteration) {
        std::fill(dots.begin(), dots.end(), 0.0);
        std::fill(crosses.begin(), crosses.end(), 0.0);
        for (const Edge& e : d->edges) {
            const QPointF rest = d->mesh.vertices[size_t(e.i)] - d->mesh.vertices[size_t(e.j)];
            const QPointF bent = out[size_t(e.i)] - out[size_t(e.j)];
            const double dot = e.weight * QPointF::dotProduct(rest, bent);
            const double turn = e.weight * cross(rest, bent);
            dots[size_t(e.i)] += dot;
            dots[size_t(e.j)] += dot;
            crosses[size_t(e.i)] += turn;
            crosses[size_t(e.j)] += turn;
        }
        for (size_t i = 0; i < all; ++i) {
            const double len = std::hypot(dots[i], crosses[i]);
            cs[i] = len > 0 ? dots[i] / len : 1;
            sn[i] = len > 0 ? crosses[i] / len : 0;
        }
        for (int i = 0; i < n; ++i) {
            const QPointF v = out[size_t(d->vertexOf[size_t(i)])];
            bx[size_t(i)] = kAnchor * v.x();
            by[size_t(i)] = kAnchor * v.y();
        }
        for (const Edge& e : d->edges) {
            const QPointF rest = d->mesh.vertices[size_t(e.i)] - d->mesh.vertices[size_t(e.j)];
            const double c = (cs[size_t(e.i)] + cs[size_t(e.j)]) / 2;
            const double s = (sn[size_t(e.i)] + sn[size_t(e.j)]) / 2;
            const double x = e.weight * (c * rest.x() - s * rest.y());
            const double y = e.weight * (s * rest.x() + c * rest.y());
            const size_t i = size_t(d->solved[size_t(e.i)]), j = size_t(d->solved[size_t(e.j)]);
            bx[i] += x;
            by[i] += y;
            bx[j] -= x;
            by[j] -= y;
        }
        for (size_t k = 0; k < d->holds.size(); ++k) {
            const Hold& h = d->holds[k];
            for (int p = 0; p < 3; ++p) {
                const size_t i = size_t(d->solved[size_t(h.vertex[p])]);
                bx[i] += h.weight * h.b[p] * targets[k].x();
                by[i] += h.weight * h.b[p] * targets[k].y();
            }
        }
        d->rigid.solve(bx);
        d->rigid.solve(by);
        for (int i = 0; i < n; ++i)
            out[size_t(d->vertexOf[size_t(i)])] = QPointF(bx[size_t(i)], by[size_t(i)]);
    }
    return out;
}

QImage drawDeformed(const QImage& source, const Mesh& mesh, const std::vector<QPointF>& deformed,
    double scaleX, double scaleY)
{
    const QImage in = source.format() == QImage::Format_ARGB32_Premultiplied
        ? source
        : source.convertToFormat(QImage::Format_ARGB32_Premultiplied);
    QImage out(in.size(), QImage::Format_ARGB32_Premultiplied);
    out.fill(Qt::transparent);
    if (deformed.size() != mesh.vertices.size() || in.isNull())
        return out;
    const int w = in.width(), h = in.height();
    const auto sample = [&](double x, double y) {
        x = std::clamp(x - 0.5, 0.0, double(w - 1));
        y = std::clamp(y - 0.5, 0.0, double(h - 1));
        const int x0 = int(x), y0 = int(y);
        const int x1 = std::min(x0 + 1, w - 1), y1 = std::min(y0 + 1, h - 1);
        const double fx = x - x0, fy = y - y0;
        const auto* a = reinterpret_cast<const QRgb*>(in.constScanLine(y0));
        const auto* b = reinterpret_cast<const QRgb*>(in.constScanLine(y1));
        const double k[4] = {(1 - fx) * (1 - fy), fx * (1 - fy), (1 - fx) * fy, fx * fy};
        const QRgb p[4] = {a[x0], a[x1], b[x0], b[x1]};
        double r = 0, g = 0, bl = 0, al = 0;
        for (int i = 0; i < 4; ++i) {
            r += k[i] * qRed(p[i]);
            g += k[i] * qGreen(p[i]);
            bl += k[i] * qBlue(p[i]);
            al += k[i] * qAlpha(p[i]);
        }
        return qRgba(int(r + 0.5), int(g + 0.5), int(bl + 0.5), int(al + 0.5));
    };
    for (size_t t = 0; t + 2 < mesh.triangles.size(); t += 3) {
        QPointF to[3], from[3];
        for (int k = 0; k < 3; ++k) {
            const size_t v = size_t(mesh.triangles[t + size_t(k)]);
            to[k] = QPointF(deformed[v].x() * scaleX, deformed[v].y() * scaleY);
            from[k] = QPointF(mesh.vertices[v].x() * scaleX, mesh.vertices[v].y() * scaleY);
        }
        const double area = cross(to[1] - to[0], to[2] - to[0]);
        if (std::abs(area) < 1e-9)
            continue;
        const int x0 = std::max(0, int(std::floor(std::min({to[0].x(), to[1].x(), to[2].x()}))));
        const int x1 = std::min(w - 1, int(std::ceil(std::max({to[0].x(), to[1].x(), to[2].x()}))));
        const int y0 = std::max(0, int(std::floor(std::min({to[0].y(), to[1].y(), to[2].y()}))));
        const int y1 = std::min(h - 1, int(std::ceil(std::max({to[0].y(), to[1].y(), to[2].y()}))));
        for (int y = y0; y <= y1; ++y) {
            auto* line = reinterpret_cast<QRgb*>(out.scanLine(y));
            for (int x = x0; x <= x1; ++x) {
                const QPointF p(x + 0.5, y + 0.5);
                const double wb = cross(p - to[0], to[2] - to[0]) / area;
                const double wc = cross(to[1] - to[0], p - to[0]) / area;
                if (wb < -1e-7 || wc < -1e-7 || wb + wc > 1 + 1e-7)
                    continue;
                const QPointF s = from[0] + wb * (from[1] - from[0]) + wc * (from[2] - from[0]);
                line[x] = sample(s.x(), s.y());
            }
        }
    }
    return out;
}

} // namespace kk::puppet
