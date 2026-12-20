// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/Easing.h"

#include <QCoreApplication>
#include <QtMath>

#include <algorithm>
#include <cmath>

namespace kk::easing {

namespace {

struct BuiltinDef
{
    const char* key; ///< stable id part
    const char* name; ///< English name (translated through the "Easing" context)
    Shape shape;
    double x1, y1, x2, y2;
};

// Cubic-bezier control points of the usual web / motion-design easings (easings.net values).
constexpr BuiltinDef kBuiltins[] = {
    {"linear", QT_TRANSLATE_NOOP("Easing", "Linear"), Shape::Linear, 0, 0, 1, 1},
    {"in-soft", QT_TRANSLATE_NOOP("Easing", "Ease In (soft)"), Shape::Bezier, 0.12, 0, 0.39, 0},
    {"in", QT_TRANSLATE_NOOP("Easing", "Ease In"), Shape::Bezier, 0.32, 0, 0.67, 0},
    {"in-strong", QT_TRANSLATE_NOOP("Easing", "Ease In (strong)"), Shape::Bezier, 0.64, 0, 0.78, 0},
    {"out-soft", QT_TRANSLATE_NOOP("Easing", "Ease Out (soft)"), Shape::Bezier, 0.61, 1, 0.88, 1},
    {"out", QT_TRANSLATE_NOOP("Easing", "Ease Out"), Shape::Bezier, 0.33, 1, 0.68, 1},
    {"out-strong", QT_TRANSLATE_NOOP("Easing", "Ease Out (strong)"), Shape::Bezier, 0.22, 1, 0.36, 1},
    {"inout-soft", QT_TRANSLATE_NOOP("Easing", "Ease In-Out (soft)"), Shape::Bezier, 0.37, 0, 0.63, 1},
    {"inout", QT_TRANSLATE_NOOP("Easing", "Ease In-Out"), Shape::Bezier, 0.65, 0, 0.35, 1},
    {"inout-strong", QT_TRANSLATE_NOOP("Easing", "Ease In-Out (strong)"), Shape::Bezier, 0.83, 0, 0.17, 1},
    {"back-in", QT_TRANSLATE_NOOP("Easing", "Back In"), Shape::Bezier, 0.36, 0, 0.66, -0.56},
    {"back-out", QT_TRANSLATE_NOOP("Easing", "Back Out (overshoot)"), Shape::Bezier, 0.34, 1.56, 0.64, 1},
    {"back-inout", QT_TRANSLATE_NOOP("Easing", "Back In-Out"), Shape::Bezier, 0.68, -0.6, 0.32, 1.6},
    {"elastic-out", QT_TRANSLATE_NOOP("Easing", "Elastic Out"), Shape::ElasticOut, 0, 0, 1, 1},
    {"elastic-in", QT_TRANSLATE_NOOP("Easing", "Elastic In"), Shape::ElasticIn, 0, 0, 1, 1},
    {"spring", QT_TRANSLATE_NOOP("Easing", "Spring"), Shape::Spring, 0, 0, 1, 1},
    {"bounce-out", QT_TRANSLATE_NOOP("Easing", "Bounce Out"), Shape::BounceOut, 0, 0, 1, 1},
    {"bounce-in", QT_TRANSLATE_NOOP("Easing", "Bounce In"), Shape::BounceIn, 0, 0, 1, 1},
};

QVector<Knot> mirrored(const QVector<Knot>& source)
{
    // f_in(t) = 1 - f_out(1 - t): the knots run backwards, in / out slopes swap.
    QVector<Knot> result;
    result.reserve(source.size());
    for (qsizetype i = source.size() - 1; i >= 0; --i) {
        const Knot& k = source[i];
        result.append({1.0 - k.t, 1.0 - k.v, k.slopeOut, k.slopeIn});
    }
    // f_in' (t) = f_out' (1 - t): slopes stay positive-signed as they are.
    return result;
}

QVector<Knot> elasticOut()
{
    constexpr int kSegments = 16;
    const double a = 10.0 * std::log(2.0);
    const double w = 2.0 * M_PI / 3.0;
    QVector<Knot> result;
    for (int i = 0; i <= kSegments; ++i) {
        const double t = double(i) / kSegments;
        const double g = std::exp(-a * t);
        const double arg = w * (10.0 * t - 0.75);
        double v = g * std::sin(arg) + 1.0;
        double slope = -a * g * std::sin(arg) + g * 10.0 * w * std::cos(arg);
        if (i == kSegments) {
            v = 1.0;
            slope = 0.0;
        }
        result.append({t, v, slope, slope});
    }
    return result;
}

QVector<Knot> spring()
{
    constexpr int kSegments = 20;
    const double zeta = 6.5;
    const double omega = 2.0 * M_PI * 1.5;
    QVector<Knot> result;
    for (int i = 0; i <= kSegments; ++i) {
        const double t = double(i) / kSegments;
        const double e = std::exp(-zeta * t);
        double v = 1.0 - e * (std::cos(omega * t) + zeta / omega * std::sin(omega * t));
        double slope = e * (omega * omega + zeta * zeta) / omega * std::sin(omega * t);
        if (i == kSegments) {
            v = 1.0;
            slope = 0.0;
        }
        result.append({t, v, slope, slope});
    }
    return result;
}

QVector<Knot> bounceOut()
{
    // Four parabolas n1 * (t - c)^2 + k (the classic easeOutBounce): knots on every impact
    // (where the slope differs on the two sides) and every apex / trough (slope 0).
    constexpr double n1 = 7.5625, d1 = 2.75;
    const double c[4] = {0.0, 1.5 / d1, 2.25 / d1, 2.625 / d1};
    const double k[4] = {0.0, 0.75, 0.9375, 0.984375};
    const double h[4] = {1.0 / d1, 0.5 / d1, 0.25 / d1, 0.125 / d1};
    QVector<Knot> result;
    result.append({0.0, 0.0, 0.0, 0.0});
    for (int p = 0; p < 4; ++p) {
        if (p > 0)
            result.append({c[p], k[p], 0.0, 0.0});
        const double slopeIn = 2.0 * n1 * h[p];
        const double slopeOut = p < 3 ? -2.0 * n1 * h[p + 1] : 0.0;
        result.append({p < 3 ? c[p] + h[p] : 1.0, 1.0, slopeIn, slopeOut});
    }
    return result;
}

double cubic(double p0, double p1, double p2, double p3, double s)
{
    const double u = 1.0 - s;
    return u * u * u * p0 + 3 * u * u * s * p1 + 3 * u * s * s * p2 + s * s * s * p3;
}

KeyHandle freeHandle(double dt, double dv)
{
    KeyHandle h;
    h.mode = KeyHandle::Mode::Free;
    h.dtFrames = std::max(dt, 0.001);
    h.dv = dv;
    return h;
}

} // namespace

QVector<Preset> builtinPresets()
{
    QVector<Preset> result;
    for (const BuiltinDef& def : kBuiltins) {
        Preset p;
        p.id = QStringLiteral("builtin:") + QLatin1String(def.key);
        p.name = QLatin1String(def.name);
        p.builtin = true;
        p.shape = def.shape;
        p.x1 = def.x1;
        p.y1 = def.y1;
        p.x2 = def.x2;
        p.y2 = def.y2;
        result.append(p);
    }
    return result;
}

QString displayName(const Preset& preset)
{
    if (!preset.builtin)
        return preset.name;
    return QCoreApplication::translate("Easing", preset.name.toUtf8().constData());
}

QVector<Knot> knots(Shape shape, int frames)
{
    QVector<Knot> result;
    switch (shape) {
    case Shape::ElasticOut: result = elasticOut(); break;
    case Shape::ElasticIn: result = mirrored(elasticOut()); break;
    case Shape::Spring: result = spring(); break;
    case Shape::BounceOut: result = bounceOut(); break;
    case Shape::BounceIn: result = mirrored(bounceOut()); break;
    default: return {};
    }
    if (frames > 0) {
        for (Knot& k : result)
            k.t = std::round(k.t * frames) / frames;
    }
    return result;
}

double value(const Preset& preset, double t)
{
    t = std::clamp(t, 0.0, 1.0);
    if (preset.shape == Shape::Linear)
        return t;
    if (preset.shape == Shape::Bezier) {
        double lo = 0.0, hi = 1.0;
        for (int i = 0; i < 40; ++i) {
            const double mid = 0.5 * (lo + hi);
            if (cubic(0, preset.x1, preset.x2, 1, mid) < t)
                lo = mid;
            else
                hi = mid;
        }
        return cubic(0, preset.y1, preset.y2, 1, 0.5 * (lo + hi));
    }
    const QVector<Knot> ks = knots(preset.shape);
    for (qsizetype i = 0; i + 1 < ks.size(); ++i) {
        const Knot& a = ks[i];
        const Knot& b = ks[i + 1];
        if (t > b.t && i + 2 < ks.size())
            continue;
        const double g = b.t - a.t;
        if (g <= 0.0)
            return b.v;
        const double s = std::clamp((t - a.t) / g, 0.0, 1.0);
        return cubic(a.v, a.v + a.slopeOut * g / 3.0, b.v - b.slopeIn * g / 3.0, b.v, s);
    }
    return 1.0;
}

std::optional<Preset> fromSegment(const AnimatedValue& value, qsizetype index)
{
    if (index < 0 || index + 1 >= value.keys.size())
        return std::nullopt;
    const Keyframe& a = value.keys[index];
    const Keyframe& b = value.keys[index + 1];
    const double len = double(b.frame - a.frame);
    const double dV = b.value - a.value;
    if (len < 1.0 || std::abs(dV) < 1e-9 || a.hold || b.stepIn)
        return std::nullopt;
    const auto out = value.outHandle(index);
    const auto in = value.inHandle(index + 1);
    Preset p;
    p.builtin = false;
    p.shape = Shape::Bezier;
    p.x1 = std::clamp(out.first / len, 0.0, 1.0);
    p.y1 = out.second / dV;
    p.x2 = 1.0 - std::clamp(in.first / len, 0.0, 1.0);
    p.y2 = 1.0 - in.second / dV;
    return p;
}

bool applyToSegment(AnimatedValue& value, qsizetype index, const Preset& preset, QVector<int64_t>* added)
{
    if (index < 0 || index + 1 >= value.keys.size())
        return false;
    Keyframe a = value.keys[index];
    Keyframe b = value.keys[index + 1];
    const int64_t len = b.frame - a.frame;
    if (len < 1)
        return false;
    const double dV = b.value - a.value;
    a.hold = false;
    b.stepIn = false;

    const bool flat = std::abs(dV) < 1e-12;
    if (preset.shape == Shape::Linear || flat) {
        a.out = KeyHandle::withMode(KeyHandle::Mode::Linear);
        b.in = KeyHandle::withMode(KeyHandle::Mode::Linear);
        value.keys[index] = a;
        value.keys[index + 1] = b;
        return true;
    }

    if (!preset.baked()) {
        a.out = freeHandle(preset.x1 * len, preset.y1 * dV);
        b.in = freeHandle((1.0 - preset.x2) * len, (1.0 - preset.y2) * dV);
        value.keys[index] = a;
        value.keys[index + 1] = b;
        return true;
    }

    // Baked: inner keys at the knots, each a Free handle pair with exact Hermite tangents.
    const QVector<Knot> ks = knots(preset.shape);
    QVector<Keyframe> inner;
    QVector<Knot> innerKnots;
    int64_t last = a.frame;
    for (qsizetype i = 1; i + 1 < ks.size(); ++i) {
        const int64_t frame = a.frame + std::llround(ks[i].t * double(len));
        if (frame <= last || frame >= b.frame)
            continue;
        Keyframe k;
        k.frame = frame;
        k.value = a.value + dV * ks[i].v;
        inner.append(k);
        innerKnots.append(ks[i]);
        last = frame;
    }
    // Chain: a, inner..., b with the slopes of the knots (first / last knot for a / b).
    QVector<Keyframe*> chain;
    QVector<Knot> chainKnots;
    chain.append(&a);
    chainKnots.append(ks.first());
    for (qsizetype i = 0; i < inner.size(); ++i) {
        chain.append(&inner[i]);
        chainKnots.append(innerKnots[i]);
    }
    chain.append(&b);
    chainKnots.append(ks.last());
    for (qsizetype i = 0; i + 1 < chain.size(); ++i) {
        const double gap = double(chain[i + 1]->frame - chain[i]->frame);
        // value per frame = dV * slope / len; handle dv = that slope * dt (dt = gap / 3)
        const double perFrameOut = dV * chainKnots[i].slopeOut / double(len);
        const double perFrameIn = dV * chainKnots[i + 1].slopeIn / double(len);
        chain[i]->out = freeHandle(gap / 3.0, perFrameOut * gap / 3.0);
        chain[i + 1]->in = freeHandle(gap / 3.0, perFrameIn * gap / 3.0);
    }
    value.keys[index] = a;
    value.keys[index + 1] = b;
    for (const Keyframe& k : inner) {
        value.putKey(k);
        if (added)
            added->append(k.frame);
    }
    return true;
}

QJsonObject toJson(const Preset& preset)
{
    QJsonObject o;
    o.insert(QStringLiteral("id"), preset.id);
    o.insert(QStringLiteral("name"), preset.name);
    o.insert(QStringLiteral("x1"), preset.x1);
    o.insert(QStringLiteral("y1"), preset.y1);
    o.insert(QStringLiteral("x2"), preset.x2);
    o.insert(QStringLiteral("y2"), preset.y2);
    return o;
}

std::optional<Preset> fromJson(const QJsonObject& o)
{
    for (const char* key : {"x1", "y1", "x2", "y2"}) {
        if (!o.value(QLatin1String(key)).isDouble())
            return std::nullopt;
    }
    Preset p;
    p.id = o.value(QStringLiteral("id")).toString();
    p.name = o.value(QStringLiteral("name")).toString();
    if (p.id.isEmpty() || p.name.isEmpty())
        return std::nullopt;
    p.builtin = false;
    p.shape = Shape::Bezier;
    p.x1 = std::clamp(o.value(QStringLiteral("x1")).toDouble(), 0.0, 1.0);
    p.y1 = o.value(QStringLiteral("y1")).toDouble();
    p.x2 = std::clamp(o.value(QStringLiteral("x2")).toDouble(), 0.0, 1.0);
    p.y2 = o.value(QStringLiteral("y2")).toDouble();
    return p;
}

} // namespace kk::easing
