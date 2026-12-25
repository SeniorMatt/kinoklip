// SPDX-License-Identifier: GPL-3.0-or-later
#include "compositing/tracking/CompMaskTrack.h"

#include "compositing/tracking/MaskTrackJob.h"
#include "compositing/tracking/TrackStore.h"
#include "core/NodeRegistry.h"
#include "render/CompMath.h"

#include <QObject>

#include <algorithm>
#include <set>

namespace kk::tracking {

namespace {

bool isMaskCategory(const CompNode& node)
{
    const NodeDescriptor* d = NodeRegistry::instance().find(node.type);
    return d && d->category == NodeCategory::Mask;
}

/// The picture input of @p node that is connected: the main one, else the first image input.
quint64 pictureInput(const CompNode& node)
{
    const NodeDescriptor* d = NodeRegistry::instance().find(node.type);
    if (!d)
        return 0;
    const NodeLink main = node.inputs.value(d->mainInput);
    if (main.isConnected())
        return main.nodeId;
    for (const PortDescriptor& port : d->inputs) {
        if (port.kind == PortKind::Image && node.inputs.value(port.id).isConnected())
            return node.inputs.value(port.id).nodeId;
    }
    return 0;
}

} // namespace

bool isShapeMaskNode(const CompNode& node)
{
    return node.type == nodetypes::RectangleMask || node.type == nodetypes::EllipseMask
        || node.type == nodetypes::PolygonMask || node.type == nodetypes::BSplineMask
        || node.type == nodetypes::BezierMask;
}

quint64 maskSubjectSource(const Composition& comp, quint64 maskId)
{
    std::set<quint64> seen {maskId};
    std::vector<quint64> open {maskId};
    for (size_t i = 0; i < open.size(); ++i) {
        for (const CompNode& n : comp.nodes) {
            bool uses = false;
            for (const NodeLink& link : n.inputs)
                uses = uses || link.nodeId == open[i];
            if (!uses || !seen.insert(n.id).second)
                continue;
            if (isMaskCategory(n)) {
                open.push_back(n.id); // a chain of masks: go on to what uses it
                continue;
            }
            if (const quint64 picture = pictureInput(n); picture && picture != maskId)
                return picture;
        }
    }
    for (const CompNode& n : comp.nodes) {
        if (n.type == nodetypes::MediaIn && n.transitionSide == 0)
            return n.id;
    }
    return 0;
}

std::optional<CompMaskTrackPlan> planCompMaskTrack(const Composition& comp, quint64 maskId,
    int64_t playhead, int64_t frameCount, QSize frameSize, bool forward, QString* why)
{
    const auto fail = [why](const QString& text) -> std::optional<CompMaskTrackPlan> {
        if (why)
            *why = text;
        return std::nullopt;
    };
    const CompNode* n = comp.node(maskId);
    if (!n || !isShapeMaskNode(*n))
        return fail(QObject::tr("only shape masks can follow a subject"));
    if (n->locked)
        return fail(QObject::tr("the node is locked"));
    if (frameSize.isEmpty())
        return fail(QObject::tr("the picture has no size"));
    const int64_t last = forward ? frameCount - 1 : 0;
    if (playhead < 0 || playhead >= frameCount || playhead == last)
        return fail(QObject::tr("there are no frames in that direction"));
    CompMaskTrackPlan plan;
    plan.nodeId = maskId;
    plan.startFrame = playhead;
    plan.sourceNode = maskSubjectSource(comp, maskId);
    if (!plan.sourceNode)
        return fail(QObject::tr("there is no picture to follow"));

    const MaskData mask = render::compmath::maskOf(*n, playhead, QSizeF(frameSize));
    const QRectF bounds = maskBounds(mask, playhead);
    if (bounds.width() <= 0 && bounds.height() <= 0)
        return fail(QObject::tr("the mask has no shape yet"));

    // The tracked region as on the Edit page: a square a little larger than the mask.
    const double W = frameSize.width(), H = frameSize.height();
    const double side = std::max({bounds.width(), bounds.height(), 24.0}) * 1.1;
    const double size = std::clamp(side / W, 0.02, 0.8);
    const double u = 0.5 + bounds.center().x() / W;
    const double v = 0.5 - bounds.center().y() / H;
    const double hw = size / 2, hh = hw * W / H;
    TrackJob& job = plan.job;
    job.planar = true;
    job.firstFrame = playhead;
    job.lastFrame = last;
    job.startU = u;
    job.startV = v;
    job.startCorners = {u - hw, v + hh, u + hw, v + hh, u + hw, v - hh, u - hw, v - hh};
    job.patternFraction = std::clamp(side / W / 6.0, 0.025, 0.06);
    job.searchFraction = 0.16;
    return plan;
}

bool storeCompMaskTrack(CompNode& target, const std::vector<TrackSample>& samples,
    int64_t startFrame, QSize frameSize, const FollowOptions& options)
{
    if (samples.size() < 2)
        return false;
    CompNode track;
    track.type = nodetypes::PlanarTracker;
    if (!storeTrack(track, samples, startFrame))
        return false;
    FollowOptions o = options;
    o.position = o.size = o.angle = true;
    o.points = false;
    return followTrack(target, track, startFrame, QSizeF(frameSize), o);
}

} // namespace kk::tracking
