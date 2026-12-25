// SPDX-License-Identifier: GPL-3.0-or-later
#include "compositing/tracking/PlanarLayers.h"
#include "compositing/tracking/TrackFollow.h"

#include "compositing/tracking/Homography.h"
#include "compositing/tracking/TrackLink.h"
#include "core/EffectTrack.h"
#include "core/NodeRegistry.h"
#include "core/VideoEffectKeys.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <optional>
#include <set>

namespace kk::tracking {

namespace {

namespace nk = nodekeys;

std::array<float, 8> cornersAt(const ParamSet& p, int64_t frame)
{
    std::array<float, 8> out {};
    for (int i = 0; i < nk::kPlanarCorners; ++i) {
        out[size_t(2 * i)] = float(surfaceCorner(p, i, false, frame, 0.5));
        out[size_t(2 * i + 1)] = float(surfaceCorner(p, i, true, frame, 0.5));
    }
    return out;
}

/// Keys of @p v at the track frames, values from @p valueAt, replacing everything.
template<typename F>
AnimatedValue keysAt(const std::vector<int64_t>& frames, F&& valueAt)
{
    AnimatedValue out;
    for (const int64_t f : frames)
        out.setKey(f, valueAt(f), Interp::Linear);
    return out;
}

QPointF centrePx(const CompNode& n, int64_t frame, QSizeF size)
{
    return QPointF(n.params.value(nk::CenterX, frame, 0.5) * size.width(),
        (1.0 - n.params.value(nk::CenterY, frame, 0.5)) * size.height());
}

/// The size keys of @p n: Size, or Width and Height.
std::vector<QString> sizeKeys(const CompNode& n)
{
    const NodeDescriptor* d = NodeRegistry::instance().find(n.type);
    std::vector<QString> keys;
    if (!d)
        return keys;
    if (d->param(nk::Size))
        keys.push_back(nk::Size);
    else if (d->param(nk::Width) && d->param(nk::Height) && d->category == NodeCategory::Mask) {
        keys.push_back(nk::Width);
        keys.push_back(nk::Height);
    }
    return keys;
}

/// A new AnimatedPath with @p shapeAt(frame) at every frame of @p frames.
template<typename F>
AnimatedPath pathKeys(const std::vector<int64_t>& frames, F&& shapeAt)
{
    AnimatedPath path;
    path.shapes.clear();
    path.timing = AnimatedValue();
    double index = 0;
    for (const int64_t f : frames) {
        path.shapes.append(shapeAt(f));
        path.timing.setKey(f, index++, Interp::Linear);
    }
    path.normalize();
    return path;
}

/// @p shape with every point (and its tangent control points) mapped by @p m.
MaskPath mapped(const MaskPath& shape, const QTransform& m)
{
    MaskPath out = shape;
    for (MaskPoint& pt : out) {
        const QPointF p = m.map(pt.pos());
        const QPointF in = m.map(QPointF(pt.x + pt.inX, pt.y + pt.inY));
        const QPointF o = m.map(QPointF(pt.x + pt.outX, pt.y + pt.outY));
        pt.x = p.x();
        pt.y = p.y();
        pt.inX = in.x() - p.x();
        pt.inY = in.y() - p.y();
        pt.outX = o.x() - p.x();
        pt.outY = o.y() - p.y();
    }
    return out;
}

/// The plane's movement from the corners @p a to @p b (normalised, y up) in picture px (y down).
std::optional<QTransform> planeTransform(
    const std::array<float, 8>& a, const std::array<float, 8>& b, QSizeF size)
{
    QPolygonF from, to;
    for (int i = 0; i < 4; ++i) {
        from << QPointF(a[size_t(2 * i)] * size.width(), (1.0 - a[size_t(2 * i + 1)]) * size.height());
        to << QPointF(b[size_t(2 * i)] * size.width(), (1.0 - b[size_t(2 * i + 1)]) * size.height());
    }
    QTransform t;
    if (!QTransform::quadToQuad(from, to, t))
        return std::nullopt;
    return t;
}

/// The frames of @p frames plus every frame @p node has a key of its own on.
std::vector<int64_t> withOwnKeys(const std::vector<int64_t>& frames, const CompNode& node)
{
    std::set<int64_t> all(frames.begin(), frames.end());
    QStringList keys {nk::CenterX, nk::CenterY, nk::Angle, nk::Size, nk::Width, nk::Height};
    for (const QString& key : std::as_const(keys)) {
        const auto it = node.params.values.constFind(key);
        if (it == node.params.values.constEnd())
            continue;
        for (const Keyframe& k : it->keys)
            all.insert(k.frame);
    }
    for (const Keyframe& k : node.path.timing.keys)
        all.insert(k.frame);
    return {all.begin(), all.end()};
}

bool isParametricMask(const CompNode& node)
{
    return node.type == nodetypes::RectangleMask || node.type == nodetypes::EllipseMask;
}

/// The perspective following of a node: every point of the shape moves with the plane.
bool followPlane(CompNode& target, const CompNode& source, int64_t offsetFrame, QSizeF size,
    const std::vector<int64_t>& frames, const FollowOptions& o)
{
    if (source.type != nodetypes::PlanarTracker || !canFollowPerspective(target))
        return false;
    const CompNode own = target;
    const bool parametric = isParametricMask(own);
    const std::array<float, 8> ref = cornersAt(source.params, offsetFrame);
    bool ok = true;
    const AnimatedPath path = pathKeys(frames, [&](int64_t f) {
        const int64_t at = o.keepKeys ? f : offsetFrame;
        // Mask-local -> picture px, as the node is drawn at frame `at`.
        const auto localAt = [&](int64_t frame) {
            QTransform t;
            const QPointF c = centrePx(own, frame, size);
            t.translate(c.x(), c.y());
            t.rotate(-own.params.value(nk::Angle, frame, 0.0));
            if (!parametric) {
                const double s = own.params.value(nk::Size, frame, 1.0);
                t.scale(s, s);
            }
            return t;
        };
        MaskPath base;
        if (parametric) {
            const double w = std::max(0.0, own.params.value(nk::Width, at, 0.5)) * size.width();
            const double h = std::max(0.0, own.params.value(nk::Height, at, 0.5)) * size.height();
            const double r = own.type == nodetypes::RectangleMask
                ? std::clamp(own.params.value(nk::CornerRadius, at, 0.0), 0.0, 1.0)
                    * std::min(w, h) / 2
                : 0.0;
            base = parametricShapePath(own.type == nodetypes::EllipseMask, w, h, r);
        } else {
            base = own.path.at(double(at));
        }
        const auto plane = planeTransform(ref, cornersAt(source.params, f), size);
        // The node's own Center, Size and Angle stay as they are on frame f.
        bool invertible = false;
        const QTransform back = localAt(f).inverted(&invertible);
        if (!plane || !invertible) {
            ok = false;
            return base;
        }
        return mapped(base, localAt(at) * *plane * back);
    });
    if (!ok)
        return false;
    target.path = path;
    if (parametric) {
        target.type = nodetypes::BezierMask;
        target.params.values.remove(nk::Width);
        target.params.values.remove(nk::Height);
        target.params.values.remove(nk::CornerRadius);
        target.params.setBase(nk::Size, 1.0);
    }
    return true;
}

} // namespace

MaskPath parametricShapePath(bool ellipse, double width, double height, double radius)
{
    constexpr double kKappa = 0.5522847498;
    const double hw = width / 2, hh = height / 2;
    MaskPath out;
    const auto add = [&](double x, double y, double inX, double inY, double outX, double outY) {
        MaskPoint p;
        p.x = x;
        p.y = y;
        p.inX = inX;
        p.inY = inY;
        p.outX = outX;
        p.outY = outY;
        out.push_back(p);
    };
    if (ellipse) {
        const double kx = hw * kKappa, ky = hh * kKappa;
        add(0, -hh, -kx, 0, kx, 0);
        add(hw, 0, 0, -ky, 0, ky);
        add(0, hh, kx, 0, -kx, 0);
        add(-hw, 0, 0, ky, 0, -ky);
        return out;
    }
    const double r = std::clamp(radius, 0.0, std::min(hw, hh));
    if (r <= 0.0) {
        add(-hw, -hh, 0, 0, 0, 0);
        add(hw, -hh, 0, 0, 0, 0);
        add(hw, hh, 0, 0, 0, 0);
        add(-hw, hh, 0, 0, 0, 0);
        return out;
    }
    const double k = r * kKappa;
    add(-hw + r, -hh, -k, 0, 0, 0);
    add(hw - r, -hh, 0, 0, k, 0);
    add(hw, -hh + r, 0, -k, 0, 0);
    add(hw, hh - r, 0, 0, 0, k);
    add(hw - r, hh, k, 0, 0, 0);
    add(-hw + r, hh, 0, 0, -k, 0);
    add(-hw, hh - r, 0, k, 0, 0);
    add(-hw, -hh + r, 0, 0, 0, -k);
    return out;
}

bool canFollowPerspective(const CompNode& node)
{
    return isParametricMask(node) || hasPathPoints(node);
}

matchmove::Motion sourceMotion(
    const CompNode& source, int64_t refFrame, int64_t frame, QSizeF frameSize)
{
    if (source.type == nodetypes::PlanarTracker) {
        const std::array<float, 8> a = cornersAt(source.params, refFrame);
        const std::array<float, 8> b = cornersAt(source.params, frame);
        return matchmove::motionBetween(a.data(), b.data(), matchmove::kRegionStride, frameSize);
    }
    const int patterns = std::clamp(
        int(int(std::lround(source.params.value(nk::Patterns, 0, 1)))), 1, nk::kMaxPatterns);
    if (patterns > 1) {
        // Several patterns: the best move, turn and scale of the group (spec 118.3).
        std::vector<Vec2> then, now;
        QPointF ct, cn;
        for (int i = 1; i <= patterns; ++i) {
            const double ax = source.params.value(nk::patternKey(i, false), refFrame, 0.5);
            const double ay = source.params.value(nk::patternKey(i, true), refFrame, 0.5);
            const double bx = source.params.value(nk::patternKey(i, false), frame, 0.5);
            const double by = source.params.value(nk::patternKey(i, true), frame, 0.5);
            then.push_back({ax * frameSize.width(), (1.0 - ay) * frameSize.height()});
            now.push_back({bx * frameSize.width(), (1.0 - by) * frameSize.height()});
            ct += QPointF(then.back().x, then.back().y) / patterns;
            cn += QPointF(now.back().x, now.back().y) / patterns;
        }
        matchmove::Motion m;
        m.pivotX = ct.x();
        m.pivotY = ct.y();
        m.dx = cn.x() - ct.x();
        m.dy = cn.y() - ct.y();
        if (const auto sim = similarityFromPoints(then, now)) {
            m.angleDeg = sim->angleRad * 180.0 / M_PI;
            m.scale = sim->scale;
        }
        return m;
    }
    // A point: in doubles (the float arrays of the effect tables lose digits a Tracker keeps).
    matchmove::Motion m;
    const double ax = source.params.value(nk::CenterX, refFrame, 0.5);
    const double ay = source.params.value(nk::CenterY, refFrame, 0.5);
    m.pivotX = ax * frameSize.width();
    m.pivotY = (1.0 - ay) * frameSize.height();
    m.dx = (source.params.value(nk::CenterX, frame, 0.5) - ax) * frameSize.width();
    m.dy = -(source.params.value(nk::CenterY, frame, 0.5) - ay) * frameSize.height();
    return m;
}

QTransform motionTransform(
    const matchmove::Motion& m, const FollowOptions& o, QPointF fallbackPivot)
{
    const QPointF pivot = o.position ? QPointF(m.pivotX, m.pivotY) : fallbackPivot;
    QTransform t;
    t.translate(pivot.x() + (o.position ? m.dx : 0.0), pivot.y() + (o.position ? m.dy : 0.0));
    if (o.angle)
        t.rotate(m.angleDeg);
    if (o.size)
        t.scale(m.scale, m.scale);
    t.translate(-pivot.x(), -pivot.y());
    return t;
}

bool hasPathPoints(const CompNode& node)
{
    if (node.type == nodetypes::PolygonMask || node.type == nodetypes::BSplineMask
        || node.type == nodetypes::BezierMask)
        return node.path.pointCount() > 0;
    return node.type == nodetypes::Text
        && node.params.staticValue(nk::LayoutType, textlayouts::Point).toString()
        == textlayouts::Path
        && node.path.pointCount() > 0;
}

bool canFollowSize(const CompNode& node)
{
    return !sizeKeys(node).empty();
}

bool canFollowAngle(const CompNode& node)
{
    const NodeDescriptor* d = NodeRegistry::instance().find(node.type);
    return d && d->param(nk::Angle);
}

bool followTrack(CompNode& target, const CompNode& source, int64_t offsetFrame, QSizeF frameSize,
    const FollowOptions& o)
{
    if (target.locked || source.locked || !canFollowTrack(target) || !isTrackSource(source)
        || frameSize.isEmpty())
        return false;
    std::vector<int64_t> frames = trackFrames(source);
    if (frames.empty())
        return false;
    if (o.keepKeys)
        frames = withOwnKeys(frames, target);
    if (o.perspective)
        return followPlane(target, source, offsetFrame, frameSize, frames, o);
    // The mask as it was: its own values are read at every frame when its keys are kept.
    const CompNode own = target;
    const auto at = [&](int64_t f) { return o.keepKeys ? f : offsetFrame; };
    const QPointF c0 = centrePx(target, offsetFrame, frameSize);

    if (o.points) {
        if (!hasPathPoints(target))
            return false;
        // Local point -> picture pixel: centre + R(-angle) * (size * point); the path is then
        // mapped by the track's motion and back.
        const auto localAt = [&](int64_t f) {
            QTransform local;
            const QPointF c = centrePx(own, f, frameSize);
            local.translate(c.x(), c.y());
            local.rotate(-own.params.value(nk::Angle, f, 0.0));
            const double size = own.params.value(nk::Size, f, 1.0);
            local.scale(size, size);
            return local;
        };
        bool ok = true;
        const AnimatedPath moved = pathKeys(frames, [&](int64_t f) {
            const matchmove::Motion m = sourceMotion(source, offsetFrame, f, frameSize);
            const MaskPath base = own.path.at(double(at(f)));
            bool invertible = false;
            const QTransform back = localAt(f).inverted(&invertible);
            if (!invertible) {
                ok = false;
                return base;
            }
            const QPointF pivot = centrePx(own, at(f), frameSize);
            return mapped(base, localAt(at(f)) * motionTransform(m, o, pivot) * back);
        });
        if (!ok)
            return false;
        target.path = moved;
        return true;
    }

    const auto motionAt = [&](int64_t f) { return sourceMotion(source, offsetFrame, f, frameSize); };
    if (o.position) {
        target.params.animated(nk::CenterX, 0.5) = keysAt(frames, [&](int64_t f) {
            const QPointF c = centrePx(own, at(f), frameSize);
            const QPointF p = motionTransform(motionAt(f), o, c).map(c);
            return p.x() / frameSize.width();
        });
        target.params.animated(nk::CenterY, 0.5) = keysAt(frames, [&](int64_t f) {
            const QPointF c = centrePx(own, at(f), frameSize);
            const QPointF p = motionTransform(motionAt(f), o, c).map(c);
            return 1.0 - p.y() / frameSize.height();
        });
    }
    if (o.size) {
        for (const QString& key : sizeKeys(target)) {
            const double v0 = own.params.value(key, offsetFrame, 1.0);
            target.params.animated(key, v0) = keysAt(frames, [&](int64_t f) {
                return own.params.value(key, at(f), 1.0) * std::max(motionAt(f).scale, 1e-6);
            });
        }
    }
    if (o.angle && canFollowAngle(target)) {
        const double a0 = own.params.value(nk::Angle, offsetFrame, 0.0);
        // The track turns clockwise on the screen, the node's angle counter-clockwise.
        target.params.animated(nk::Angle, 0.0) = keysAt(frames, [&](int64_t f) {
            return own.params.value(nk::Angle, at(f), 0.0) - motionAt(f).angleDeg;
        });
    }
    return true;
}

bool followPoints(CompNode& target, const std::vector<int>& indices, const CompNode& source,
    int64_t offsetFrame, QSizeF frameSize)
{
    if (target.locked || source.locked || !isTrackSource(source) || !hasPathPoints(target)
        || frameSize.isEmpty() || indices.empty())
        return false;
    const std::vector<int64_t> frames = trackFrames(source);
    if (frames.empty())
        return false;
    const MaskPath base = target.path.at(double(offsetFrame));
    for (const int i : indices) {
        if (i < 0 || i >= base.size())
            return false;
    }
    const double size0 = std::max(1e-6, target.params.value(nk::Size, offsetFrame, 1.0));
    const double angle0 = target.params.value(nk::Angle, offsetFrame, 0.0);
    // A shift in picture pixels (y down) as a shift of mask-local points.
    QTransform turn;
    turn.rotate(angle0); // inverse of the node's rotation(-angle)
    target.path = pathKeys(frames, [&](int64_t f) {
        const matchmove::Motion m = sourceMotion(source, offsetFrame, f, frameSize);
        const QPointF d = turn.map(QPointF(m.dx, m.dy)) / size0;
        MaskPath shape = base;
        for (const int i : indices) {
            shape[i].x += d.x();
            shape[i].y += d.y();
        }
        return shape;
    });
    return true;
}

bool followMatchMove(MaskData& mask, const ClipData& clip, const EffectInstance& fx,
    int64_t offsetFrame, QSizeF frameSize, Rational fps, const FollowOptions& o)
{
    if (fx.type != QLatin1String(fxid::MatchMove) || !fps.isValid() || frameSize.isEmpty()
        || clip.duration < 1)
        return false;
    const auto table = efftrack::decode(fx.params.staticValue(fxkeys::TrackData).toString());
    const int stride = table ? table->stride() : 0;
    if (!table || (stride != matchmove::kPointStride && stride != matchmove::kRegionStride))
        return false;
    if (o.points && !o.perspective && !mask.isPathShape())
        return false;
    if (o.perspective && stride != matchmove::kRegionStride)
        return false;
    const auto secondOf = [&](int64_t local) {
        return double(clip.sourceTimeUsAt(clip.start + local, fps)) / 1e6;
    };
    std::array<float, 8> ref {};
    table->at(secondOf(offsetFrame), ref.data());
    const auto cornersOf = [&](int64_t local) {
        std::array<float, 8> cur {};
        table->at(secondOf(local), cur.data());
        return cur;
    };
    const auto motionAt = [&](int64_t local) {
        const std::array<float, 8> cur = cornersOf(local);
        return matchmove::motionBetween(ref.data(), cur.data(), stride, frameSize);
    };
    std::vector<int64_t> frames;
    for (int64_t t = 0; t < clip.duration; ++t)
        frames.push_back(t);
    const QPointF half(frameSize.width() / 2, frameSize.height() / 2);
    // The mask as it was: its own values are read at every frame when its keys are kept.
    const MaskData own = mask;
    const auto at = [&](int64_t f) { return o.keepKeys ? f : offsetFrame; };
    const auto centreAt = [&](int64_t f) {
        return half + QPointF(own.value(maskkeys::PosX, f), own.value(maskkeys::PosY, f));
    };
    // Mask-local -> picture pixels: the clip centre, the mask position, rotation and scale.
    const auto localAt = [&](int64_t f) {
        QTransform local;
        const QPointF c = centreAt(f);
        local.translate(c.x(), c.y());
        local.rotate(own.value(maskkeys::Rotation, f));
        local.scale(own.value(maskkeys::ScaleX, f), own.value(maskkeys::ScaleY, f));
        return local;
    };

    if (o.points || o.perspective) {
        const bool parametric = !own.isPathShape();
        const auto baseAt = [&](int64_t f) {
            if (!parametric)
                return own.path.at(double(f));
            return parametricShapePath(own.shape == MaskShape::Ellipse,
                own.value(maskkeys::Width, f), own.value(maskkeys::Height, f),
                own.shape == MaskShape::Rectangle ? own.value(maskkeys::CornerRadius, f) : 0.0);
        };
        bool ok = true;
        const AnimatedPath moved = pathKeys(frames, [&](int64_t f) {
            const MaskPath base = baseAt(at(f));
            bool invertible = false;
            // The mask's own position, scale and rotation stay as they are on frame f.
            const QTransform back = localAt(f).inverted(&invertible);
            std::optional<QTransform> move;
            if (o.perspective)
                move = planeTransform(ref, cornersOf(f), frameSize);
            else
                move = motionTransform(motionAt(f), o, centreAt(at(f)));
            if (!invertible || !move) {
                ok = false;
                return base;
            }
            return mapped(base, localAt(at(f)) * *move * back);
        });
        if (!ok)
            return false;
        mask.path = moved;
        if (parametric) {
            mask.shape = MaskShape::Bezier;
            mask.closed = true;
            mask.params.values.remove(maskkeys::Width);
            mask.params.values.remove(maskkeys::Height);
            mask.params.values.remove(maskkeys::CornerRadius);
        }
        return true;
    }
    if (o.position) {
        const double px = own.value(maskkeys::PosX, offsetFrame);
        const double py = own.value(maskkeys::PosY, offsetFrame);
        mask.params.animated(maskkeys::PosX, px) = keysAt(frames, [&](int64_t f) {
            const QPointF c = centreAt(at(f));
            return motionTransform(motionAt(f), o, c).map(c).x() - half.x();
        });
        mask.params.animated(maskkeys::PosY, py) = keysAt(frames, [&](int64_t f) {
            const QPointF c = centreAt(at(f));
            return motionTransform(motionAt(f), o, c).map(c).y() - half.y();
        });
    }
    if (o.size) {
        for (const QString& key : {maskkeys::ScaleX, maskkeys::ScaleY}) {
            mask.params.animated(key, own.value(key, offsetFrame))
                = keysAt(frames, [&](int64_t f) {
                      return own.value(key, at(f)) * std::max(motionAt(f).scale, 1e-6);
                  });
        }
    }
    if (o.angle) {
        mask.params.animated(maskkeys::Rotation, own.value(maskkeys::Rotation, offsetFrame))
            = keysAt(frames, [&](int64_t f) {
                  return own.value(maskkeys::Rotation, at(f)) + motionAt(f).angleDeg;
              });
    }
    return true;
}

} // namespace kk::tracking
