// SPDX-License-Identifier: GPL-3.0-or-later
#include "compositing/tracking/camera/CameraData.h"

#include "render/CompScene3D.h"

#include <QDataStream>
#include <QIODevice>

#include <algorithm>
#include <cmath>
#include <numbers>

namespace kk::camtrack {

namespace {

constexpr quint32 kMagic = 0x6b6b6374; // "kkct"
constexpr quint32 kVersion = 1;
constexpr double kDistance = render::scene3d::kDefaultCameraZ;

QDataStream& operator<<(QDataStream& s, const V3& v)
{
    return s << v.x << v.y << v.z;
}
QDataStream& operator>>(QDataStream& s, V3& v)
{
    return s >> v.x >> v.y >> v.z;
}
QDataStream& operator<<(QDataStream& s, const M3& m)
{
    for (double v : m.m)
        s << v;
    return s;
}
QDataStream& operator>>(QDataStream& s, M3& m)
{
    for (double& v : m.m)
        s >> v;
    return s;
}

/// Solver camera axes (y down, z forward) <-> scene camera axes (y up, z backward).
const M3 kFlip {{1, 0, 0, 0, -1, 0, 0, 0, -1}};

std::vector<V3> chosen(const CameraData& data, const QSet<int>& ids)
{
    return SceneMapping(data).points(ids);
}

V3 middle(const std::vector<V3>& points)
{
    V3 sum;
    for (V3 p : points)
        sum = sum + p;
    return (1.0 / double(std::max<size_t>(1, points.size()))) * sum;
}

} // namespace

QString CameraData::encode() const
{
    QByteArray bytes;
    {
        QDataStream s(&bytes, QIODevice::WriteOnly);
        s.setVersion(QDataStream::Qt_6_4);
        s << kMagic << kVersion << tracks.width << tracks.height << tracks.frames
          << quint32(tracks.tracks.size());
        s.setFloatingPointPrecision(QDataStream::SinglePrecision);
        for (const Track& t : tracks.tracks) {
            s << t.id << t.first << quint32(t.xy.size());
            for (float v : t.xy)
                s << v;
        }
        s.setFloatingPointPrecision(QDataStream::DoublePrecision);
        s << int(solve.status) << solve.focalPx << solve.k1 << solve.averageError
          << solve.focalUncertain << quint32(solve.cameras.size());
        for (const CameraPose& c : solve.cameras)
            s << c.valid << c.r << c.t;
        s << quint32(solve.points.size());
        for (const SolvedPoint& p : solve.points)
            s << p.trackId << p.position << p.error;
        s << quint32(solve.rejected.size());
        for (int id : solve.rejected)
            s << id;
        s << scale << turn << shift;
    }
    return QString::fromLatin1(qCompress(bytes, 6).toBase64());
}

std::optional<CameraData> CameraData::decode(const QString& text)
{
    if (text.isEmpty())
        return std::nullopt;
    const QByteArray packed = QByteArray::fromBase64(text.toLatin1());
    if (packed.size() < 4)
        return std::nullopt;
    const QByteArray bytes = qUncompress(packed);
    QDataStream s(bytes);
    s.setVersion(QDataStream::Qt_6_4);
    quint32 magic = 0, version = 0, count = 0;
    s >> magic >> version;
    if (magic != kMagic || version != kVersion)
        return std::nullopt;
    CameraData d;
    s >> d.tracks.width >> d.tracks.height >> d.tracks.frames >> count;
    // A count can never exceed the bytes that are there.
    const auto sane = [&] { return s.status() == QDataStream::Ok && count <= quint32(bytes.size()); };
    if (!sane())
        return std::nullopt;
    s.setFloatingPointPrecision(QDataStream::SinglePrecision);
    d.tracks.tracks.resize(count);
    for (Track& t : d.tracks.tracks) {
        s >> t.id >> t.first >> count;
        if (!sane())
            return std::nullopt;
        t.xy.resize(count);
        for (float& v : t.xy)
            s >> v;
    }
    s.setFloatingPointPrecision(QDataStream::DoublePrecision);
    int status = 0;
    s >> status >> d.solve.focalPx >> d.solve.k1 >> d.solve.averageError >> d.solve.focalUncertain
        >> count;
    if (!sane())
        return std::nullopt;
    d.solve.status = SolveStatus(status);
    d.solve.cameras.resize(count);
    for (CameraPose& c : d.solve.cameras)
        s >> c.valid >> c.r >> c.t;
    s >> count;
    if (!sane())
        return std::nullopt;
    d.solve.points.resize(count);
    for (SolvedPoint& p : d.solve.points)
        s >> p.trackId >> p.position >> p.error;
    s >> count;
    if (!sane())
        return std::nullopt;
    d.solve.rejected.resize(count);
    for (int& id : d.solve.rejected)
        s >> id;
    s >> d.scale >> d.turn >> d.shift;
    if (s.status() != QDataStream::Ok)
        return std::nullopt;
    return d;
}

SceneMapping::SceneMapping(const CameraData& data)
    : m_data(data)
{
    const auto first = std::find_if(data.solve.cameras.begin(), data.solve.cameras.end(),
        [](const CameraPose& c) { return c.valid; });
    if (first == data.solve.cameras.end())
        return;
    m_base = kFlip * first->r;
    m_centre = first->centre();
    std::vector<double> depths;
    for (const SolvedPoint& p : data.solve.points) {
        const V3 q = first->r * p.position + first->t;
        if (q.z > 0)
            depths.push_back(data.solve.status == SolveStatus::RotationOnly ? 1.0 : q.z);
    }
    if (depths.empty())
        return;
    std::sort(depths.begin(), depths.end());
    m_scale = kDistance / depths[depths.size() / 2];
}

V3 SceneMapping::point(V3 solved) const
{
    // A turning camera has no depth: its points are put on a sphere around it.
    if (m_data.solve.status == SolveStatus::RotationOnly)
        solved = m_centre + normalised(solved);
    const V3 x = m_scale * (m_base * (solved - m_centre)) + V3 {0, 0, kDistance};
    return m_data.scale * (m_data.turn * x) + m_data.shift;
}

ScenePose SceneMapping::pose(int frame, const ScenePose* previous) const
{
    ScenePose out;
    const auto& cams = m_data.solve.cameras;
    const int n = int(cams.size());
    const CameraPose* c = nullptr;
    frame = std::clamp(frame, 0, std::max(0, n - 1));
    for (int d = 0; d < n && !c; ++d) {
        if (frame - d >= 0 && cams[size_t(frame - d)].valid)
            c = &cams[size_t(frame - d)];
        else if (frame + d < n && cams[size_t(frame + d)].valid)
            c = &cams[size_t(frame + d)];
    }
    if (!c)
        return out;
    const V3 centre = m_scale * (m_base * (c->centre() - m_centre)) + V3 {0, 0, kDistance};
    out.position = m_data.scale * (m_data.turn * centre) + m_data.shift;
    // Camera axes in the scene, then back into Rz * Ry * Rx.
    const M3 r = m_data.turn * m_base * c->r.t() * kFlip;
    constexpr double deg = 180.0 / std::numbers::pi;
    const double sy = std::clamp(-r(2, 0), -1.0, 1.0);
    V3 a;
    a.y = std::asin(sy) * deg;
    if (std::abs(sy) < 0.999999) {
        a.x = std::atan2(r(2, 1), r(2, 2)) * deg;
        a.z = std::atan2(r(1, 0), r(0, 0)) * deg;
    } else {
        a.x = std::atan2(-r(1, 2), r(1, 1)) * deg;
        a.z = 0;
    }
    if (previous) {
        // Of the two angle triples of a rotation, the one closer to the frame before.
        const auto near = [](double v, double to) { return v + 360.0 * std::round((to - v) / 360.0); };
        const V3 p = previous->degrees;
        V3 one {near(a.x, p.x), near(a.y, p.y), near(a.z, p.z)};
        V3 two {near(a.x + 180, p.x), near(180 - a.y, p.y), near(a.z + 180, p.z)};
        a = norm(one - p) <= norm(two - p) ? one : two;
    }
    out.degrees = a;
    return out;
}

std::vector<V3> SceneMapping::points(const QSet<int>& ids) const
{
    std::vector<V3> out;
    for (const SolvedPoint& p : m_data.solve.points) {
        if (ids.isEmpty() || ids.contains(p.trackId))
            out.push_back(point(p.position));
    }
    return out;
}

bool setGroundPlane(CameraData& data, const QSet<int>& ids)
{
    if (data.solve.status != SolveStatus::Ok || ids.size() < 3)
        return false;
    const std::vector<V3> points = chosen(data, ids);
    if (points.size() < 3)
        return false;
    const V3 centre = middle(points);
    std::vector<double> scatter(9, 0.0);
    for (V3 p : points) {
        const V3 d = p - centre;
        for (int i = 0; i < 3; ++i)
            for (int j = 0; j < 3; ++j)
                scatter[size_t(3 * i + j)] += d[i] * d[j];
    }
    std::vector<double> values;
    std::vector<std::vector<double>> vectors;
    symmetricEigen(scatter, 3, values, vectors);
    if (values[1] < 1e-8 * std::max(1.0, values[2]))
        return false; // on one line
    V3 up {vectors[0][0], vectors[0][1], vectors[0][2]};
    const SceneMapping mapping(data);
    const V3 camera = mapping.pose(0).position;
    if (dot(up, camera - centre) < 0)
        up = -up;
    V3 front = camera - centre;
    front = front - dot(front, up) * up;
    if (norm(front) < 1e-9)
        front = V3 {0, 0, 1} - up.z * up;
    front = normalised(front);
    const M3 turn = M3::rows(cross(up, front), up, front);
    data.turn = turn * data.turn;
    data.shift = turn * (data.shift - centre);
    return true;
}

bool setOrigin(CameraData& data, const QSet<int>& ids)
{
    if (!data.solve.ok() || ids.isEmpty())
        return false;
    const std::vector<V3> points = chosen(data, ids);
    if (points.empty())
        return false;
    data.shift = data.shift - middle(points);
    return true;
}

bool setScale(CameraData& data, const QSet<int>& ids, double distance)
{
    if (data.solve.status != SolveStatus::Ok || ids.size() != 2 || !(distance > 0))
        return false;
    const std::vector<V3> points = chosen(data, ids);
    if (points.size() != 2 || norm(points[0] - points[1]) < 1e-9)
        return false;
    const double factor = distance / norm(points[0] - points[1]);
    data.scale *= factor;
    data.shift = factor * data.shift;
    return true;
}

int solveQuality(double error, int width)
{
    const double unit = std::max(0.5, width / 960.0);
    return error < 0.7 * unit ? 0 : error < 1.5 * unit ? 1 : 2;
}

} // namespace kk::camtrack
