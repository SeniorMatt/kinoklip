// SPDX-License-Identifier: GPL-3.0-or-later
// CompViewerOverlay — on-viewer controls of the selected Compositing page node: centre, size
// and angle handles (Transform, Merge foreground), mask shape handles (Rectangle, Ellipse),
// polygon points, and the mouse of a Shadertoy node.
#pragma once

#include "compositing/tracking/camera/CameraData.h"
#include "ui/comp/CompAdapter.h"

#include <QImage>
#include <QPointer>
#include <QSet>
#include <QVariant>
#include "ui/viewer/OfxOverlay.h"

#include <QWidget>

#include <memory>

#include <functional>
#include <optional>

class QPainter;

namespace kk {

class CompSession;
class ViewerSurface;

/// Transparent child of a CompViewer's picture surface (the TransformOverlay / MaskOverlay
/// concepts for composition nodes). It draws the controls of CompSession::currentNode() in
/// frame coordinates mapped through the surface's pictureRect() (Fit / zoom), so they stay on
/// the picture. Which parameters it edits comes from compadapter::viewerControls().
///
/// Each drag is one undo step (a CompSession gesture); an animated parameter gets a key at
/// the comp frame, like an Inspector edit. Esc during a drag cancels it. Locked nodes show the
/// controls without handles.
///
/// Thread-safety: GUI thread only.
class CompViewerOverlay : public QWidget
{
    Q_OBJECT
public:
    /// Which handle a point hits.
    enum class Handle {
        None,
        Centre, ///< drag moves the centre
        Size, ///< corner: uniform size (Transform) / width + height (masks)
        Width, ///< right edge (masks)
        Height, ///< bottom edge (masks)
        Angle, ///< the knob above the top edge
        Pivot, ///< Transform: the pivot the picture turns and scales about
        Point, ///< a polygon / Bezier point (index in pointIndex)
        TanIn, ///< the incoming tangent handle of Bezier point pointIndex
        TanOut, ///< the outgoing tangent handle
        Segment ///< a spot on a Bezier segment (double-click inserts a point there)
    };
    /// Gives the picture Roto Assist snaps to (the viewer's current frame); may return a null
    /// image, then nothing snaps.
    using SnapSource = std::function<QImage()>;
    void setSnapSource(SnapSource source) { m_snapSource = std::move(source); }
    /// Gives the alpha outline (puppet::encodeOutline()) of the picture a Puppet node bends; asked
    /// when its first pin is put.
    using OutlineSource = std::function<QString(quint64 node)>;
    void setOutlineSource(OutlineSource source) { m_outlineSource = std::move(source); }
    /// The Bezier point last pressed (-1 = none); Delete removes it.
    [[nodiscard]] int selectedPoint() const { return m_selPoint; }
    /// Planar Tracker: the selected points of the active layer's shape (spec 375): a press,
    /// Shift / Ctrl for more, or a box dragged around them. They move and are deleted together.
    [[nodiscard]] QSet<int> selectedShapePoints() const;
    /// Polygon / B-Spline nodes: starts drawing a new shape. Each click puts a point (Shift
    /// aligns the side with the previous point to horizontal, vertical or 45 degrees), a click on
    /// the first point or Enter closes the shape (one undo step), Backspace takes the last point
    /// back, Escape cancels. False if the node has no such shape or is locked.
    bool beginDrawing();
    /// True while a shape is being drawn.
    [[nodiscard]] bool isDrawing() const { return m_drawing; }
    /// The points drawn so far (mask-local px, y down).
    [[nodiscard]] QVector<QPointF> drawnPoints() const { return m_drawPoints; }
    /// The Point Follower: point @p index of the current node's path follows the track of node
    /// @p sourceId (a Tracker or Planar Tracker) from the comp frame on, one undo step.
    bool followPoint(int index, quint64 sourceId);

    /// Creates the overlay over @p surface (its widget becomes the parent).
    /// The overlay of viewer @p viewerIndex (0 = left, 1 = right): it draws handles only while
    /// that viewer shows a node (spec 42b.29).
    CompViewerOverlay(CompSession* session, ViewerSurface* surface, int viewerIndex = 0);

    /// True if the selected node has controls (the overlay then takes the mouse).
    [[nodiscard]] bool hasControls() const;
    /// Widget position of handle @p handle (polygon: point @p pointIndex), or nullopt.
    [[nodiscard]] std::optional<QPointF> handlePos(Handle handle, int pointIndex = 0) const;
    /// Handle under @p pos.
    [[nodiscard]] Handle handleAt(QPointF pos, int* pointIndex = nullptr) const;
    /// Re-evaluates visibility and repaints.
    void refresh();

    // ---- Paint node (spec 131) ----
    /// True while a brush stroke is being drawn.
    [[nodiscard]] bool painting() const { return m_painting; }
    /// Where the Clone tool copies from (normalised, y up), set by Alt-click; none until then.
    [[nodiscard]] std::optional<QPointF> cloneSource() const { return m_cloneSource; }
    /// Starts a stroke of the current Paint node at widget position @p pos (pressure 1 = a mouse):
    /// one undo step until paintEnd(). With @p alt the position is only the Clone source.
    bool paintBegin(QPointF pos, double pressure = 1.0, bool alt = false);
    /// Adds a point to the running stroke.
    void paintMove(QPointF pos, double pressure = 1.0);
    /// Adds the last point and ends the stroke.
    void paintEnd(QPointF pos, double pressure = 1.0);

protected:
    bool event(QEvent* event) override;
    void paintEvent(QPaintEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void wheelEvent(QWheelEvent* event) override;
    void mouseDoubleClickEvent(QMouseEvent* event) override;
    void tabletEvent(QTabletEvent* event) override;
    void leaveEvent(QEvent* event) override;
    void contextMenuEvent(QContextMenuEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;
    void keyReleaseEvent(QKeyEvent* event) override;
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    /// The Shadertoy node whose mouse this viewer is, else nullptr.
    [[nodiscard]] const CompNode* shaderNode() const;
    /// The Shadertoy mouse at widget position @p pos; @p press = the button goes down.
    void point(QPointF pos, bool press);
    /// Lets the button go and ends the gesture.
    void stopPointing();
    // ---- OpenFX overlays ----
    /// The OpenFX node whose overlay this viewer shows, else nullptr.
    [[nodiscard]] const CompNode* ofxNode() const;
    /// Its overlay with the node's values at the comp frame.
    [[nodiscard]] OfxOverlay* ofxOverlay(const CompNode& n);
    /// Canonical (plugin) positions, frame pixels with y down → widget.
    [[nodiscard]] QTransform ofxToWidget() const;
    bool ofxPen(int event, QPointF pos);
    bool ofxKey(int event, const QKeyEvent& key);
    void ofxWrite(quint64 node, const QVector<OfxOverlay::Change>& changes);
    std::unique_ptr<OfxOverlay> m_ofx;
    quint64 m_ofxFor = 0; ///< the node m_ofx was made for
    quint64 m_ofxDrag = 0; ///< the node whose overlay holds the pen
    quint64 m_pointNode = 0; ///< the Shadertoy node being dragged on
    /// The Camera Tracker node whose points this viewer shows, else nullptr.
    [[nodiscard]] const CompNode* cameraNode() const;
    /// The points of the shown frame: track id, widget position, error in pixels (< 0: none,
    /// left out by the solve: 1e9).
    struct TrackPoint
    {
        int id = 0;
        QPointF pos;
        double error = -1;
    };
    [[nodiscard]] std::vector<TrackPoint> trackPoints() const;
    mutable QString m_cameraText;
    mutable std::optional<camtrack::CameraData> m_cameraData;
    std::optional<QPointF> m_boxStart;
    QPointF m_boxEnd;
    /// Values of the current node's controls at the comp frame.
    struct State
    {
        compadapter::ViewerControlKeys keys;
        QPointF centre {0.5, 0.5}; ///< normalised
        QPointF boxCentre {0.5, 0.5}; ///< normalised: where the box and its handles are drawn
        QPointF pivot {0.5, 0.5}; ///< normalised: where the Pivot handle is drawn
        bool hasPivot = false; ///< the node has a Pivot handle (Transform)
        double size = 1.0;
        double width = 0.5, height = 0.5; ///< normalised
        double angleDeg = 0.0;
        QVector<QPointF>
            points; ///< Polygon: CompNode::path points (timeline px around the centre, y down)
        QVector<double> weights; ///< B-spline mask: the weight of each point
        QVector<QPointF> shapePoints; ///< Planar Tracker: the active layer's points, normalised
        QVector<QPolygonF> shapes; ///< Planar Tracker: every layer's spline, normalised
        int activeShape = 0;
        bool planarNode = false; ///< a Planar Tracker (not a Corner Positioner)
        int grid = 0; ///< Planar Tracker: grid lines to draw over the surface
        QVector<int> pinSlots; ///< Puppet: the slot of each point
        QVector<double> pinAngles; ///< Puppet: the angle of each point, degrees
        MaskPath bez; ///< Bezier mask / Text path: the points with tangents (local px)
        bool showBez = false; ///< the Bezier path is drawn and edited
        bool bezClosed = false;
        bool roto = false; ///< Roto Assist is on
        int patterns = 1; ///< Tracker: patterns in use; points then holds all their positions
        int activePattern = 1; ///< Tracker: the one the box and the Centre handle belong to
        bool locked = false;
    };
    [[nodiscard]] std::optional<State> state() const;
    [[nodiscard]] QPointF toWidget(QPointF normalised) const;
    [[nodiscard]] QPointF toNormalised(QPointF widget) const;
    /// Half extents of the drawn box in widget pixels (before rotation).
    [[nodiscard]] QSizeF halfExtents(const State& s) const;
    /// Widget position of polygon point @p p (timeline px around the centre).
    [[nodiscard]] QPointF pointToWidget(const State& s, QPointF p) const;
    /// Widget pixels per timeline pixel.
    [[nodiscard]] double pixelScale() const;
    void applyDrag(QPointF pos);
    /// Widget position of the tangent handle of point @p index (out = true: outgoing).
    [[nodiscard]] QPointF tangentToWidget(const State& s, int index, bool out) const;
    /// Nearest spot of the Bezier curve to @p pos within the pick radius: segment index and
    /// parameter, or -1.
    [[nodiscard]] int segmentAt(const State& s, QPointF pos, double* t) const;
    /// Edits the current node's path at the comp frame as one gesture.
    void editPath(const QString& label, const std::function<void(CompNode&, int64_t)>& edit);

    /// Mask-local position (the shape's own px, y down) of widget position @p widget.
    [[nodiscard]] std::optional<QPointF> toLocal(const State& s, QPointF widget) const;
    /// Nearest side of the straight-sided shape (Polygon / B-Spline cage) to @p pos within the
    /// pick radius: its index (the side after that point) and the fraction along it, or -1.
    [[nodiscard]] int sideAt(const State& s, QPointF pos, double* t) const;
    void setSelectedPoint(int index);
    /// Planar Tracker: the side of the active shape's outline under @p pos (the side after that
    /// point), or -1.
    [[nodiscard]] int shapeSideAt(const State& s, QPointF pos) const;
    void setShapeSelection(const State& s, const QSet<int>& points);
    /// Puts a point into the active shape at @p pos, after point @p side (a running gesture);
    /// returns its index or -1.
    int insertShapePoint(int side, QPointF pos);
    /// Removes the selected shape points (one undo step); a shape keeps three.
    void deleteShapePoints();
    /// Puppet: the position of the selected pin in State::points, or -1.
    [[nodiscard]] int selectedPinAt(const State& s) const;
    void paintPuppet(QPainter& p, const State& s);
    /// The shape being drawn, with its points.
    void paintDrawn(QPainter& p, const State& s);
    /// Puppet: a press beside the pins adds one (and starts dragging it).
    bool addPinAt(QPointF pos);
    void drawClick(QPointF pos, bool shift);
    void finishDrawing();
    void stopDrawing();

    QPointer<CompSession> m_session;
    ViewerSurface* m_surface;
    int m_viewerIndex = 0;
    Handle m_drag = Handle::None;
    int m_dragPoint = -1;
    QPointF m_pressPos;
    std::optional<State> m_pressState;
    int m_selPoint = -1;
    QSet<int> m_shapeSel; ///< selectedShapePoints(), for the shape below
    quint64 m_shapeSelNode = 0;
    int m_shapeSelLayer = 0, m_shapeSelCount = 0;
    std::optional<QPointF> m_shapeBox; ///< a box being dragged around shape points
    QPointF m_shapeBoxEnd;
    bool m_shiftDown = false; ///< Shift was held at the latest mouse event of a drag
    bool m_drawing = false;
    quint64 m_drawNode = 0; ///< the node being drawn
    QVector<QPointF> m_drawPoints;
    bool m_altDown = false; ///< Alt was held at the latest mouse event of a drag
    void paintAppend(QPointF pos, double pressure);
    bool m_painting = false;
    std::optional<QPointF> m_cloneSource; ///< Alt-click: where Clone copies from
    bool m_cloneArmed = false; ///< the next stroke's first point decides the Clone offset
    QPointF m_hover; ///< the pointer, for the brush circle
    bool m_hovering = false;
    SnapSource m_snapSource;
    QImage m_snapImage; ///< the picture for Roto Assist while a point is dragged
    OutlineSource m_outlineSource;
};

} // namespace kk
