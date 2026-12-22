// SPDX-License-Identifier: GPL-3.0-or-later
// CompSession — the composition open on the Compositing page: which clip, its graph, the node
// selection, what each viewer shows, and every editing command of the node editor.
#pragma once

#include "core/CompGroups.h"
#include "core/Composition.h"
#include "core/ParamModifier.h"

#include <QColor>
#include <QObject>
#include <QPair>
#include <QPointF>
#include <QRectF>
#include <QSet>
#include <QSize>
#include <QVector>

#include <cstdint>
#include <functional>
#include <optional>
#include <utility>

namespace kk {

struct AppContext;
struct ClipData;

/// State and commands of the Compositing page, shared by its node editor, viewers, inspector
/// and transport (none of them edit the project directly).
///
/// - **Clip.** openClip() shows a clip's composition. A clip without one shows the default
///   graph (MediaIn1 -> MediaOut1) without storing it: the composition is created by the first
///   edit, so merely viewing changes nothing (spec 42b).
/// - **Edits.** Every command is one undo step through compadapter::setClipComposition();
///   gestures (inspector slider drags) use beginGesture() / modifyLive() / endGesture().
///   The page's view state (viewer nodes, node editor centre and zoom) is written into the
///   composition with the next edit, never as a step of its own.
/// - **Selection** of nodes and notes is UI state (not undoable), pruned on every change.
///
/// Commands are plain methods with explicit arguments (docs/archive/plan.md 5.9b): the widgets only map
/// mouse and keys to them.
///
/// Thread-safety: GUI thread only.
class CompSession : public QObject
{
    Q_OBJECT
public:
    /// Creates a session with no clip open.
    explicit CompSession(AppContext& ctx, QObject* parent = nullptr);

    // ---- Clip ----

    /// The clip the page should open now: the first selected clip on a video track, else the
    /// clip under the playhead on the top-most video track that has one; 0 = none.
    [[nodiscard]] quint64 clipForPage() const;
    /// Opens clip @p clipId of the active timeline (0 closes). Selection: the MediaOut node.
    void openClip(quint64 clipId);
    /// Opens the transition stored in clip @p clipId on the Compositing page (its transitionOut
    /// when @p tail, else its transitionIn; spec 128): the graph has MediaIn1 (the outgoing clip)
    /// and MediaIn2 (the incoming clip), and the comp frames are the frames of the transition
    /// window. A transition without a stored graph shows the default one (a Merge whose Blend
    /// runs over the transition); the graph is stored by the first edit.
    void openTransition(quint64 clipId, bool tail);
    /// 0 = a clip's composition is open, 1 = the transitionIn of the open clip, 2 = its
    /// transitionOut.
    [[nodiscard]] int transition() const { return m_transition; }
    /// The open clip (0 = none); with transition() set, the clip that holds the transition.
    [[nodiscard]] quint64 clipId() const { return m_clipId; }
    /// The open clip's current state, or nullptr.
    [[nodiscard]] const ClipData* clip() const;
    /// The graph shown (the stored composition, or the unsaved default).
    [[nodiscard]] const Composition& composition() const { return m_comp; }
    /// True if the clip has a stored composition (false: the default is only shown).
    [[nodiscard]] bool isStored() const { return m_stored; }
    /// Comp frame of the playhead (clip-local, clamped into the clip; 0 without a clip).
    [[nodiscard]] int64_t compFrame() const;
    /// Number of comp frames (the clip's duration; 0 without a clip).
    [[nodiscard]] int64_t compFrameCount() const;
    /// Pixel size of the frame (the timeline resolution).
    [[nodiscard]] QSize frameSize() const;
    /// Moves the playhead to comp frame @p frame (clamped).
    void seekCompFrame(int64_t frame);

    // ---- Editing ----

    /// Applies @p mutate to a copy of the graph; if it returns true and the graph changed,
    /// stores the result as one undo step labelled @p label. Returns true if stored.
    bool edit(const QString& label, const std::function<bool(Composition&)>& mutate);
    /// Starts a gesture (one undo step until endGesture()).
    void beginGesture(const QString& label);
    /// Applies @p mutate live inside the gesture (views update, no step yet).
    bool modifyLive(const std::function<void(Composition&)>& mutate);
    /// Ends the gesture opened by beginGesture().
    void endGesture();
    /// Abandons the gesture opened by beginGesture(): everything it changed is taken back and
    /// no undo step is left.
    void cancelGesture();
    /// Removes the clip's composition ("Reset Composition", one undo step).
    bool resetComposition();

    // ---- Node commands (each one undo step; false when nothing happened) ----

    /// Adds a node of @p type after the current node (connected into its output), or
    /// unconnected at the node editor's centre without a selection. Selects it.
    quint64 addNode(const QString& type);
    /// Adds a node of @p type at @p position (grid units); with @p linkTo non-zero it is
    /// inserted into the link ending in input @p linkPort of @p linkTo. Selects it.
    quint64 addNodeAt(
        const QString& type, QPointF position, quint64 linkTo = 0, const QString& linkPort = {});
    /// Adds one unconnected MediaIn node per media pool item of @p mediaIds (those that
    /// canReadIntoMediaIn()), the first at @p position (grid units), the others below it: the
    /// items dropped on the node editor (spec 42b.30). One undo step; selects them, the last
    /// one current. Returns the new node ids.
    QVector<quint64> addMediaIns(const QStringList& mediaIds, QPointF position);
    /// Makes MediaIn node @p id read media pool item @p mediaId (empty: the clip's own
    /// picture). One undo step; false for other nodes, locked nodes or no change.
    bool setMediaInSource(quint64 id, const QString& mediaId);
    /// True if media pool item @p mediaId can be read by a MediaIn node: a media file with a
    /// picture (video or still), not a timeline, subtitle or audio-only item.
    [[nodiscard]] bool canReadIntoMediaIn(const QString& mediaId) const;
    /// Adds a note at @p position (grid units). Returns its id.
    quint64 addNote(QPointF position, const QString& text = {});
    /// Changes the text of note @p id.
    bool setNoteText(quint64 id, const QString& text);
    /// Connects output 0 of @p fromId to input @p port of @p toId.
    bool connectNodes(quint64 fromId, quint64 toId, const QString& port);
    /// Disconnects input @p port of @p toId.
    bool disconnectInput(quint64 toId, const QString& port);
    /// Moves the selected nodes and notes by @p delta (grid units), then, when exactly one
    /// unconnected node moved and @p insertTo is set, inserts it into that link: one step.
    bool moveSelection(QPointF delta, quint64 insertTo = 0, const QString& insertPort = {});
    /// Deletes the selected nodes (MediaOut stays) and notes.
    bool deleteSelection();
    /// Copies the selected nodes to the node clipboard.
    void copySelection();
    /// Copies, then deletes the selection.
    bool cutSelection();
    /// True if the node clipboard holds nodes.
    [[nodiscard]] static bool canPaste();
    /// Pastes the node clipboard at @p position (grid units; top-left of the pasted group)
    /// and selects the pasted nodes.
    bool paste(QPointF position);
    /// Duplicates the selection next to it.
    bool duplicateSelection();
    /// Renames node @p id.
    bool renameNode(quint64 id, const QString& name);
    /// Toggles pass-through of the selected nodes (all on if any is off).
    bool togglePassThrough();
    /// Sets pass-through (enabled = !passThrough) of node @p id.
    bool setNodeEnabled(quint64 id, bool enabled);
    /// Toggles the lock of the selected nodes.
    bool toggleLock();
    /// Swaps background and foreground of the current node (Merge / Dissolve).
    bool swapInputs();

    /// Sets the tile colour of the selected nodes (an invalid colour restores the default look).
    bool setNodeColor(const QColor& color);
    /// Shows or hides the picture on the tile of the selected nodes.
    bool setNodeThumbnails(bool on);
    /// Replace Tool: node @p id becomes a node of @p type (see compops::replaceType()).
    bool replaceNode(quint64 id, const QString& type);
    /// Paste Settings: the parameters of the copied node (node clipboard) of the same type
    /// go onto each selected node of that type. False when none matches.
    bool pasteSettings();
    /// True if the node clipboard holds a node of the same type as a selected node.
    [[nodiscard]] bool canPasteSettings() const;

    // ---- Groups, macros, instances and underlays (spec 120; each one undo step) ----

    /// Groups the selected nodes (compgroups::makeGroup()) and selects the new Group node.
    /// Returns its id, 0 when nothing could be grouped.
    quint64 groupSelection();
    /// Dissolves the selected groups; their members stay selected. False when none is selected.
    bool ungroupSelection();
    /// Collapses or expands group @p id.
    bool setGroupCollapsed(quint64 id, bool collapsed);
    /// Collapses an expanded group, expands a collapsed one.
    bool toggleGroupCollapsed(quint64 id);
    /// Makes group @p group a macro named @p name with the controls @p picks (compgroups::makeMacro()).
    bool makeMacro(quint64 group, const QString& name, const QVector<compgroups::ControlPick>& picks);
    /// Removes control @p key from macro @p macro (the inner parameter keeps its value).
    bool removeMacroControl(quint64 macro, const QString& key);
    /// Saves group / macro @p group as a macro file and with it a title of the Effects Library
    /// (macrofiles::save()); not an undo step. Returns the path, or an empty string with
    /// @p error set.
    QString saveMacro(quint64 group, const QString& name, QString* error = nullptr);
    /// Puts the saved macro in @p path into the composition at @p position (grid units) and
    /// selects its group. Returns the group's id, 0 on failure.
    quint64 insertMacro(const QString& path, QPointF position);
    /// An instance of node @p original at @p position (compgroups::makeInstance()); selects it.
    quint64 makeInstance(quint64 original, QPointF position);
    /// Cuts instance @p instance loose from its original.
    bool makeIndependent(quint64 instance);
    /// Adds an Underlay: a box behind the nodes it covers, which move with it. @p rect (grid
    /// units) empty = around the selected nodes, else a box at the view centre.
    quint64 addUnderlay(QRectF rect = {});

    // ---- Parameter modifiers (spec 119; each one undo step) ----

    /// Adds a modifier of @p kind to parameter @p key of node @p id (Perturb, Wiggle and XY Path
    /// on both halves of a point). An empty @p key means the active parameter. False when there
    /// is nothing to modify, the node is locked, or an Expression is already there.
    bool addModifier(quint64 id, const QString& key, ModifierKind kind);
    /// The parameter the user touched last (set by the Inspector's rows): node and key.
    [[nodiscard]] QPair<quint64, QString> activeParam() const { return {m_activeNode, m_activeKey}; }
    void setActiveParam(quint64 node, const QString& key)
    {
        m_activeNode = node;
        m_activeKey = key;
    }

    // ---- Selection (UI state) ----

    [[nodiscard]] const QVector<quint64>& selectedNodes() const { return m_selNodes; }
    [[nodiscard]] const QVector<quint64>& selectedNotes() const { return m_selNotes; }
    /// The node the inspector shows (last clicked of the selection; 0 = none).
    [[nodiscard]] quint64 currentNode() const { return m_current; }
    /// Replaces the selection. @p current must be in @p nodes (else the last one is used).
    void setSelection(
        const QVector<quint64>& nodes, const QVector<quint64>& notes = {}, quint64 current = 0);
    /// Selects every node.
    void selectAll();

    // ---- Viewers and view state (UI state, saved with the next edit) ----

    /// Node shown in viewer @p index (0 left, 1 right). The right viewer defaults to MediaOut;
    /// 0 = empty.
    [[nodiscard]] quint64 viewerNode(int index) const;
    /// Shows node @p nodeId in viewer @p index (0 clears).
    void setViewerNode(int index, quint64 nodeId);
    /// Remembers the node editor's view (saved in the composition with the next edit).
    void setViewState(QPointF centre, double zoom);

    /// Grid snapping of moved nodes (node editor option).
    [[nodiscard]] bool snapToGrid() const { return m_snap; }
    void setSnapToGrid(bool on) { m_snap = on; }

    // ---- Polygon / B-Spline point editing (shared by the viewer overlay and the Inspector) ----
    /// The selected point of the current node's shape, -1 = none.
    [[nodiscard]] int pointSelection() const { return m_pointNode == m_current ? m_pointIndex : -1; }
    /// Selects point @p index (-1 = none) of the current node.
    void setPointSelection(int index);
    /// Asks the viewer showing the current node to start drawing a new polygon (click points,
    /// click the first one to close). The Inspector's Draw button calls this.
    void requestDrawPolygon();
    /// The drawing of a polygon ended (closed or cancelled); every viewer stops drawing.
    void endDrawPolygon();

signals:
    /// Another clip was opened (or the open one was closed / removed).
    void clipChanged();
    /// The graph changed (edit, undo, live gesture, another clip).
    void compositionChanged();
    /// The node / note selection or the current node changed.
    void selectionChanged();
    /// The selected track points of a Camera Tracker changed (setTrackSelection()).
    void trackSelectionChanged();
    /// A node was added from the library / toolbar / menu: the editor keeps it in view.
    void nodeAdded(quint64 node);
    /// What a viewer shows changed.
    void viewersChanged();
    /// The selected shape point changed (setPointSelection()).
    void pointSelectionChanged();
    /// Draw a new polygon for node @p node (requestDrawPolygon()).
    void drawPolygonRequested(quint64 node);
    /// Drawing ended (endDrawPolygon()).
    void drawPolygonEnded();

public:
    /// Camera Tracker: the track points selected in the viewer (UI state, not undoable).
    [[nodiscard]] const QSet<int>& trackSelection() const { return m_trackSelection; }
    void setTrackSelection(const QSet<int>& ids)
    {
        if (ids != m_trackSelection) {
            m_trackSelection = ids;
            emit trackSelectionChanged();
        }
    }

private:
    QSet<int> m_trackSelection;
    void reload();
    void open(quint64 clipId, int transition);
    /// The stored graph of the open clip or transition.
    [[nodiscard]] std::optional<Composition> storedComposition() const;
    /// Stores @p comp (std::nullopt resets it) in the open clip or transition.
    bool storeComposition(const std::optional<Composition>& comp, const QString& label);
    /// First timeline frame and length of the transition window (0, 0 without a transition).
    [[nodiscard]] std::pair<int64_t, int64_t> transitionWindow() const;
    void pruneSelection();
    /// Copies the UI view state into @p comp before it is stored.
    void stampViewState(Composition& comp) const;

    AppContext& m_ctx;
    quint64 m_clipId = 0;
    int m_transition = 0;
    Composition m_comp;
    bool m_stored = false;
    bool m_snap = false;
    QVector<quint64> m_selNodes, m_selNotes;
    quint64 m_current = 0;
    quint64 m_pointNode = 0;
    int m_pointIndex = -1;
    quint64 m_activeNode = 0; ///< activeParam()
    QString m_activeKey;
    quint64 m_viewer[2] = {0, 0};
    QPointF m_viewCentre;
    double m_viewZoom = 1.0;
    int m_gestureDepth = 0;
};

} // namespace kk
