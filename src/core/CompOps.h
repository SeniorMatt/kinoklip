// SPDX-License-Identifier: GPL-3.0-or-later
// CompOps — pure operations on a Composition (the Compositing page node graph): default
// graph, adding / removing / connecting nodes, insert into a link, copy / paste, viewers.
// Every UI action builds the new Composition with these and commits it as one undo step
// through Project::setClipComposition().
#pragma once

#include "core/Composition.h"
#include "core/NodeRegistry.h"

#include <QPointF>
#include <QString>
#include <QVector>

#include <optional>

namespace kk::compops {

/// A new composition: MediaIn1 (the clip's own picture) -> MediaOut1, both viewers unset
/// (the right one shows MediaOut). Rendering it changes nothing (isPassThrough()).
[[nodiscard]] Composition defaultComposition();

/// The starting path of a Text node's Path layout: an open, gently rising arc of smooth points
/// (mask-local timeline px around the Center, y down).
[[nodiscard]] AnimatedPath defaultTextPath();
/// A closed shape of @p points smooth Bezier points on a circle of radius @p r (the starting
/// shape of a Bezier mask node).
[[nodiscard]] AnimatedPath defaultBezierShape(double r, int points = 4);
/// A smooth point at (@p x, @p y) whose tangents run along @p dx, @p dy (both handles of length
/// |(dx, dy)| / 3 of the way to the neighbours: the caller passes the Catmull-Rom direction).
[[nodiscard]] MaskPoint smoothPoint(double x, double y, double dx, double dy);

/// Polygon and B-Spline mask points (CompNode::path, mask-local px, y down). Editing keeps the
/// point count equal in every keyframed shape, so keyframes survive.
/// @p p moved so that the line from @p anchor to it runs horizontally, vertically or at 45 degrees
/// (the nearest of the eight directions, the distance from the anchor kept).
[[nodiscard]] QPointF constrainToAngles(QPointF anchor, QPointF p);
/// Inserts a point on the side after point @p after (the last point's side closes the shape) at
/// fraction @p t of that side, in every shape of the node. Returns the new point's index, -1 if
/// @p after is out of range.
int insertPolygonPoint(CompNode& node, qsizetype after, double t);
/// Removes point @p index from every shape; false (nothing changed) if three points or fewer
/// remain or @p index is out of range.
[[nodiscard]] bool removePolygonPoint(CompNode& node, qsizetype index);
/// Moves point @p index of the shape at @p frame (a key is made there if the shape is animated).
[[nodiscard]] bool setPolygonPoint(CompNode& node, int64_t frame, qsizetype index, QPointF pos);
/// Replaces the whole path by one static shape through @p points (drawing a new polygon).
void setPolygonPoints(CompNode& node, const QVector<QPointF>& points);

/// A new composition of a transition built on the Compositing page (spec 128): MediaIn1 (the
/// outgoing clip) and MediaIn2 (the incoming clip) into a Merge whose Blend runs from 0 to 1 over
/// @p duration frames, then MediaOut. Comp frame 0 is the first frame of the transition window.
[[nodiscard]] Composition defaultTransitionComposition(int64_t duration);

/// True for Time Speed and Time Stretcher: nodes that ask their input for another frame.
[[nodiscard]] bool isTimeNode(const QString& type);

/// True if @p comp renders exactly the clip's own picture: following MediaOut's input
/// (through disabled nodes, which pass their main input through) arrives at an enabled
/// MediaIn of the owning clip (no media id). The renderer then skips the evaluation, so a
/// default composition costs nothing. Nodes that do not reach MediaOut do not matter.
[[nodiscard]] bool isPassThrough(const Composition& comp);
/// True when a MediaIn has clip timing of its own (Global In, trims, held frames, Loop or
/// Reverse): it then shows its source at other frames than the composition's (spec 343).
[[nodiscard]] bool mediaInTimed(const CompNode& node);

/// A free node name "<base><n>" (n = 1, 2, ...), e.g. "Merge1", "Merge2".
[[nodiscard]] QString uniqueName(const Composition& comp, const QString& base);

/// A new node of type @p type (NodeRegistry id) with default parameters at @p position, a
/// unique name and a new id; nothing connected. std::nullopt for an unknown type.
[[nodiscard]] std::optional<CompNode> makeNode(
    Composition& comp, const QString& type, QPointF position);

/// Adds a node of type @p type at @p position. Returns its id, 0 for an unknown type.
quint64 addNode(Composition& comp, const QString& type, QPointF position);

/// What addNodeAfter() created.
struct AddResult
{
    quint64 node = 0; ///< the new node (0 = unknown type)
    quint64 merge = 0; ///< the Merge created to combine a source node, or 0
};

/// The toolbar / Select Node action: adds a node of @p type "after" node @p selected.
/// * A node with an image input: inserted between @p selected and everything it feeds.
/// * A source (Background, Text, Fast Noise, MediaIn): a Merge is added after @p selected
///   (background = selected) with the new node as its foreground.
/// * A mask: connected to the selected node's free "mask" port (else unconnected).
/// Without a (valid) selection the node is placed unconnected right of the rightmost node.
/// MediaOut as @p selected adds before it (into its input link).
AddResult addNodeAfter(Composition& comp, const QString& type, quint64 selected);

/// Removes the nodes @p ids (unknown ids and the MediaOut node are skipped). The chain stays
/// connected: an input that read a removed node now reads that node's main input (if its
/// kind fits). Viewer references to removed nodes are cleared. Returns the number removed.
int removeNodes(Composition& comp, const QVector<quint64>& ids);

/// Why connect() refused.
enum class ConnectError {
    None,
    UnknownNode, ///< @p from or @p to does not exist (or has an unknown type)
    UnknownPort, ///< @p to has no such input / @p from no such output
    WrongKind, ///< a mask output into an image input
    Cycle ///< the link would make @p from depend on itself
};

/// True if an output of kind @p output may feed an input of kind @p input: same kind, or an
/// image into a mask input (its alpha is the matte); a mask never feeds an image input; a particle
/// stream (spec 129) only feeds particle inputs and a picture never feeds one; the same for a 3D
/// scene (spec 130).
[[nodiscard]] bool kindsCompatible(PortKind output, PortKind input);

/// True if @p node depends (through its inputs, transitively) on node @p on (or is it).
[[nodiscard]] bool dependsOn(const Composition& comp, quint64 node, quint64 on);

/// Connects output @p output of @p from to input @p port of @p to (replacing what was
/// connected there). Refuses cycles and wrong kinds.
ConnectError connect(Composition& comp, quint64 from, int output, quint64 to, const QString& port);

/// Disconnects input @p port of @p to. False if nothing was connected.
bool disconnect(Composition& comp, quint64 to, const QString& port);

/// Drops node @p node onto the link arriving at input @p port of @p to: the link's source
/// feeds @p node's main input and @p node feeds @p port. Refused (false) when the link is
/// not connected, @p node has no main input, the kinds do not fit or it would make a cycle.
bool insertIntoLink(Composition& comp, quint64 node, quint64 to, const QString& port);

/// Shift-drag of an existing tile onto a link: @p node leaves its place (what read it now
/// reads its main input's source, or nothing; its main input is cleared) and is inserted as
/// insertIntoLink() does. Nothing changes when the move is refused (kinds, cycle).
bool moveIntoLink(Composition& comp, quint64 node, quint64 to, const QString& port);

/// Node types a node of type @p type can be replaced by: the same input ports (ids, kinds),
/// main input, output count and output kind, never MediaOut. Excludes @p type itself.
[[nodiscard]] QStringList replacementTypes(const QString& type);

/// Replace Tool: node @p node becomes a node of type @p type. Links in and out are kept; a
/// parameter with the same key in both types is carried over, the others get the new type's
/// defaults. A name made of the old base and a number follows the new type. False when
/// @p type is not in replacementTypes() or the node is locked.
bool replaceType(Composition& comp, quint64 node, const QString& type);

/// Paste Settings: copies the parameters of @p from onto every node of @p targets with the
/// same type (locked nodes and @p from itself are skipped). Returns the number changed.
int pasteSettings(Composition& comp, const CompNode& from, const QVector<quint64>& targets);

/// Fusion's "drop a connection on an output": a Merge is added right of @p target with
/// @p target as its background and @p fg (the dragged node) as its foreground; everything that
/// read @p target (except @p fg and the Merge) now reads the Merge, so the chain continues
/// through it. Returns the Merge's id, or 0 when refused (unknown nodes, same node, a mask
/// output, a cycle: @p target would read the Merge through @p fg).
quint64 mergeOnto(Composition& comp, quint64 fg, quint64 target);

/// Moves the nodes @p ids by @p delta (grid units).
void moveNodes(Composition& comp, const QVector<quint64>& ids, QPointF delta);

/// Renames @p node. Refused (false) for an empty name or one another node has.
bool renameNode(Composition& comp, quint64 node, const QString& name);

/// Enables @p node, or disables it (pass-through of its main input). False if unknown.
bool setEnabled(Composition& comp, quint64 node, bool enabled);

/// Copies the nodes @p ids (and the links between them; links from other nodes are
/// dropped). The MediaOut node is never copied.
[[nodiscard]] QVector<CompNode> copyNodes(const Composition& comp, const QVector<quint64>& ids);

/// Pastes @p nodes (from copyNodes() or the clipboard JSON) into @p comp, moved by
/// @p offset: new ids, unique names (a taken name gets the next free number), links between
/// pasted nodes remapped, links to nodes outside the pasted set dropped, unknown types and
/// MediaOut nodes skipped. Returns the new ids in the order of @p nodes.
QVector<quint64> pasteNodes(Composition& comp, const QVector<CompNode>& nodes, QPointF offset);

/// Sets the node shown in the left / right viewer (0 = none / MediaOut for the right one);
/// unknown ids become 0.
void setViewerNodes(Composition& comp, quint64 left, quint64 right);

/// The nodes @p target depends on (and @p target itself), each after every node it reads:
/// the evaluation order of a pull from @p target. Disabled nodes still list their main
/// input only (that is all they read). Empty for an unknown @p target.
[[nodiscard]] QVector<quint64> evaluationOrder(const Composition& comp, quint64 target);

/// The input link that disabled node @p node passes through (its main input), or nullptr.
[[nodiscard]] const NodeLink* mainInputLink(const CompNode& node);

} // namespace kk::compops
