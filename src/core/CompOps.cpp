// SPDX-License-Identifier: GPL-3.0-or-later
// CompOps implementation (pure functions on Composition values).
#include "core/CompOps.h"

#include "core/CompGroups.h"
#include "core/CompLinks.h"

#include <QHash>
#include <QSet>

#include <cmath>
#include <functional>

namespace kk::compops {

namespace {

/// Spacing of nodes placed automatically (grid units: 1 = one tile height). The node editor
/// draws tiles 3.4 units wide (NodeEditor::kTileWidth), so a step of 4.5 leaves a gap for the
/// link between neighbours.
constexpr double kStepX = 4.5;
constexpr double kStepY = 1.5;

const NodeDescriptor* descriptorOf(const CompNode& n)
{
    return NodeRegistry::instance().find(n.type);
}

PortKind outputKindOf(const CompNode& n)
{
    const NodeDescriptor* d = descriptorOf(n);
    return d ? d->outputKind : PortKind::Image;
}

/// Kind of input @p port of @p n (Image if unknown).
PortKind inputKindOf(const CompNode& n, const QString& port)
{
    const NodeDescriptor* d = descriptorOf(n);
    const NodePort* p = d ? d->input(port) : nullptr;
    return p ? p->kind : PortKind::Image;
}

/// Moves every node downstream of @p from (not @p from itself) right by @p dx.
void shiftDownstream(Composition& comp, quint64 from, double dx)
{
    QVector<quint64> ids;
    for (const CompNode& n : comp.nodes) {
        if (n.id != from && dependsOn(comp, n.id, from))
            ids.append(n.id);
    }
    moveNodes(comp, ids, QPointF(dx, 0));
}

/// Makes every input that reads output 0 of @p from read @p to instead (except @p to's own).
void rewireConsumers(Composition& comp, quint64 from, quint64 to)
{
    for (CompNode& n : comp.nodes) {
        if (n.id == to)
            continue;
        for (auto it = n.inputs.begin(); it != n.inputs.end(); ++it) {
            if (it->nodeId == from && it->outputIndex == 0)
                *it = NodeLink {to, 0};
        }
    }
}

/// The base of a node name: "Merge12" -> "Merge".
QString nameBase(const QString& name)
{
    qsizetype end = name.size();
    while (end > 0 && name.at(end - 1).isDigit())
        --end;
    return end > 0 ? name.left(end) : QStringLiteral("Node");
}

bool nameTaken(const Composition& comp, const QString& name, quint64 except = 0)
{
    for (const CompNode& n : comp.nodes) {
        if (n.id != except && n.name == name)
            return true;
    }
    return false;
}

/// A regular pentagon of radius @p r (mask-local px): the starting shape of a Polygon node.
AnimatedPath defaultPolygon(double r)
{
    AnimatedPath path;
    MaskPath shape;
    for (int i = 0; i < 5; ++i) {
        const double a = -M_PI / 2 + i * 2 * M_PI / 5;
        MaskPoint p;
        p.x = r * std::cos(a);
        p.y = r * std::sin(a);
        shape.append(p);
    }
    path.shapes = {shape};
    return path;
}

} // namespace

MaskPoint smoothPoint(double x, double y, double dx, double dy)
{
    MaskPoint p;
    p.x = x;
    p.y = y;
    p.inX = -dx / 3.0;
    p.inY = -dy / 3.0;
    p.outX = dx / 3.0;
    p.outY = dy / 3.0;
    p.smooth = true;
    return p;
}

AnimatedPath defaultTextPath()
{
    AnimatedPath path;
    path.shapes = {MaskPath {smoothPoint(-480, 120, 480, -240), smoothPoint(0, -60, 480, 0),
        smoothPoint(480, 120, 480, 240)}};
    return path;
}

AnimatedPath defaultBezierShape(double r, int points)
{
    AnimatedPath path;
    MaskPath shape;
    const int n = std::max(3, points);
    // Kappa-like handle length for n points on a circle: 4/3 * tan(pi / (2n)) of the radius.
    const double handle = r * 4.0 / 3.0 * std::tan(M_PI / (2.0 * n));
    for (int i = 0; i < n; ++i) {
        const double a = -M_PI / 2 + i * 2 * M_PI / n;
        // Clockwise on screen (y down): the tangent at angle a is (-sin a, cos a).
        MaskPoint p = smoothPoint(r * std::cos(a), r * std::sin(a), -std::sin(a) * handle * 3.0,
            std::cos(a) * handle * 3.0);
        shape.append(p);
    }
    path.shapes = {shape};
    return path;
}

Composition defaultComposition()
{
    Composition comp;
    const quint64 in = addNode(comp, nodetypes::MediaIn, QPointF(0, 0));
    const quint64 out = addNode(comp, nodetypes::MediaOut, QPointF(2 * kStepX, 0));
    comp.mediaOutId = out;
    connect(comp, in, 0, out, nodeports::Input);
    return comp;
}

Composition defaultTransitionComposition(int64_t duration)
{
    Composition comp;
    const quint64 in1 = addNode(comp, nodetypes::MediaIn, QPointF(0, 0));
    const quint64 in2 = addNode(comp, nodetypes::MediaIn, QPointF(0, 2.5));
    comp.node(in1)->transitionSide = 1;
    comp.node(in1)->name = QStringLiteral("MediaIn1");
    comp.node(in2)->transitionSide = 2;
    comp.node(in2)->name = QStringLiteral("MediaIn2");
    const quint64 merge = addNode(comp, nodetypes::Merge, QPointF(kStepX, 0));
    const quint64 out = addNode(comp, nodetypes::MediaOut, QPointF(2 * kStepX, 0));
    comp.mediaOutId = out;
    connect(comp, in1, 0, merge, nodeports::Background);
    connect(comp, in2, 0, merge, nodeports::Foreground);
    connect(comp, merge, 0, out, nodeports::Input);
    // The Blend runs from the outgoing to the incoming clip over the window: the same
    // (frame + 1) / (duration + 1) steps as the built-in transitions (TransitionSpan::progress()).
    AnimatedValue& blend = comp.node(merge)->params.animated(nodekeys::Opacity, 0.0);
    Keyframe first;
    first.frame = -1;
    first.value = 0.0;
    Keyframe last;
    last.frame = std::max<int64_t>(1, duration);
    last.value = 1.0;
    blend.keys = {first, last};
    return comp;
}

bool mediaInTimed(const CompNode& node)
{
    if (node.type != nodetypes::MediaIn)
        return false;
    for (const QString& key : {nodekeys::GlobalIn, nodekeys::TrimIn, nodekeys::TrimOut,
             nodekeys::HoldFirst, nodekeys::HoldLast}) {
        const auto it = node.params.values.constFind(key);
        if (it != node.params.values.cend()
            && (it->base != 0.0 || it->isAnimated() || !it->modifiers.isEmpty()))
            return true;
    }
    return node.params.staticValue(nodekeys::Loop, false).toBool()
        || node.params.staticValue(nodekeys::Reverse, false).toBool();
}

bool isPassThrough(const Composition& comp)
{
    const CompNode* out = comp.node(comp.mediaOutId);
    if (!out)
        return false;
    const auto it = out->inputs.constFind(nodeports::Input);
    if (it == out->inputs.constEnd() || it->outputIndex != 0)
        return false;
    const CompNode* n = comp.node(it->nodeId);
    for (int guard = 0; n && guard < comp.nodes.size(); ++guard) {
        if (n->enabled)
            return n->type == nodetypes::MediaIn && n->mediaId.isEmpty() && !mediaInTimed(*n);
        const NodeLink* main = mainInputLink(*n);
        if (!main || main->outputIndex != 0)
            return false;
        n = comp.node(main->nodeId);
    }
    return false;
}

QString uniqueName(const Composition& comp, const QString& base)
{
    for (int i = 1;; ++i) {
        const QString name = base + QString::number(i);
        if (!nameTaken(comp, name))
            return name;
    }
}

std::optional<CompNode> makeNode(Composition& comp, const QString& type, QPointF position)
{
    const NodeDescriptor* d = NodeRegistry::instance().find(type);
    if (!d)
        return std::nullopt;
    CompNode n;
    n.id = comp.allocateId();
    n.type = type;
    n.name = uniqueName(comp, d->nameBase);
    n.position = position;
    n.params = NodeRegistry::instance().defaultParams(type);
    if (type == nodetypes::PolygonMask || type == nodetypes::BSplineMask)
        n.path = defaultPolygon(216.0); // a fifth of a 1080 px frame height
    else if (type == nodetypes::BezierMask)
        n.path = defaultBezierShape(216.0);
    else if (type == nodetypes::Text)
        n.path = defaultTextPath();
    return n;
}

/// Moves @p want up in steps of kStepY until no node tile (3.4 x 1 units) overlaps it.
QPointF freeSpot(const Composition& comp, QPointF want, double dir = -1.0)
{
    constexpr double kW = 3.6;
    constexpr double kH = 1.1;
    for (int guard = 0; guard < 200; ++guard) {
        bool hit = false;
        for (const CompNode& n : comp.nodes) {
            if (std::abs(n.position.x() - want.x()) < kW && std::abs(n.position.y() - want.y()) < kH) {
                hit = true;
                break;
            }
        }
        if (!hit)
            break;
        want.setY(want.y() + dir * kStepY);
    }
    return want;
}

quint64 addNode(Composition& comp, const QString& type, QPointF position)
{
    std::optional<CompNode> n = makeNode(comp, type, position);
    if (!n)
        return 0;
    const quint64 id = n->id;
    comp.nodes.append(std::move(*n));
    return id;
}

AddResult addNodeAfter(Composition& comp, const QString& type, quint64 selected)
{
    AddResult result;
    const NodeDescriptor* d = NodeRegistry::instance().find(type);
    if (!d)
        return result;
    const CompNode* sel = comp.node(selected);
    if (sel && sel->type == nodetypes::MediaOut) {
        // "After" MediaOut means into its input: after whatever feeds it.
        const auto it = sel->inputs.constFind(nodeports::Input);
        if (it != sel->inputs.constEnd() && comp.node(it->nodeId))
            return addNodeAfter(comp, type, it->nodeId);
        const QPointF pos = sel->position - QPointF(kStepX, 0);
        result.node = addNode(comp, type, pos);
        if (!d->mainInput.isEmpty() || d->outputKind == PortKind::Image)
            connect(comp, result.node, 0, selected, nodeports::Input);
        return result;
    }
    if (!sel) {
        double maxX = -kStepX;
        double y = 0.0;
        for (const CompNode& n : comp.nodes) {
            if (n.position.x() > maxX) {
                maxX = n.position.x();
                y = n.position.y();
            }
        }
        result.node = addNode(comp, type, freeSpot(comp, QPointF(maxX + kStepX, y), 1.0));
        return result;
    }
    const QPointF selPos = sel->position;
    const quint64 selId = sel->id;
    const bool selHasFreeMask = [&] {
        const NodeDescriptor* sd = descriptorOf(*sel);
        const NodePort* mp = sd ? sd->input(nodeports::Mask) : nullptr;
        return mp && mp->kind == PortKind::Mask && !sel->inputs.contains(nodeports::Mask);
    }();
    // `sel` may dangle from here on (nodes are appended).
    if (d->outputKind == PortKind::Mask) {
        result.node = addNode(comp, type, freeSpot(comp, selPos - QPointF(0, kStepY)));
        if (selHasFreeMask)
            connect(comp, result.node, 0, selId, nodeports::Mask);
        return result;
    }
    if ((d->outputKind == PortKind::Particles || d->outputKind == PortKind::Scene3D)
        && d->mainInput.isEmpty()) {
        // A particle or 3D source (pEmitter, Image Plane 3D, a camera) is not merged over a
        // picture: it sits below the node.
        result.node = addNode(comp, type, freeSpot(comp, selPos - QPointF(0, kStepY)));
        return result;
    }
    if (d->isSource()) {
        // Background / Text / noise / another MediaIn: merged over the selected node.
        shiftDownstream(comp, selId, kStepX);
        result.merge = addNode(comp, nodetypes::Merge, selPos + QPointF(kStepX, 0));
        result.node = addNode(comp, type, freeSpot(comp, selPos + QPointF(kStepX, -kStepY)));
        rewireConsumers(comp, selId, result.merge);
        if (kindsCompatible(outputKindOf(*comp.node(selId)), PortKind::Image))
            connect(comp, selId, 0, result.merge, nodeports::Background);
        connect(comp, result.node, 0, result.merge, nodeports::Foreground);
        return result;
    }
    // A node with an image input: between the selected node and what it feeds.
    shiftDownstream(comp, selId, kStepX);
    result.node = addNode(comp, type, selPos + QPointF(kStepX, 0));
    if (kindsCompatible(
            outputKindOf(*comp.node(selId)), inputKindOf(*comp.node(result.node), d->mainInput))) {
        rewireConsumers(comp, selId, result.node);
        connect(comp, selId, 0, result.node, d->mainInput);
    }
    return result;
}

quint64 mergeOnto(Composition& comp, quint64 fg, quint64 target)
{
    const CompNode* f = comp.node(fg);
    const CompNode* t = comp.node(target);
    if (!f || !t || fg == target || t->type == nodetypes::MediaOut
        || !kindsCompatible(outputKindOf(*f), PortKind::Image)
        || !kindsCompatible(outputKindOf(*t), PortKind::Image))
        return 0;
    const QPointF tPos = t->position;
    shiftDownstream(comp, target, kStepX);
    const quint64 merge = addNode(comp, nodetypes::Merge, tPos + QPointF(kStepX, 0));
    if (!merge)
        return 0;
    // Consumers of the target move to the Merge, except the dragged node (it would loop).
    for (CompNode& n : comp.nodes) {
        if (n.id == merge || n.id == fg)
            continue;
        for (auto it = n.inputs.begin(); it != n.inputs.end(); ++it) {
            if (it->nodeId == target && it->outputIndex == 0)
                *it = NodeLink {merge, 0};
        }
    }
    if (connect(comp, target, 0, merge, nodeports::Background) != ConnectError::None
        || connect(comp, fg, 0, merge, nodeports::Foreground) != ConnectError::None)
        return 0; // the caller discards the edit
    return merge;
}

int removeNodes(Composition& comp, const QVector<quint64>& ids)
{
    QSet<quint64> removed;
    for (quint64 id : ids) {
        if (id != comp.mediaOutId && comp.node(id))
            removed.insert(id);
    }
    if (removed.isEmpty())
        return 0;
    // Groups, macros and instances (spec 120): the members of a removed group stay and leave it,
    // the controls of a removed macro are cut loose (the inner parameters keep their values) and
    // an instance of a removed node keeps what it showed.
    for (const quint64 id : QVector<quint64>(removed.cbegin(), removed.cend())) {
        const CompNode* g = comp.node(id);
        if (!g)
            continue;
        if (g->macro) {
            for (const MacroControl& c : g->controls) {
                CompNode* inner = comp.node(c.node);
                if (inner && !removed.contains(inner->id))
                    complinks::disconnectParam(comp, inner->id, c.paramKey, 0);
            }
        }
    }
    for (CompNode& n : comp.nodes) {
        if (removed.contains(n.id))
            continue;
        if (n.instanceOf != 0 && removed.contains(n.instanceOf)) {
            if (const CompNode* src = comp.node(n.instanceOf)) {
                n.params = src->params;
                n.path = src->path;
                n.mediaId = src->mediaId;
            }
            n.instanceOf = 0;
        }
        if (n.group != 0 && removed.contains(n.group)) {
            const CompNode* g = comp.node(n.group);
            n.group = g ? g->group : 0;
            while (n.group != 0 && removed.contains(n.group)) {
                const CompNode* up = comp.node(n.group);
                n.group = up ? up->group : 0;
            }
        }
    }
    // What an input reading a removed node reads instead: that node's main input, following
    // further removed nodes (a removed chain collapses to what fed it).
    const auto replacement = [&](NodeLink link) -> std::optional<NodeLink> {
        for (int guard = 0; guard <= comp.nodes.size(); ++guard) {
            if (!removed.contains(link.nodeId))
                return link;
            const CompNode* n = comp.node(link.nodeId);
            const NodeLink* main = n ? mainInputLink(*n) : nullptr;
            if (!main || link.outputIndex != 0)
                return std::nullopt;
            link = *main;
        }
        return std::nullopt;
    };
    for (CompNode& n : comp.nodes) {
        if (removed.contains(n.id))
            continue;
        for (auto it = n.inputs.begin(); it != n.inputs.end();) {
            if (!removed.contains(it->nodeId)) {
                ++it;
                continue;
            }
            const std::optional<NodeLink> to = replacement(*it);
            const CompNode* src = to ? comp.node(to->nodeId) : nullptr;
            if (src && kindsCompatible(outputKindOf(*src), inputKindOf(n, it.key()))) {
                *it = *to;
                ++it;
            } else {
                it = n.inputs.erase(it);
            }
        }
    }
    comp.nodes.removeIf([&removed](const CompNode& n) { return removed.contains(n.id); });
    if (removed.contains(comp.leftViewerNode))
        comp.leftViewerNode = 0;
    if (removed.contains(comp.rightViewerNode))
        comp.rightViewerNode = 0;
    return int(removed.size());
}

bool kindsCompatible(PortKind output, PortKind input)
{
    return output == input || (output == PortKind::Image && input == PortKind::Mask);
}

bool dependsOn(const Composition& comp, quint64 node, quint64 on)
{
    QSet<quint64> seen;
    QVector<quint64> stack {node};
    while (!stack.isEmpty()) {
        const quint64 id = stack.takeLast();
        if (id == on)
            return true;
        if (seen.contains(id))
            continue;
        seen.insert(id);
        if (const CompNode* n = comp.node(id)) {
            for (const NodeLink& l : n->inputs) {
                if (l.isConnected())
                    stack.append(l.nodeId);
            }
        }
    }
    return false;
}

ConnectError connect(Composition& comp, quint64 from, int output, quint64 to, const QString& port)
{
    const CompNode* src = comp.node(from);
    CompNode* dst = comp.node(to);
    const NodeDescriptor* sd = src ? descriptorOf(*src) : nullptr;
    const NodeDescriptor* dd = dst ? descriptorOf(*dst) : nullptr;
    if (!sd || !dd)
        return ConnectError::UnknownNode;
    const NodePort* p = dd->input(port);
    if (!p || output < 0 || output >= sd->outputs)
        return ConnectError::UnknownPort;
    if (!kindsCompatible(sd->outputKind, p->kind))
        return ConnectError::WrongKind;
    if (dependsOn(comp, from, to))
        return ConnectError::Cycle;
    dst->inputs.insert(port, NodeLink {from, output});
    // A picture linked to a Tracker's Foreground is there to follow the track (Fusion's
    // Match Move): a Tracker still on its default Output (None) switches to Match Move, so the
    // link does something at once. The Output can be set back afterwards.
    if (dst->type == nodetypes::Tracker && port == nodeports::Foreground
        && dst->params.staticValue(nodekeys::TrackMode, trackmodes::None).toString()
            == trackmodes::None)
        dst->params.setStatic(nodekeys::TrackMode, trackmodes::MatchMove);
    return ConnectError::None;
}

bool disconnect(Composition& comp, quint64 to, const QString& port)
{
    CompNode* n = comp.node(to);
    return n && n->inputs.remove(port) > 0;
}

bool insertIntoLink(Composition& comp, quint64 node, quint64 to, const QString& port)
{
    CompNode* target = comp.node(to);
    CompNode* inserted = comp.node(node);
    if (!target || !inserted || node == to)
        return false;
    const auto it = target->inputs.constFind(port);
    if (it == target->inputs.constEnd() || it->nodeId == node)
        return false;
    const NodeLink link = *it;
    const CompNode* src = comp.node(link.nodeId);
    const NodeDescriptor* d = descriptorOf(*inserted);
    if (!src || !d || d->mainInput.isEmpty() || d->outputs < 1)
        return false;
    if (!kindsCompatible(outputKindOf(*src), inputKindOf(*inserted, d->mainInput))
        || !kindsCompatible(d->outputKind, inputKindOf(*target, port)))
        return false;
    // After the insert `node` reads the link's source and `to` reads `node`.
    if (dependsOn(comp, link.nodeId, node) || dependsOn(comp, node, to))
        return false;
    inserted->inputs.insert(d->mainInput, link);
    comp.node(to)->inputs.insert(port, NodeLink {node, 0});
    return true;
}

/// Keys of the Common Controls (Settings section): carried over by Replace Tool.
static bool isCommonKey(const QString& key)
{
    return key.size() > 2 && key.startsWith(QLatin1String("cc")) && key.at(2).isUpper();
}

bool moveIntoLink(Composition& comp, quint64 node, quint64 to, const QString& port)
{
    const CompNode* n = comp.node(node);
    const NodeDescriptor* d = n ? descriptorOf(*n) : nullptr;
    if (!d || d->mainInput.isEmpty() || d->outputs < 1 || node == to)
        return false;
    const Composition backup = comp;
    const NodeLink source = n->inputs.value(d->mainInput);
    for (CompNode& other : comp.nodes) {
        for (auto it = other.inputs.begin(); it != other.inputs.end();) {
            if (it->nodeId != node) {
                ++it;
            } else if (source.isConnected() && comp.node(source.nodeId)
                && kindsCompatible(
                    outputKindOf(*comp.node(source.nodeId)), inputKindOf(other, it.key()))) {
                *it = source;
                ++it;
            } else {
                it = other.inputs.erase(it);
            }
        }
    }
    comp.node(node)->inputs.remove(d->mainInput);
    if (!insertIntoLink(comp, node, to, port)) {
        comp = backup;
        return false;
    }
    return true;
}

QStringList replacementTypes(const QString& type)
{
    QStringList out;
    const NodeDescriptor* from = NodeRegistry::instance().find(type);
    if (!from || type == nodetypes::MediaOut)
        return out;
    for (const NodeDescriptor& d : NodeRegistry::instance().all()) {
        if (d.id == type || d.id == nodetypes::MediaOut || d.mainInput != from->mainInput
            || d.outputs != from->outputs || d.outputKind != from->outputKind
            || d.inputs.size() != from->inputs.size())
            continue;
        bool same = true;
        for (const NodePort& p : from->inputs) {
            const NodePort* q = d.input(p.id);
            same = same && q && q->kind == p.kind;
        }
        if (same)
            out.append(d.id);
    }
    return out;
}

bool replaceType(Composition& comp, quint64 node, const QString& type)
{
    CompNode* n = comp.node(node);
    if (!n || n->locked || !replacementTypes(n->type).contains(type))
        return false;
    const NodeDescriptor* from = descriptorOf(*n);
    const NodeDescriptor* to = NodeRegistry::instance().find(type);
    const ParamSet defaults = NodeRegistry::instance().defaultParams(type);
    ParamSet params = defaults;
    for (auto it = n->params.values.cbegin(); it != n->params.values.cend(); ++it)
        if ((to->param(it.key()) && from->param(it.key())) || isCommonKey(it.key()))
            params.values.insert(it.key(), it.value());
    for (auto it = n->params.statics.cbegin(); it != n->params.statics.cend(); ++it)
        if ((to->param(it.key()) && from->param(it.key())) || isCommonKey(it.key()))
            params.statics.insert(it.key(), it.value());
    // A default name (base + number) follows the new type; a name the user chose stays.
    QString digits = n->name.mid(from->nameBase.size());
    bool isNumber = false;
    digits.toInt(&isNumber);
    const bool defaultName = n->name.startsWith(from->nameBase) && isNumber;
    n->type = type;
    n->params = params;
    n->mediaId.clear();
    n->path = type == nodetypes::PolygonMask ? defaultPolygon(216.0)
        : type == nodetypes::BezierMask      ? defaultBezierShape(216.0)
        : type == nodetypes::Text            ? defaultTextPath()
                                             : AnimatedPath {};
    if (defaultName)
        n->name = uniqueName(comp, to->nameBase);
    return true;
}

int pasteSettings(Composition& comp, const CompNode& from, const QVector<quint64>& targets)
{
    int changed = 0;
    for (quint64 id : targets) {
        CompNode* n = comp.node(id);
        if (!n || n->locked || n->id == from.id || n->type != from.type || n->params == from.params)
            continue;
        n->params = from.params;
        if (n->type == nodetypes::PolygonMask || n->type == nodetypes::BezierMask
            || n->type == nodetypes::Text)
            n->path = from.path;
        ++changed;
    }
    return changed;
}

void moveNodes(Composition& comp, const QVector<quint64>& ids, QPointF delta)
{
    for (CompNode& n : comp.nodes) {
        if (ids.contains(n.id))
            n.position += delta;
    }
}

bool renameNode(Composition& comp, quint64 node, const QString& name)
{
    CompNode* n = comp.node(node);
    const QString trimmed = name.trimmed();
    if (!n || trimmed.isEmpty() || nameTaken(comp, trimmed, node))
        return false;
    n->name = trimmed;
    return true;
}

bool setEnabled(Composition& comp, quint64 node, bool enabled)
{
    CompNode* n = comp.node(node);
    if (!n)
        return false;
    n->enabled = enabled;
    return true;
}

QVector<CompNode> copyNodes(const Composition& comp, const QVector<quint64>& ids)
{
    QSet<quint64> set;
    // A group is copied with everything inside it.
    for (quint64 id : compgroups::withMembers(comp, ids)) {
        if (id != comp.mediaOutId)
            set.insert(id);
    }
    QVector<CompNode> out;
    for (const CompNode& n : comp.nodes) {
        if (!set.contains(n.id) || n.type == nodetypes::MediaOut)
            continue;
        CompNode copy = n;
        if (!set.contains(copy.group))
            copy.group = 0; // its group is not copied: it goes to the top level
        copy.inputs.removeIf(
            [&set](QMap<QString, NodeLink>::iterator it) { return !set.contains(it->nodeId); });
        out.append(std::move(copy));
    }
    return out;
}

QVector<quint64> pasteNodes(Composition& comp, const QVector<CompNode>& nodes, QPointF offset)
{
    QHash<quint64, quint64> idMap;
    QVector<quint64> created;
    const qsizetype first = comp.nodes.size();
    for (const CompNode& n : nodes) {
        if (n.type == nodetypes::MediaOut || !NodeRegistry::instance().find(n.type))
            continue;
        CompNode copy = n;
        copy.id = comp.allocateId();
        if (n.id != 0)
            idMap.insert(n.id, copy.id);
        if (copy.name.trimmed().isEmpty() || nameTaken(comp, copy.name))
            copy.name = uniqueName(comp, nameBase(copy.name.trimmed()));
        copy.position += offset;
        created.append(copy.id);
        comp.nodes.append(std::move(copy));
    }
    for (qsizetype i = first; i < comp.nodes.size(); ++i) {
        CompNode& n = comp.nodes[i];
        for (auto it = n.inputs.begin(); it != n.inputs.end();) {
            const auto mapped = idMap.constFind(it->nodeId);
            if (mapped == idMap.constEnd()) {
                it = n.inputs.erase(it);
            } else {
                it->nodeId = *mapped;
                ++it;
            }
        }
        // Groups and instances follow the copies.
        n.group = idMap.value(n.group, 0);
        if (n.instanceOf != 0)
            n.instanceOf = idMap.value(
                n.instanceOf, n.instanceOf); // a copy of the original, or the original
        for (qsizetype c = n.controls.size() - 1; c >= 0; --c) {
            const auto mappedNode = idMap.constFind(n.controls[c].node);
            if (mappedNode == idMap.constEnd())
                n.controls.removeAt(c); // its inner node was not copied
            else
                n.controls[c].node = *mappedNode;
        }
        if (n.macro && n.controls.isEmpty())
            n.macro = false;
        // Parameter links (Connect To) between pasted nodes follow the copies.
        for (AnimatedValue& v : n.params.values) {
            for (ParamModifier& m : v.modifiers) {
                const auto mapped = idMap.constFind(m.targetNode);
                if (m.kind == ModifierKind::Connect && mapped != idMap.constEnd())
                    m.targetNode = *mapped;
            }
        }
    }
    return created;
}

void setViewerNodes(Composition& comp, quint64 left, quint64 right)
{
    comp.leftViewerNode = comp.node(left) ? left : 0;
    comp.rightViewerNode = comp.node(right) ? right : 0;
}

QVector<quint64> evaluationOrder(const Composition& comp, quint64 target)
{
    QVector<quint64> order;
    if (!comp.node(target))
        return order;
    QSet<quint64> done;
    QSet<quint64> active; // on the current path: guards against cycles in damaged data
    const std::function<void(quint64)> visit = [&](quint64 id) {
        if (done.contains(id) || active.contains(id))
            return;
        const CompNode* n = comp.node(id);
        if (!n)
            return;
        active.insert(id);
        if (!n->enabled) {
            if (const NodeLink* main = mainInputLink(*n))
                visit(main->nodeId);
        } else if (isTimeNode(n->type)) {
            // The input of a time node is evaluated at another time, by its own pull (the
            // renderer calls evaluate() again for it), so it is not part of this order.
        } else {
            // Descriptor order first (deterministic, matches the tiles), then any other port.
            const NodeDescriptor* d = descriptorOf(*n);
            if (d) {
                for (const NodePort& p : d->inputs) {
                    if (p.analysisOnly)
                        continue; // only looked at by the UI (tracking), never drawn
                    const auto it = n->inputs.constFind(p.id);
                    if (it != n->inputs.constEnd())
                        visit(it->nodeId);
                }
            }
        }
        active.remove(id);
        done.insert(id);
        order.append(id);
    };
    visit(target);
    return order;
}

QPointF constrainToAngles(QPointF anchor, QPointF p)
{
    const QPointF d = p - anchor;
    const double len = std::hypot(d.x(), d.y());
    if (len < 1e-9)
        return p;
    const double step = M_PI / 4.0;
    const double a = std::round(std::atan2(d.y(), d.x()) / step) * step;
    return anchor + QPointF(std::cos(a), std::sin(a)) * len;
}

int insertPolygonPoint(CompNode& node, qsizetype after, double t)
{
    MaskData m;
    m.path = node.path;
    m.shape = MaskShape::Polygon;
    m.closed = true;
    const qsizetype at = insertPathPoint(m, after, t);
    if (at < 0)
        return -1;
    node.path = m.path;
    return int(at);
}

bool removePolygonPoint(CompNode& node, qsizetype index)
{
    if (index < 0 || node.path.pointCount() <= 3 || index >= node.path.pointCount())
        return false;
    MaskData m;
    m.path = node.path;
    removePathPoint(m, index);
    node.path = m.path;
    return true;
}

bool setPolygonPoint(CompNode& node, int64_t frame, qsizetype index, QPointF pos)
{
    MaskPath path = node.path.at(double(frame));
    if (index < 0 || index >= path.size())
        return false;
    path[index].x = pos.x();
    path[index].y = pos.y();
    node.path.setShape(frame, path);
    return true;
}

void setPolygonPoints(CompNode& node, const QVector<QPointF>& points)
{
    MaskPath shape;
    for (const QPointF& pt : points) {
        MaskPoint mp;
        mp.x = pt.x();
        mp.y = pt.y();
        shape.append(mp);
    }
    AnimatedPath path;
    path.shapes = {shape};
    node.path = path;
}

bool isTimeNode(const QString& type)
{
    return type == nodetypes::TimeSpeed || type == nodetypes::TimeStretcher;
}

const NodeLink* mainInputLink(const CompNode& node)
{
    const NodeDescriptor* d = descriptorOf(node);
    if (!d || d->mainInput.isEmpty())
        return nullptr;
    const auto it = node.inputs.constFind(d->mainInput);
    return it == node.inputs.constEnd() || !it->isConnected() ? nullptr : &*it;
}

} // namespace kk::compops
