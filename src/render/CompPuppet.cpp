// SPDX-License-Identifier: GPL-3.0-or-later
#include "render/CompPuppet.h"

#include "core/NodeRegistry.h"

#include <QCryptographicHash>
#include <QMutex>

#include <cmath>
#include <deque>

namespace kk::render::compmath {

namespace {

constexpr size_t kKept = 8; ///< factored meshes kept (viewers, export, several nodes)

struct Kept
{
    QByteArray key;
    std::shared_ptr<const puppet::Deformer> deformer;
};

double num(const ParamSet& p, const QString& key, double frame, double def)
{
    return p.value(key, frame, def);
}

} // namespace

PuppetWarp puppetWarp(const ParamSet& p, double frame, QSizeF size, bool keepStill)
{
    namespace k = nodekeys;
    PuppetWarp out;
    if (size.isEmpty())
        return out;
    std::vector<puppet::PinRest> rest;
    std::vector<puppet::PinNow> now;
    bool moved = false;
    for (int i = 0; i < k::kPuppetPins; ++i) {
        if (!p.staticValue(k::puppetPin(i, "On"), false).toBool())
            continue;
        const double u = num(p, k::puppetPin(i, "RestX"), 0, 0.5);
        const double v = num(p, k::puppetPin(i, "RestY"), 0, 0.5);
        puppet::PinRest r;
        r.position = QPointF(u * size.width(), (1 - v) * size.height());
        const QString angleKey = k::puppetPin(i, "Angle");
        const double angle = num(p, angleKey, frame, 0);
        // A pin whose angle was never set lets the mesh turn around it as it likes.
        r.turns = p.values.value(angleKey).isAnimated() || angle != 0;
        r.stiffness = num(p, k::puppetPin(i, "Stiffness"), frame, 0);
        puppet::PinNow n;
        n.position = QPointF(num(p, k::puppetPin(i, "X"), frame, u) * size.width(),
            (1 - num(p, k::puppetPin(i, "Y"), frame, v)) * size.height());
        n.angle = -angle * M_PI / 180; // counter-clockwise on screen, y down
        const QPointF d = n.position - r.position;
        moved = moved || std::abs(d.x()) > 0.01 || std::abs(d.y()) > 0.01 || angle != 0;
        rest.push_back(r);
        now.push_back(n);
    }
    if (!keepStill && (rest.empty() || !moved))
        return out;

    const int density = int(std::lround(num(p, k::PuppetDensity, 0, 32)));
    const double expand = num(p, k::PuppetExpand, 0, 8);
    const bool whole = p.staticValue(k::PuppetShape, puppetshapes::Outline).toString()
        == puppetshapes::Frame;
    const QString outline
        = whole ? QString() : p.staticValue(k::PuppetOutline, QString()).toString();
    QByteArray key;
    {
        QCryptographicHash hash(QCryptographicHash::Sha1);
        hash.addData(outline.toLatin1());
        const double head[4] = {size.width(), size.height(), double(density), expand};
        hash.addData(QByteArrayView(reinterpret_cast<const char*>(head), sizeof(head)));
        for (const puppet::PinRest& r : rest) {
            const double pin[4]
                = {r.position.x(), r.position.y(), r.stiffness, r.turns ? 1.0 : 0.0};
            hash.addData(QByteArrayView(reinterpret_cast<const char*>(pin), sizeof(pin)));
        }
        key = hash.result();
    }
    static QMutex mutex;
    static std::deque<Kept> kept;
    {
        const QMutexLocker lock(&mutex);
        for (const Kept& entry : kept) {
            if (entry.key == key)
                out.deformer = entry.deformer;
        }
    }
    if (!out.deformer) {
        out.deformer = std::make_shared<puppet::Deformer>(
            puppet::buildMesh(size.width(), size.height(), density,
                puppet::decodeOutline(outline), expand),
            rest);
        const QMutexLocker lock(&mutex);
        kept.push_back({key, out.deformer});
        if (kept.size() > kKept)
            kept.pop_front();
    }
    out.deformed = out.deformer->solve(now);
    return out;
}

int addPuppetPin(CompNode& node, int64_t frame, QPointF at, QSizeF size)
{
    namespace k = nodekeys;
    int slot = 0;
    while (slot < k::kPuppetPins
        && node.params.staticValue(k::puppetPin(slot, "On"), false).toBool())
        ++slot;
    if (slot >= k::kPuppetPins || size.isEmpty())
        return -1;
    // Where the clicked spot of the bent picture comes from.
    QPointF rest = at;
    const PuppetWarp warp = puppetWarp(node.params, double(frame), size);
    if (!warp.isIdentity()) {
        const puppet::Mesh& mesh = warp.deformer->mesh();
        const QPointF p(at.x() * size.width(), (1 - at.y()) * size.height());
        const auto cross = [](QPointF a, QPointF b) { return a.x() * b.y() - a.y() * b.x(); };
        for (int t = mesh.triangleCount() - 1; t >= 0; --t) { // the top-most first
            const int* v = mesh.triangles.data() + 3 * t;
            const QPointF a = warp.deformed[size_t(v[0])], b = warp.deformed[size_t(v[1])],
                          c = warp.deformed[size_t(v[2])];
            const double area = cross(b - a, c - a);
            if (std::abs(area) < 1e-9)
                continue;
            const double wb = cross(p - a, c - a) / area, wc = cross(b - a, p - a) / area;
            if (wb < 0 || wc < 0 || wb + wc > 1)
                continue;
            const QPointF ra = mesh.vertices[size_t(v[0])];
            const QPointF r = ra + wb * (mesh.vertices[size_t(v[1])] - ra)
                + wc * (mesh.vertices[size_t(v[2])] - ra);
            rest = QPointF(r.x() / size.width(), 1 - r.y() / size.height());
            break;
        }
    }
    (void)removePuppetPin(node, slot);
    node.params.setStatic(k::puppetPin(slot, "On"), true);
    node.params.setBase(k::puppetPin(slot, "RestX"), rest.x());
    node.params.setBase(k::puppetPin(slot, "RestY"), rest.y());
    node.params.setBase(k::puppetPin(slot, "X"), at.x());
    node.params.setBase(k::puppetPin(slot, "Y"), at.y());
    node.params.setBase(k::puppetPin(slot, "Angle"), 0);
    node.params.setBase(k::puppetPin(slot, "Stiffness"), 0);
    return slot;
}

bool removePuppetPin(CompNode& node, int pin)
{
    namespace k = nodekeys;
    if (pin < 0 || pin >= k::kPuppetPins)
        return false;
    const bool there = node.params.staticValue(k::puppetPin(pin, "On"), false).toBool();
    node.params.statics.remove(k::puppetPin(pin, "On"));
    for (const char* field : {"RestX", "RestY", "X", "Y", "Angle", "Stiffness"})
        node.params.values.remove(k::puppetPin(pin, field));
    return there;
}

bool keyPuppetPins(CompNode& node, int64_t frame)
{
    namespace k = nodekeys;
    bool any = false;
    for (int i = 0; i < k::kPuppetPins; ++i) {
        if (!node.params.staticValue(k::puppetPin(i, "On"), false).toBool())
            continue;
        for (const char* field : {"X", "Y", "Angle"}) {
            AnimatedValue& v = node.params.animated(k::puppetPin(i, field), 0);
            v.setKey(frame, v.valueAt(frame));
        }
        any = true;
    }
    return any;
}

} // namespace kk::render::compmath
