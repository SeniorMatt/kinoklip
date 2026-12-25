// SPDX-License-Identifier: GPL-3.0-or-later
// CompViewerOverlay implementation: frame <-> widget mapping, handle hit tests, drags as
// CompSession gestures (one undo step each).
#include "ui/comp/CompViewerOverlay.h"

#include "core/ShadertoyShader.h"

#include "compositing/tracking/camera/CameraExport.h"

#include "compositing/RotoAssist.h"
#include "compositing/tracking/PlanarLayers.h"
#include "compositing/tracking/TrackFollow.h"
#include "compositing/tracking/TrackLink.h"
#include "core/CompOps.h"
#include "core/Mask.h"
#include "core/NodeRegistry.h"
#include "core/PaintStrokes.h"
#include "render/CompMath.h"
#include "render/CompPuppet.h"
#include "ui/common/SchemeColors.h"
#include "ui/comp/CompSession.h"
#include "ui/viewer/ViewerSurface.h"

#include <QApplication>
#include <QContextMenuEvent>
#include <QGuiApplication>
#include <QKeyEvent>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPolygonF>
#include <QTabletEvent>
#include <QTransform>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>
#include <iterator>
#include <numbers>

namespace kk {

namespace {

constexpr double kHandleHitPx = 8.0; ///< pick radius of a handle
constexpr double kHandleSizePx = 7.0; ///< drawn handle square
constexpr double kKnobDistancePx = 24.0; ///< rotation knob above the top edge

/// Screen rotation of a parameter angle (degrees counter-clockwise; screen y points down).
QTransform rotation(double angleDeg)
{
    QTransform t;
    t.rotate(-angleDeg);
    return t;
}

double length(QPointF p)
{
    return std::hypot(p.x(), p.y());
}

bool transformLike(compadapter::ViewerControl kind)
{
    return kind == compadapter::ViewerControl::Transform
        || kind == compadapter::ViewerControl::TextPath;
}

/// Point on the cubic of segment @p i (i -> i + 1) of @p path at @p t.
QPointF segmentPoint(const MaskPath& path, qsizetype i, double t)
{
    const MaskPoint& a = path[i];
    const MaskPoint& b = path[(i + 1) % path.size()];
    return maskdetail::cubic(a.pos(), QPointF(a.x + a.outX, a.y + a.outY),
        QPointF(b.x + b.inX, b.y + b.inY), b.pos(), t);
}

/// Catmull-Rom tangents for point @p i (the neighbours decide; the ends of an open path look at
/// their one neighbour).
void autoSmooth(MaskPath& path, qsizetype i, bool closed)
{
    const qsizetype n = path.size();
    if (n < 2)
        return;
    const bool hasPrev = closed || i > 0, hasNext = closed || i + 1 < n;
    const QPointF prev = hasPrev ? path[(i + n - 1) % n].pos() : path[i].pos();
    const QPointF next = hasNext ? path[(i + 1) % n].pos() : path[i].pos();
    const QPointF d = (hasPrev && hasNext) ? (next - prev) / 6.0
        : hasNext                          ? (next - path[i].pos()) / 3.0
                                           : (path[i].pos() - prev) / 3.0;
    path[i].outX = d.x();
    path[i].outY = d.y();
    path[i].inX = -d.x();
    path[i].inY = -d.y();
    path[i].smooth = true;
}

/// A corner dragged on a tracked surface corrects the drift: the difference from the track goes
/// into the correction keys (zero at the frame the track started from), the track stays.
void correctSurface(CompNode& n, int64_t frame, QMap<QString, double>& scalars)
{
    if (!n.params.values.value(nodekeys::planarCorner(0, false)).isAnimated())
        return;
    const int64_t anchor = int64_t(std::llround(n.params.value(nodekeys::RefFrame, 0, 0.0)));
    for (int i = 0; i < nodekeys::kPlanarCorners; ++i) {
        for (const bool y : {false, true}) {
            const QString key = nodekeys::planarCorner(i, y);
            const auto it = scalars.constFind(key);
            if (it == scalars.constEnd())
                continue;
            AnimatedValue& adjust = n.params.animated(nodekeys::planarAdjust(i, y), 0);
            if (!adjust.isAnimated())
                adjust.setKey(anchor, 0, Interp::Linear);
            adjust.setKey(frame, *it - n.params.value(key, frame, 0.5), Interp::Linear);
            scalars.remove(key);
        }
    }
}

/// Moves point @p index of the active layer's shape to @p to as seen on @p frame.
void moveShapePoint(CompNode& n, int64_t frame, int index, QPointF to, QSizeF size)
{
    tracking::PlanarLayers layers = tracking::decodeLayers(
        n.params.staticValue(nodekeys::PlanarLayerList, QString()).toString());
    const int active = int(std::lround(n.params.value(nodekeys::PlanarActiveLayer, 0, 0)));
    if (active < 0 || active >= layers.size() || size.isEmpty() || index < 0
        || index >= layers[active].points.size())
        return;
    bool invertible = false;
    const QTransform back
        = tracking::layerMotion(layers[active], frame, size).inverted(&invertible);
    if (!invertible)
        return;
    const QPointF px
        = back.map(QPointF(to.x() * size.width(), (1 - to.y()) * size.height()));
    layers[active].points[index] = QPointF(px.x() / size.width(), 1 - px.y() / size.height());
    n.params.setStatic(nodekeys::PlanarLayerList, tracking::encodeLayers(layers));
}

/// Puts a point into the active layer's shape after point @p side, where @p at is on @p frame.
/// It is stored on the shape's own frame, so the track already made moves it like the others.
int addShapePoint(CompNode& n, int64_t frame, int side, QPointF at, QSizeF size)
{
    tracking::PlanarLayers layers = tracking::decodeLayers(
        n.params.staticValue(nodekeys::PlanarLayerList, QString()).toString());
    const int active = std::clamp(
        int(std::lround(n.params.value(nodekeys::PlanarActiveLayer, 0, 0))), 0,
        std::max(0, int(layers.size()) - 1));
    if (layers.isEmpty() || size.isEmpty() || side < 0 || side >= layers[active].points.size())
        return -1;
    bool invertible = false;
    const QTransform back
        = tracking::layerMotion(layers[active], frame, size).inverted(&invertible);
    if (!invertible)
        return -1;
    const QPointF px
        = back.map(QPointF(at.x() * size.width(), (1 - at.y()) * size.height()));
    layers[active].points.insert(
        side + 1, QPointF(px.x() / size.width(), 1 - px.y() / size.height()));
    n.params.setStatic(nodekeys::PlanarLayerList, tracking::encodeLayers(layers));
    return side + 1;
}

/// Removes @p gone from the active layer's shape, unless fewer than three points would stay.
bool removeShapePoints(CompNode& n, const QSet<int>& gone)
{
    tracking::PlanarLayers layers = tracking::decodeLayers(
        n.params.staticValue(nodekeys::PlanarLayerList, QString()).toString());
    const int active = std::clamp(
        int(std::lround(n.params.value(nodekeys::PlanarActiveLayer, 0, 0))), 0,
        std::max(0, int(layers.size()) - 1));
    if (layers.isEmpty() || layers[active].points.size() - gone.size() < 3)
        return false;
    for (int i = int(layers[active].points.size()) - 1; i >= 0; --i) {
        if (gone.contains(i))
            layers[active].points.removeAt(i);
    }
    n.params.setStatic(nodekeys::PlanarLayerList, tracking::encodeLayers(layers));
    return true;
}

} // namespace

QSet<int> CompViewerOverlay::selectedShapePoints() const
{
    const std::optional<State> s = state();
    // Another node, another layer or another number of points (undo): nothing is selected.
    if (!s || !s->planarNode || m_shapeSelNode != m_session->currentNode()
        || m_shapeSelLayer != s->activeShape || m_shapeSelCount != s->shapePoints.size())
        return {};
    return m_shapeSel;
}

void CompViewerOverlay::setShapeSelection(const State& s, const QSet<int>& points)
{
    m_shapeSel = points;
    m_shapeSelNode = m_session ? m_session->currentNode() : 0;
    m_shapeSelLayer = s.activeShape;
    m_shapeSelCount = int(s.shapePoints.size());
    update();
}

int CompViewerOverlay::shapeSideAt(const State& s, QPointF pos) const
{
    const qsizetype points = s.shapePoints.size();
    if (s.activeShape >= s.shapes.size() || points < 3)
        return -1;
    // The drawn outline has the same number of straight pieces for every side.
    const QPolygonF& outline = s.shapes[s.activeShape];
    const qsizetype per = outline.size() / points;
    int best = -1;
    double bestDist = 6.0;
    for (qsizetype i = 0; per > 0 && i < outline.size(); ++i) {
        const QPointF a = toWidget(outline[i]);
        const QPointF ab = toWidget(outline[(i + 1) % outline.size()]) - a;
        const double len2 = ab.x() * ab.x() + ab.y() * ab.y();
        const double u = len2 > 1e-9
            ? std::clamp(((pos.x() - a.x()) * ab.x() + (pos.y() - a.y()) * ab.y()) / len2, 0.0, 1.0)
            : 0.0;
        const double d = length(a + ab * u - pos);
        if (d < bestDist) {
            bestDist = d;
            best = int(i / per);
        }
    }
    return best;
}

int CompViewerOverlay::insertShapePoint(int side, QPointF pos)
{
    const quint64 id = m_session->currentNode();
    const int64_t frame = m_session->compFrame();
    const QSizeF size = m_session->frameSize();
    const QPointF at = toNormalised(pos);
    int added = -1;
    m_session->modifyLive([&](Composition& comp) {
        CompNode* n = comp.node(id);
        if (n && !n->locked)
            added = addShapePoint(*n, frame, side, at, size);
    });
    return added;
}

void CompViewerOverlay::deleteShapePoints()
{
    const QSet<int> gone = selectedShapePoints();
    const std::optional<State> s = state();
    if (gone.isEmpty() || !s || s->locked || s->shapePoints.size() - gone.size() < 3)
        return;
    const quint64 id = m_session->currentNode();
    m_session->edit(gone.size() > 1 ? tr("Delete Points") : tr("Delete Point"),
        [id, gone](Composition& c) {
            CompNode* n = c.node(id);
            return n && !n->locked && removeShapePoints(*n, gone);
        });
    m_shapeSel.clear();
    setSelectedPoint(-1);
    update();
}

CompViewerOverlay::CompViewerOverlay(CompSession* session, ViewerSurface* surface, int viewerIndex)
    : QWidget(surface->widget())
    , m_session(session)
    , m_surface(surface)
    , m_viewerIndex(viewerIndex)
{
    setObjectName(QStringLiteral("CompViewerOverlay"));
    setAttribute(Qt::WA_NoSystemBackground);
    setFocusPolicy(Qt::ClickFocus);
    setGeometry(surface->widget()->rect());
    surface->widget()->installEventFilter(this);
    connect(session, &CompSession::selectionChanged, this, &CompViewerOverlay::refresh);
    connect(session, &CompSession::compositionChanged, this, &CompViewerOverlay::refresh);
    connect(session, &CompSession::viewersChanged, this, &CompViewerOverlay::refresh);
    connect(session, &CompSession::trackSelectionChanged, this, qOverload<>(&QWidget::update));
    connect(session, &CompSession::pointSelectionChanged, this, [this] {
        m_selPoint = m_session ? m_session->pointSelection() : -1;
        update();
    });
    connect(session, &CompSession::drawPolygonRequested, this, [this](quint64 node) {
        // The controls of the current node show in every viewer that shows any node (the viewer
        // is often the Media Out, not the Polygon), so the node is the current one, not the
        // viewer's.
        if (m_session && m_session->currentNode() == node)
            beginDrawing();
    });
    connect(session, &CompSession::drawPolygonEnded, this, [this] {
        if (m_drawing)
            stopDrawing();
    });
    refresh();
    show();
}

bool CompViewerOverlay::eventFilter(QObject* watched, QEvent* event)
{
    if (watched == m_surface->widget() && event->type() == QEvent::Resize)
        setGeometry(m_surface->widget()->rect());
    return QWidget::eventFilter(watched, event);
}

std::optional<CompViewerOverlay::State> CompViewerOverlay::state() const
{
    // A viewer showing no node ("No Node") has nothing to control.
    if (!m_session || !m_session->composition().node(m_session->viewerNode(m_viewerIndex)))
        return std::nullopt;
    const CompNode* n = m_session->composition().node(m_session->currentNode());
    if (!n)
        return std::nullopt;
    State s;
    s.keys = compadapter::viewerControls(n->type);
    if (s.keys.kind == compadapter::ViewerControl::None)
        return std::nullopt;
    const int64_t f = m_session->compFrame();
    auto value = [&](const QString& key, double fallback) {
        return key.isEmpty() ? fallback : n->params.value(key, f, fallback);
    };
    const bool tracker = s.keys.kind == compadapter::ViewerControl::Tracker;
    if (tracker) {
        // Several patterns in one Tracker: the box and the centre handle are the active one's.
        s.patterns = std::clamp(int(int(std::lround(n->params.value(nodekeys::Patterns, 0, 1)))), 1,
            nodekeys::kMaxPatterns);
        s.activePattern = std::clamp(
            int(int(std::lround(n->params.value(nodekeys::ActivePattern, 0, 1)))), 1, s.patterns);
        s.keys.centerX = nodekeys::patternKey(s.activePattern, false);
        s.keys.centerY = nodekeys::patternKey(s.activePattern, true);
        for (int i = 1; i <= s.patterns; ++i) {
            s.points.append(QPointF(value(nodekeys::patternKey(i, false), 0.5),
                value(nodekeys::patternKey(i, true), 0.5)));
        }
    }
    s.centre = QPointF(value(s.keys.centerX, 0.5), value(s.keys.centerY, 0.5));
    s.size = value(s.keys.size, tracker ? 48.0 : 1.0); // Tracker: pattern box, timeline px
    s.width = value(s.keys.width, tracker ? 160.0 : 0.5); // Tracker: search box, timeline px
    s.height = value(s.keys.height, 0.5);
    s.angleDeg = value(s.keys.angle, 0.0);
    if (s.keys.kind == compadapter::ViewerControl::Polygon) {
        for (const MaskPoint& pt : n->path.at(double(f))) {
            s.points.append(QPointF(pt.x, pt.y));
            s.weights.append(pt.weight);
        }
    }
    if (s.keys.kind == compadapter::ViewerControl::Planar) {
        QPointF sum;
        // Corner Positioner: the frame's own corners unless set (Planar Tracker: its region).
        const bool pin = n->type == nodetypes::CornerPositioner;
        static constexpr double kPinX[4] = {0, 1, 1, 0}, kPinY[4] = {1, 1, 0, 0};
        for (int i = 0; i < nodekeys::kPlanarCorners; ++i) {
            s.points.append(QPointF(
                tracking::surfaceCorner(n->params, i, false, f, pin ? kPinX[i] : 0.5),
                tracking::surfaceCorner(n->params, i, true, f, pin ? kPinY[i] : 0.5)));
            sum += s.points.last();
        }
        s.centre = sum / double(nodekeys::kPlanarCorners);
        s.planarNode = !pin;
        if (!pin) {
            if (n->params.staticValue(nodekeys::PlanarShowGrid, false).toBool())
                s.grid = std::clamp(
                    int(std::lround(n->params.value(nodekeys::PlanarGridSize, 0, 8))), 2, 40);
            const tracking::PlanarLayers layers = tracking::decodeLayers(
                n->params.staticValue(nodekeys::PlanarLayerList, QString()).toString());
            const QSizeF frame = m_session->frameSize();
            s.activeShape = std::clamp(
                int(std::lround(n->params.value(nodekeys::PlanarActiveLayer, 0, 0))), 0,
                std::max(0, int(layers.size()) - 1));
            const auto norm = [&](QPointF px) {
                return QPointF(px.x() / frame.width(), 1.0 - px.y() / frame.height());
            };
            for (int i = 0; i < layers.size() && !frame.isEmpty(); ++i) {
                QPolygonF shape;
                for (const QPointF& pt : tracking::layerShape(layers[i], f, frame))
                    shape << norm(pt);
                s.shapes.append(shape);
                if (i == s.activeShape) {
                    const QTransform motion = tracking::layerMotion(layers[i], f, frame);
                    for (const QPointF& pt : layers[i].points) {
                        s.shapePoints.append(norm(motion.map(
                            QPointF(pt.x() * frame.width(), (1 - pt.y()) * frame.height()))));
                    }
                }
            }
        }
    }
    if (s.keys.kind == compadapter::ViewerControl::Points) {
        // Stored from the top left; the overlay's normalised space has y up.
        for (const auto& [x, y] : std::as_const(s.keys.points))
            s.points.append(QPointF(value(x, 0.5), 1.0 - value(y, 0.5)));
    }
    if (s.keys.kind == compadapter::ViewerControl::Puppet) {
        for (int i = 0; i < nodekeys::kPuppetPins; ++i) {
            if (!n->params.staticValue(nodekeys::puppetPin(i, "On"), false).toBool())
                continue;
            s.pinSlots.append(i);
            s.points.append(QPointF(value(nodekeys::puppetPin(i, "X"), 0.5),
                value(nodekeys::puppetPin(i, "Y"), 0.5)));
            s.pinAngles.append(value(nodekeys::puppetPin(i, "Angle"), 0.0));
        }
    }
    if (s.keys.kind == compadapter::ViewerControl::Grid) {
        // width / height hold the grid's columns and rows; points the current position of every
        // grid point (row by row, row 0 at the top), normalised, y up.
        const QSize frame = m_session->frameSize();
        const int cols = std::clamp(int(value(nodekeys::Columns, 4)), 2, nodekeys::kGridMaxSide);
        const int rows = std::clamp(int(value(nodekeys::Rows, 4)), 2, nodekeys::kGridMaxSide);
        s.width = cols;
        s.height = rows;
        for (int r = 0; r < rows; ++r) {
            for (int c = 0; c < cols; ++c) {
                const double dx = value(nodekeys::gridKey(r, c, 0), 0.0);
                const double dy = value(nodekeys::gridKey(r, c, 1), 0.0);
                s.points.append(QPointF(double(c) / (cols - 1) + dx / std::max(frame.width(), 1),
                    1.0 - double(r) / (rows - 1) - dy / std::max(frame.height(), 1)));
            }
        }
    }
    const bool bezierNode = s.keys.kind == compadapter::ViewerControl::Bezier;
    const bool textPath = s.keys.kind == compadapter::ViewerControl::TextPath
        && n->params.staticValue(nodekeys::LayoutType, textlayouts::Point).toString()
            == textlayouts::Path;
    if (bezierNode || textPath) {
        s.bez = n->path.at(double(f));
        s.showBez = true;
        s.bezClosed = bezierNode;
        s.roto = n->params.staticValue(nodekeys::RotoAssist, false).toBool();
    }
    s.boxCentre = s.centre;
    if (s.keys.kind == compadapter::ViewerControl::Transform && !s.keys.pivotX.isEmpty()) {
        // The picture turns and scales about the pivot, so the box (the picture's frame) is where
        // the node's own matrix puts the frame centre, and the Pivot handle is where it puts the
        // pivot (Transform: the pivot moves by Center's offset; Merge: the pivot lands on Center).
        const QSizeF frame = m_session->frameSize();
        if (frame.width() > 0 && frame.height() > 0) {
            const bool merge = n->type == nodetypes::Merge;
            const QTransform m = merge
                ? render::compmath::mergeForegroundMatrix(n->params, f, frame)
                : render::compmath::transformMatrix(n->params, f, frame);
            const auto norm = [&](QPointF px) {
                return QPointF(px.x() / frame.width(), 1.0 - px.y() / frame.height());
            };
            s.boxCentre = norm(m.map(QPointF(frame.width() / 2, frame.height() / 2)));
            const QPointF pv(value(s.keys.pivotX, 0.5), value(s.keys.pivotY, 0.5));
            s.pivot = merge ? s.centre : pv + s.centre - QPointF(0.5, 0.5);
            s.hasPivot = !merge;
        }
    }
    s.locked = n->locked;
    return s;
}

const CompNode* CompViewerOverlay::ofxNode() const
{
    if (!m_session || !m_session->composition().node(m_session->viewerNode(m_viewerIndex)))
        return nullptr;
    const CompNode* n = m_session->composition().node(m_session->currentNode());
    return n && compadapter::viewerControls(n->type).kind == compadapter::ViewerControl::Ofx ? n
                                                                                            : nullptr;
}

OfxOverlay* CompViewerOverlay::ofxOverlay(const CompNode& n)
{
    const NodeDescriptor* d = NodeRegistry::instance().find(n.type);
    if (!d)
        return nullptr;
    if (!m_ofx || m_ofxFor != n.id || m_ofx->type() != d->effectId) {
        m_ofx = OfxOverlay::create(d->effectId);
        m_ofxFor = n.id;
    }
    if (m_ofx)
        m_ofx->setState(n.params, double(m_session->compFrame()), QSizeF(m_session->frameSize()));
    return m_ofx.get();
}

QTransform CompViewerOverlay::ofxToWidget() const
{
    const QRectF p = m_surface->pictureRect();
    return QTransform::fromScale(pixelScale(), pixelScale())
        * QTransform::fromTranslate(p.left(), p.top());
}

void CompViewerOverlay::ofxWrite(quint64 node, const QVector<OfxOverlay::Change>& changes)
{
    const int64_t frame = m_session->compFrame();
    m_session->modifyLive([&](Composition& comp) {
        CompNode* n = comp.node(node);
        if (!n || n->locked)
            return false;
        for (const OfxOverlay::Change& c : changes) {
            if (!c.isNumber)
                n->params.setStatic(c.key, c.value);
            else if (AnimatedValue& value = n->params.animated(c.key, c.number); value.isAnimated())
                value.setKey(frame, c.number);
            else
                n->params.setBase(c.key, c.number);
        }
        return true;
    });
}

bool CompViewerOverlay::ofxPen(int event, QPointF pos)
{
    const CompNode* n = ofxNode();
    OfxOverlay* o = n && !n->locked ? ofxOverlay(*n) : nullptr;
    if (!o)
        return false;
    const quint64 id = n->id;
    QVector<OfxOverlay::Change> changes;
    bool redraw = false;
    const bool taken = o->send(static_cast<ofx::OverlayEvent>(event),
        ofxToWidget().inverted().map(pos), 1.0 / std::max(1e-6, pixelScale()), &changes, &redraw);
    if (m_ofxDrag && !changes.isEmpty())
        ofxWrite(id, changes);
    if (redraw || !changes.isEmpty())
        update();
    return taken;
}

bool CompViewerOverlay::ofxKey(int event, const QKeyEvent& key)
{
    const CompNode* n = ofxNode();
    OfxOverlay* o = n && !n->locked ? ofxOverlay(*n) : nullptr;
    if (!o)
        return false;
    const quint64 id = n->id;
    QVector<OfxOverlay::Change> changes;
    bool redraw = false;
    const bool taken
        = o->sendKey(static_cast<ofx::OverlayEvent>(event), key, &changes, &redraw);
    if (!changes.isEmpty() && !m_ofxDrag) {
        m_session->beginGesture(tr("Move Effect Control"));
        ofxWrite(id, changes);
        m_session->endGesture();
    }
    if (redraw || !changes.isEmpty())
        update();
    return taken;
}

void CompViewerOverlay::keyReleaseEvent(QKeyEvent* event)
{
    if (!ofxKey(int(ofx::OverlayEvent::KeyUp), *event))
        QWidget::keyReleaseEvent(event);
}

bool CompViewerOverlay::hasControls() const
{
    return cameraNode() || shaderNode() || state().has_value();
}

const CompNode* CompViewerOverlay::shaderNode() const
{
    if (!m_session || !m_session->composition().node(m_session->viewerNode(m_viewerIndex)))
        return nullptr;
    const CompNode* n = m_session->composition().node(m_session->currentNode());
    return n && !n->locked && n->type == QLatin1String("fx:shadertoy") ? n : nullptr;
}

void CompViewerOverlay::point(QPointF pos, bool press)
{
    const QPointF at = toNormalised(pos) * 100.0;
    const int64_t frame = m_session->compFrame();
    m_session->modifyLive([&](Composition& comp) {
        CompNode* n = comp.node(m_pointNode);
        if (!n)
            return;
        if (press)
            shadertoy::pointerDown(n->params, frame, at.x(), at.y());
        else
            shadertoy::pointerMove(n->params, frame, at.x(), at.y());
    });
}

void CompViewerOverlay::stopPointing()
{
    m_session->modifyLive([&](Composition& comp) {
        if (CompNode* n = comp.node(m_pointNode))
            shadertoy::pointerUp(n->params);
    });
    m_pointNode = 0;
    m_session->endGesture();
}

const CompNode* CompViewerOverlay::cameraNode() const
{
    if (!m_session)
        return nullptr;
    const CompNode* n = m_session->composition().node(m_session->currentNode());
    const bool shown = m_session->composition().node(m_session->viewerNode(m_viewerIndex));
    return n && n->type == nodetypes::CameraTracker && shown ? n : nullptr;
}

std::vector<CompViewerOverlay::TrackPoint> CompViewerOverlay::trackPoints() const
{
    std::vector<TrackPoint> out;
    const CompNode* n = cameraNode();
    if (!n)
        return out;
    const QString text = n->params.staticValue(nodekeys::CamData).toString();
    if (text != m_cameraText) {
        m_cameraText = text;
        m_cameraData = camtrack::CameraData::decode(text);
    }
    if (!m_cameraData)
        return out;
    const camtrack::CameraData& d = *m_cameraData;
    const int64_t frame = m_session->compFrame() - camtrack::dataOffset(*n);
    QHash<int, double> errors;
    for (const camtrack::SolvedPoint& p : d.solve.points)
        errors.insert(p.trackId, p.error);
    const QSet<int> rejected(d.solve.rejected.begin(), d.solve.rejected.end());
    for (const camtrack::Track& t : d.tracks.tracks) {
        if (frame < t.first || frame >= t.end())
            continue;
        const size_t at = size_t(frame - t.first) * 2;
        out.push_back({t.id,
            toWidget({t.xy[at] / d.tracks.width, 1.0 - t.xy[at + 1] / d.tracks.height}),
            rejected.contains(t.id) ? 1e9 : errors.value(t.id, -1)});
    }
    return out;
}

bool CompViewerOverlay::event(QEvent* event)
{
    // Delete removes the selected track points, not the node.
    if (event->type() == QEvent::ShortcutOverride && cameraNode()
        && !m_session->trackSelection().isEmpty()) {
        const int key = static_cast<QKeyEvent*>(event)->key();
        if (key == Qt::Key_Delete || key == Qt::Key_Backspace) {
            event->accept();
            return true;
        }
    }
    // And the selected points of a Planar Tracker shape.
    if (event->type() == QEvent::ShortcutOverride && !selectedShapePoints().isEmpty()) {
        const int key = static_cast<QKeyEvent*>(event)->key();
        if (key == Qt::Key_Delete || key == Qt::Key_Backspace) {
            event->accept();
            return true;
        }
    }
    return QWidget::event(event);
}

void CompViewerOverlay::refresh()
{
    if (m_drawing && (!m_session || m_session->currentNode() != m_drawNode))
        stopDrawing();
    const bool on = hasControls();
    setAttribute(Qt::WA_TransparentForMouseEvents, !on);
    const std::optional<State> st = state();
    setMouseTracking(m_drawing || (st && st->keys.kind == compadapter::ViewerControl::Paint)
        || (st && st->keys.kind == compadapter::ViewerControl::Ofx));
    update();
}

// Node centres are normalised with y from bottom to top (NodeRegistry); widgets are y down.
QPointF CompViewerOverlay::toWidget(QPointF n) const
{
    const QRectF p = m_surface->pictureRect();
    return QPointF(p.left() + n.x() * p.width(), p.top() + (1.0 - n.y()) * p.height());
}

QPointF CompViewerOverlay::toNormalised(QPointF w) const
{
    const QRectF p = m_surface->pictureRect();
    if (p.isEmpty())
        return {};
    return QPointF((w.x() - p.left()) / p.width(), 1.0 - (w.y() - p.top()) / p.height());
}

double CompViewerOverlay::pixelScale() const
{
    const QSize frame = m_session ? m_session->frameSize() : QSize();
    return frame.width() > 0 ? m_surface->pictureRect().width() / double(frame.width()) : 1.0;
}

QPointF CompViewerOverlay::pointToWidget(const State& s, QPointF p) const
{
    return toWidget(s.centre) + rotation(s.angleDeg).map(p * (s.size * pixelScale()));
}

QPointF CompViewerOverlay::tangentToWidget(const State& s, int index, bool out) const
{
    const MaskPoint& pt = s.bez[index];
    return pointToWidget(
        s, out ? QPointF(pt.x + pt.outX, pt.y + pt.outY) : QPointF(pt.x + pt.inX, pt.y + pt.inY));
}

std::optional<QPointF> CompViewerOverlay::toLocal(const State& s, QPointF widget) const
{
    const double k = s.size * pixelScale();
    if (k <= 0)
        return std::nullopt;
    return rotation(s.angleDeg).inverted().map(widget - toWidget(s.centre)) / k;
}

int CompViewerOverlay::sideAt(const State& s, QPointF pos, double* t) const
{
    const qsizetype n = s.points.size();
    int best = -1;
    double bestDist = 6.0;
    for (qsizetype i = 0; n > 2 && i < n; ++i) {
        const QPointF a = pointToWidget(s, s.points[i]);
        const QPointF b = pointToWidget(s, s.points[(i + 1) % n]);
        const QPointF ab = b - a;
        const double len2 = ab.x() * ab.x() + ab.y() * ab.y();
        const double u = len2 > 1e-9
            ? std::clamp(((pos.x() - a.x()) * ab.x() + (pos.y() - a.y()) * ab.y()) / len2, 0.0, 1.0)
            : 0.0;
        const double d = length(a + ab * u - pos);
        if (d < bestDist) {
            bestDist = d;
            best = int(i);
            if (t)
                *t = u;
        }
    }
    return best;
}

void CompViewerOverlay::setSelectedPoint(int index)
{
    m_selPoint = index;
    if (m_session)
        m_session->setPointSelection(index);
}

int CompViewerOverlay::segmentAt(const State& s, QPointF pos, double* t) const
{
    const qsizetype n = s.bez.size();
    const qsizetype segs = s.bezClosed ? n : n - 1;
    int bestSeg = -1;
    double bestDist = 6.0;
    for (qsizetype i = 0; i < segs; ++i) {
        for (int k = 0; k <= 32; ++k) {
            const double u = k / 32.0;
            const double d = length(pointToWidget(s, segmentPoint(s.bez, i, u)) - pos);
            if (d < bestDist) {
                bestDist = d;
                bestSeg = int(i);
                if (t)
                    *t = u;
            }
        }
    }
    return bestSeg;
}

QSizeF CompViewerOverlay::halfExtents(const State& s) const
{
    const QRectF p = m_surface->pictureRect();
    if (s.keys.kind == compadapter::ViewerControl::Tracker) {
        const double half = s.size * pixelScale() / 2;
        return QSizeF(half, half);
    }
    if (transformLike(s.keys.kind))
        return QSizeF(p.width() * s.size / 2, p.height() * s.size / 2);
    return QSizeF(p.width() * s.width / 2, p.height() * s.height / 2);
}

std::optional<QPointF> CompViewerOverlay::handlePos(Handle handle, int pointIndex) const
{
    const std::optional<State> s = state();
    if (!s || s->keys.kind == compadapter::ViewerControl::Paint)
        return std::nullopt;
    if (s->showBez && pointIndex >= 0 && pointIndex < s->bez.size()
        && (handle == Handle::Point || handle == Handle::TanIn || handle == Handle::TanOut)) {
        return handle == Handle::Point ? pointToWidget(*s, s->bez[pointIndex].pos())
                                       : tangentToWidget(*s, pointIndex, handle == Handle::TanOut);
    }
    if (s->keys.kind == compadapter::ViewerControl::Bezier)
        return handle == Handle::Centre ? std::optional<QPointF>(toWidget(s->centre))
                                        : std::nullopt;
    if (s->keys.kind == compadapter::ViewerControl::Polygon) {
        if (handle != Handle::Point || pointIndex < 0 || pointIndex >= s->points.size())
            return std::nullopt;
        return pointToWidget(*s, s->points[pointIndex]);
    }
    if (s->keys.kind == compadapter::ViewerControl::Tracker && handle == Handle::Point) {
        if (pointIndex < 0 || pointIndex >= s->points.size())
            return std::nullopt;
        return toWidget(s->points[pointIndex]);
    }
    if (s->keys.kind == compadapter::ViewerControl::Puppet) {
        // Points are addressed by pin slot; the angle knob belongs to the selected pin.
        const int at = int(s->pinSlots.indexOf(pointIndex));
        if (handle == Handle::Point && at >= 0)
            return toWidget(s->points[at]);
        const int sel = selectedPinAt(*s);
        if (handle == Handle::Angle && sel >= 0)
            return toWidget(s->points[sel])
                + rotation(s->pinAngles[sel]).map(QPointF(0, -kKnobDistancePx));
        return std::nullopt;
    }
    if (s->keys.kind == compadapter::ViewerControl::Grid
        || s->keys.kind == compadapter::ViewerControl::Points) {
        if (handle != Handle::Point || pointIndex < 0 || pointIndex >= s->points.size())
            return std::nullopt;
        return toWidget(s->points[pointIndex]);
    }
    if (s->keys.kind == compadapter::ViewerControl::Planar) {
        if (handle == Handle::Point && pointIndex >= 0 && pointIndex < s->points.size())
            return toWidget(s->points[pointIndex]);
        // Indices after the corners are the active shape's points.
        const int shape = pointIndex - int(s->points.size());
        if (handle == Handle::Point && shape >= 0 && shape < s->shapePoints.size())
            return toWidget(s->shapePoints[shape]);
        return handle == Handle::Centre ? std::optional<QPointF>(toWidget(s->centre))
                                        : std::nullopt;
    }
    const QPointF c = toWidget(s->boxCentre);
    const QSizeF h = halfExtents(*s);
    const QTransform r = rotation(s->angleDeg);
    if (s->keys.kind == compadapter::ViewerControl::Tracker) {
        const double search = s->width * pixelScale() / 2;
        switch (handle) {
        case Handle::Centre:
            return c;
        case Handle::Size: // pattern box corner
            return c + QPointF(h.width(), h.height());
        case Handle::Width: // search box corner
            return c + QPointF(search, search);
        default:
            return std::nullopt;
        }
    }
    switch (handle) {
    case Handle::Pivot:
        return s->hasPivot ? std::optional<QPointF>(toWidget(s->pivot)) : std::nullopt;
    case Handle::Centre:
        return c;
    case Handle::Size:
        return c + r.map(QPointF(h.width(), h.height()));
    case Handle::Width:
        if (transformLike(s->keys.kind))
            return std::nullopt;
        return c + r.map(QPointF(h.width(), 0));
    case Handle::Height:
        if (transformLike(s->keys.kind))
            return std::nullopt;
        return c + r.map(QPointF(0, h.height()));
    case Handle::Angle:
        return c + r.map(QPointF(0, -h.height() - kKnobDistancePx));
    default:
        return std::nullopt;
    }
}

CompViewerOverlay::Handle CompViewerOverlay::handleAt(QPointF pos, int* pointIndex) const
{
    const std::optional<State> s = state();
    if (!s || s->locked || s->keys.kind == compadapter::ViewerControl::Paint)
        return Handle::None;
    if (s->showBez) {
        const auto hit = [&](Handle h, int i) {
            if (pointIndex)
                *pointIndex = i;
            return h;
        };
        // Tangent handles first (they sit close to their point), then the points, then the curve.
        for (int i = 0; i < s->bez.size(); ++i) {
            if (!s->bez[i].hasTangents() && i != m_selPoint)
                continue;
            if (length(tangentToWidget(*s, i, true) - pos) <= kHandleHitPx)
                return hit(Handle::TanOut, i);
            if (length(tangentToWidget(*s, i, false) - pos) <= kHandleHitPx)
                return hit(Handle::TanIn, i);
        }
        for (int i = 0; i < s->bez.size(); ++i) {
            if (length(pointToWidget(*s, s->bez[i].pos()) - pos) <= kHandleHitPx)
                return hit(Handle::Point, i);
        }
        if (s->keys.kind == compadapter::ViewerControl::Bezier) {
            if (length(toWidget(s->centre) - pos) <= kHandleHitPx)
                return Handle::Centre;
            const int seg = segmentAt(*s, pos, nullptr);
            return seg >= 0 ? hit(Handle::Segment, seg) : Handle::None;
        }
        const int seg = segmentAt(*s, pos, nullptr);
        if (seg >= 0)
            return hit(Handle::Segment, seg);
    }
    if (s->keys.kind == compadapter::ViewerControl::Bezier)
        return length(toWidget(s->centre) - pos) <= kHandleHitPx ? Handle::Centre : Handle::None;
    if (s->keys.kind == compadapter::ViewerControl::Polygon) {
        for (int i = 0; i < s->points.size(); ++i) {
            if (length(pointToWidget(*s, s->points[i]) - pos) <= kHandleHitPx) {
                if (pointIndex)
                    *pointIndex = i;
                return Handle::Point;
            }
        }
        // A side of the shape: pressing there puts a new point on it.
        const int side = sideAt(*s, pos, nullptr);
        if (side >= 0) {
            if (pointIndex)
                *pointIndex = side;
            return Handle::Segment;
        }
        return Handle::None;
    }
    if (s->keys.kind == compadapter::ViewerControl::Puppet) {
        for (int i = int(s->points.size()) - 1; i >= 0; --i) {
            if (length(toWidget(s->points[i]) - pos) <= kHandleHitPx) {
                if (pointIndex)
                    *pointIndex = s->pinSlots[i];
                return Handle::Point;
            }
        }
        if (const auto knob = handlePos(Handle::Angle);
            knob && length(*knob - pos) <= kHandleHitPx) {
            if (pointIndex)
                *pointIndex = m_selPoint;
            return Handle::Angle;
        }
        return Handle::None;
    }
    if (s->keys.kind == compadapter::ViewerControl::Grid
        || s->keys.kind == compadapter::ViewerControl::Points) {
        int best = -1;
        double bestDistance = kHandleHitPx;
        for (int i = 0; i < s->points.size(); ++i) {
            const double d = length(toWidget(s->points[i]) - pos);
            if (d <= bestDistance) {
                best = i;
                bestDistance = d;
            }
        }
        if (best < 0)
            return Handle::None;
        if (pointIndex)
            *pointIndex = best;
        return Handle::Point;
    }
    if (s->keys.kind == compadapter::ViewerControl::Planar) {
        QPolygonF quad;
        for (int i = 0; i < s->points.size(); ++i) {
            quad << toWidget(s->points[i]);
            if (length(quad.last() - pos) <= kHandleHitPx) {
                if (pointIndex)
                    *pointIndex = i;
                return Handle::Point;
            }
        }
        for (int i = 0; i < s->shapePoints.size(); ++i) {
            if (length(toWidget(s->shapePoints[i]) - pos) <= kHandleHitPx) {
                if (pointIndex)
                    *pointIndex = int(s->points.size()) + i;
                return Handle::Point;
            }
        }
        // On the active shape's outline: a press puts a point there.
        if (const int side = s->planarNode && !s->locked ? shapeSideAt(*s, pos) : -1; side >= 0) {
            if (pointIndex)
                *pointIndex = side;
            return Handle::Segment;
        }
        // Inside the quad: drag the whole region (the cross at its centre is the grip).
        return quad.containsPoint(pos, Qt::OddEvenFill) ? Handle::Centre : Handle::None;
    }
    if (s->keys.kind == compadapter::ViewerControl::Tracker && s->patterns > 1) {
        const QSizeF half = halfExtents(*s);
        for (int i = 0; i < s->points.size(); ++i) {
            if (i + 1 == s->activePattern)
                continue;
            const QPointF o = toWidget(s->points[i]);
            if (std::abs(pos.x() - o.x()) <= std::max(half.width(), kHandleHitPx)
                && std::abs(pos.y() - o.y()) <= std::max(half.height(), kHandleHitPx)) {
                if (pointIndex)
                    *pointIndex = i;
                return Handle::Point;
            }
        }
    }
    // The pivot sits on the centre handle until it is moved: there Alt picks the pivot (a plain
    // press moves the centre), anywhere else the pivot is picked first.
    if (const auto pv = handlePos(Handle::Pivot); pv && length(*pv - pos) <= kHandleHitPx) {
        const bool onCentre = length(*pv - toWidget(s->boxCentre)) <= 2.0;
        if (!onCentre || QGuiApplication::keyboardModifiers().testFlag(Qt::AltModifier))
            return Handle::Pivot;
    }
    for (Handle h : {Handle::Angle, Handle::Size, Handle::Width, Handle::Height, Handle::Centre}) {
        const std::optional<QPointF> p = handlePos(h);
        if (p && length(*p - pos) <= kHandleHitPx)
            return h;
    }
    // Anywhere inside the box moves the centre (like dragging a clip in the Edit viewer).
    const QPointF local = rotation(s->angleDeg).inverted().map(pos - toWidget(s->boxCentre));
    const QSizeF h = halfExtents(*s);
    if (std::abs(local.x()) <= h.width() && std::abs(local.y()) <= h.height())
        return Handle::Centre;
    return Handle::None;
}

void CompViewerOverlay::paintEvent(QPaintEvent*)
{
    if (const CompNode* n = ofxNode()) {
        if (OfxOverlay* o = ofxOverlay(*n)) {
            QPainter p(this);
            p.drawImage(QPointF(0, 0), o->render(size(), ofxToWidget(), devicePixelRatioF()));
        }
        return;
    }
    if (cameraNode()) {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        const double unit = m_cameraData ? std::max(0.5, m_cameraData->tracks.width / 960.0) : 1.0;
        const std::vector<TrackPoint> points = trackPoints();
        for (const TrackPoint& t : points) {
            const QColor color = t.error < 0 ? QColor(255, 255, 255)
                : t.error < 0.7 * unit       ? QColor(80, 220, 100)
                : t.error < 1.5 * unit       ? QColor(240, 200, 40)
                                             : QColor(235, 70, 60);
            const bool selected = m_session->trackSelection().contains(t.id);
            p.setPen(QPen(QColor(0, 0, 0, 170), selected ? 4.0 : 3.0));
            p.setBrush(Qt::NoBrush);
            p.drawEllipse(t.pos, selected ? 5.0 : 2.5, selected ? 5.0 : 2.5);
            p.setPen(QPen(color, selected ? 2.0 : 1.5));
            p.setBrush(selected ? QBrush(color) : QBrush(Qt::NoBrush));
            p.drawEllipse(t.pos, selected ? 5.0 : 2.5, selected ? 5.0 : 2.5);
        }
        if (m_boxStart) {
            p.setBrush(Qt::NoBrush);
            p.setPen(QPen(QColor(255, 255, 255), 1.0, Qt::DashLine));
            p.drawRect(QRectF(*m_boxStart, m_boxEnd).normalized());
        }
        return;
    }
    const std::optional<State> s = state();
    if (!s)
        return;
    const SchemeColors& sc = schemeColors();
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    // White over a dark halo: readable over any picture (the mask outline convention).
    auto stroke = [&p](const QPainterPath& path) {
        p.setBrush(Qt::NoBrush);
        p.setPen(QPen(QColor(0, 0, 0, 160), 3.0));
        p.drawPath(path);
        p.setPen(QPen(QColor(255, 255, 255), 1.2));
        p.drawPath(path);
    };
    if (s->keys.kind == compadapter::ViewerControl::Paint) {
        // The brush as a circle at the pointer, and the Clone source as a cross.
        const CompNode* n = m_session->composition().node(m_session->currentNode());
        const double size
            = n ? n->params.value(nodekeys::BrushSize, m_session->compFrame(), 0.03) : 0.03;
        const double radius = size * m_surface->pictureRect().width() / 2;
        if (m_hovering && !s->locked) {
            QPainterPath ring;
            ring.addEllipse(m_hover, radius, radius);
            stroke(ring);
        }
        if (m_cloneSource) {
            const QPointF c = toWidget(*m_cloneSource);
            QPainterPath cross;
            cross.moveTo(c + QPointF(-7, 0));
            cross.lineTo(c + QPointF(7, 0));
            cross.moveTo(c + QPointF(0, -7));
            cross.lineTo(c + QPointF(0, 7));
            stroke(cross);
        }
        return;
    }
    auto handle = [&](QPointF c) {
        if (s->locked)
            return;
        const QRectF r(c - QPointF(kHandleSizePx / 2, kHandleSizePx / 2),
            QSizeF(kHandleSizePx, kHandleSizePx));
        p.setPen(QPen(QColor(0, 0, 0, 160), 1.0));
        p.setBrush(sc.selection);
        p.drawRect(r);
    };
    if (s->showBez) {
        QPainterPath curve;
        const qsizetype n = s->bez.size();
        for (qsizetype i = 0; i < n; ++i) {
            const MaskPoint& a = s->bez[i];
            if (i == 0)
                curve.moveTo(pointToWidget(*s, a.pos()));
            if (i + 1 < n || s->bezClosed) {
                const MaskPoint& b = s->bez[(i + 1) % n];
                curve.cubicTo(pointToWidget(*s, QPointF(a.x + a.outX, a.y + a.outY)),
                    pointToWidget(*s, QPointF(b.x + b.inX, b.y + b.inY)),
                    pointToWidget(*s, b.pos()));
            }
        }
        if (s->bezClosed && n > 2)
            curve.closeSubpath();
        stroke(curve);
        for (int i = 0; i < n && !s->locked; ++i) {
            const QPointF pw = pointToWidget(*s, s->bez[i].pos());
            if (s->bez[i].hasTangents() || i == m_selPoint) {
                const QPointF a = tangentToWidget(*s, i, false), b = tangentToWidget(*s, i, true);
                QPainterPath arms;
                arms.moveTo(a);
                arms.lineTo(pw);
                arms.lineTo(b);
                p.setBrush(Qt::NoBrush);
                p.setPen(QPen(QColor(255, 255, 255, 140), 1.0));
                p.drawPath(arms);
                p.setPen(QPen(QColor(0, 0, 0, 160), 1.0));
                p.setBrush(QColor(255, 255, 255));
                p.drawEllipse(a, 3.0, 3.0);
                p.drawEllipse(b, 3.0, 3.0);
            }
            // Corner points are squares, smooth points circles; the selected one is filled.
            p.setPen(QPen(QColor(0, 0, 0, 160), 1.0));
            p.setBrush(i == m_selPoint ? QColor(255, 255, 255) : sc.selection);
            const QRectF r(pw - QPointF(kHandleSizePx / 2, kHandleSizePx / 2),
                QSizeF(kHandleSizePx, kHandleSizePx));
            if (s->bez[i].smooth)
                p.drawEllipse(r);
            else
                p.drawRect(r);
        }
        if (s->keys.kind == compadapter::ViewerControl::Bezier) {
            const QPointF c = toWidget(s->centre);
            QPainterPath cross;
            cross.moveTo(c - QPointF(6, 0));
            cross.lineTo(c + QPointF(6, 0));
            cross.moveTo(c - QPointF(0, 6));
            cross.lineTo(c + QPointF(0, 6));
            stroke(cross);
            return;
        }
    }
    if (s->keys.kind == compadapter::ViewerControl::Puppet) {
        paintPuppet(p, *s);
        return;
    }
    if (s->keys.kind == compadapter::ViewerControl::Points) {
        for (const QPointF& n : s->points) {
            const QPointF at = toWidget(n);
            p.setBrush(Qt::NoBrush);
            p.setPen(QPen(QColor(0, 0, 0, 150), 3.0));
            p.drawEllipse(at, 6.0, 6.0);
            p.setPen(QPen(QColor(255, 255, 255, 235), 1.4));
            p.drawEllipse(at, 6.0, 6.0);
            p.drawPoint(at);
        }
        return;
    }
    if (s->keys.kind == compadapter::ViewerControl::Grid) {
        const int cols = int(s->width), rows = int(s->height);
        QPainterPath lines;
        for (int r = 0; r < rows; ++r) {
            for (int c = 0; c < cols; ++c) {
                const QPointF w = toWidget(s->points[r * cols + c]);
                if (c + 1 < cols) {
                    lines.moveTo(w);
                    lines.lineTo(toWidget(s->points[r * cols + c + 1]));
                }
                if (r + 1 < rows) {
                    lines.moveTo(w);
                    lines.lineTo(toWidget(s->points[(r + 1) * cols + c]));
                }
            }
        }
        stroke(lines);
        for (const QPointF& pt : s->points)
            handle(toWidget(pt));
        return;
    }
    if (s->keys.kind == compadapter::ViewerControl::Planar) {
        QPolygonF quad;
        for (const QPointF& pt : s->points)
            quad << toWidget(pt);
        QPainterPath outline, diagonals, cross;
        outline.addPolygon(quad);
        outline.closeSubpath();
        const QPointF mid = toWidget(s->centre);
        if (quad.size() == 4) {
            diagonals.moveTo(quad[0]);
            diagonals.lineTo(quad[2]);
            diagonals.moveTo(quad[1]);
            diagonals.lineTo(quad[3]);
        }
        cross.moveTo(mid - QPointF(6, 0));
        cross.lineTo(mid + QPointF(6, 0));
        cross.moveTo(mid - QPointF(0, 6));
        cross.lineTo(mid + QPointF(0, 6));
        p.setBrush(Qt::NoBrush);
        p.setPen(QPen(QColor(0, 0, 0, 160), 3.0));
        p.drawPath(diagonals);
        p.setPen(QPen(QColor(255, 255, 255, 170), 1.0, Qt::DashLine));
        p.drawPath(diagonals);
        stroke(outline);
        stroke(cross);
        if (s->grid > 0 && quad.size() == 4) {
            QTransform onto;
            const QPolygonF unit({QPointF(0, 0), QPointF(1, 0), QPointF(1, 1), QPointF(0, 1)});
            if (QTransform::quadToQuad(unit, quad, onto)) {
                p.setPen(QPen(sc.selection, 1.0));
                for (int i = 1; i < s->grid; ++i) {
                    const double t = double(i) / s->grid;
                    p.drawLine(onto.map(QPointF(t, 0)), onto.map(QPointF(t, 1)));
                    p.drawLine(onto.map(QPointF(0, t)), onto.map(QPointF(1, t)));
                }
            }
        }
        for (const QPointF& corner : quad)
            handle(corner);
        for (int i = 0; i < s->shapes.size(); ++i) {
            QPainterPath shape;
            QPolygonF widget;
            for (const QPointF& pt : s->shapes[i])
                widget << toWidget(pt);
            shape.addPolygon(widget);
            shape.closeSubpath();
            p.setBrush(Qt::NoBrush);
            p.setPen(QPen(QColor(0, 0, 0, 160), 3.0));
            p.drawPath(shape);
            p.setPen(QPen(i == s->activeShape ? sc.selection : QColor(255, 255, 255, 170), 1.5));
            p.drawPath(shape);
        }
        for (const QPointF& pt : s->shapePoints)
            handle(toWidget(pt));
        const QSet<int> selected = selectedShapePoints();
        for (const int i : selected) {
            p.setPen(QPen(Qt::black, 1.0));
            p.setBrush(sc.selection);
            p.drawEllipse(toWidget(s->shapePoints[i]), 4.5, 4.5);
        }
        if (m_shapeBox) {
            p.setBrush(Qt::NoBrush);
            p.setPen(QPen(sc.selection, 1.0, Qt::DashLine));
            p.drawRect(QRectF(*m_shapeBox, m_shapeBoxEnd).normalized());
        }
        if (m_drawing)
            paintDrawn(p, *s);
        return;
    }
    if (m_drawing && s->keys.kind == compadapter::ViewerControl::Polygon) {
        // The shape being drawn: its points joined, a line on to the pointer; the first point
        // is ringed once the pointer is near it (a click there closes the shape).
        QPainterPath old;
        for (int i = 0; i < s->points.size(); ++i) {
            const QPointF w = pointToWidget(*s, s->points[i]);
            i == 0 ? old.moveTo(w) : old.lineTo(w);
        }
        old.closeSubpath();
        p.setBrush(Qt::NoBrush);
        p.setPen(QPen(QColor(255, 255, 255, 70), 1.0, Qt::DashLine));
        p.drawPath(old);
        paintDrawn(p, *s);
        return;
    }
    if (s->keys.kind == compadapter::ViewerControl::Polygon) {
        // The selected point is drawn filled white.
        const auto polyHandle = [&](int i) {
            if (s->locked)
                return;
            const QPointF c = pointToWidget(*s, s->points[i]);
            const QRectF r(c - QPointF(kHandleSizePx / 2, kHandleSizePx / 2),
                QSizeF(kHandleSizePx, kHandleSizePx));
            p.setPen(QPen(QColor(0, 0, 0, 160), 1.0));
            p.setBrush(i == m_selPoint ? QColor(255, 255, 255) : sc.selection);
            p.drawRect(r);
        };
        QPainterPath path;
        for (int i = 0; i < s->points.size(); ++i) {
            const QPointF w = pointToWidget(*s, s->points[i]);
            if (i == 0)
                path.moveTo(w);
            else
                path.lineTo(w);
        }
        if (s->points.size() > 2)
            path.closeSubpath();
        const CompNode* node = m_session->composition().node(m_session->currentNode());
        if (node && node->type == nodetypes::BSplineMask && s->points.size() > 2) {
            // The control cage in a thin line, the curve it makes in the full stroke.
            p.setBrush(Qt::NoBrush);
            p.setPen(QPen(QColor(255, 255, 255, 120), 1.0, Qt::DashLine));
            p.drawPath(path);
            MaskPath controls;
            for (int i = 0; i < s->points.size(); ++i) {
                MaskPoint mp;
                mp.x = s->points[i].x();
                mp.y = s->points[i].y();
                mp.weight = i < s->weights.size() ? s->weights[i] : 1.0;
                controls.append(mp);
            }
            QPainterPath curve;
            const MaskPath poly = render::compmath::bsplinePolygon(controls);
            for (qsizetype i = 0; i < poly.size(); ++i) {
                const QPointF w = pointToWidget(*s, poly[i].pos());
                if (i == 0)
                    curve.moveTo(w);
                else
                    curve.lineTo(w);
            }
            curve.closeSubpath();
            stroke(curve);
            for (int i = 0; i < s->points.size(); ++i)
                polyHandle(i);
            return;
        }
        stroke(path);
        for (int i = 0; i < s->points.size(); ++i)
            polyHandle(i);
        return;
    }
    const QPointF c = toWidget(s->boxCentre);
    const QSizeF h = halfExtents(*s);
    if (s->keys.kind == compadapter::ViewerControl::Tracker) {
        // Pattern box (solid), search box (the larger one, dashed), centre cross, two corners.
        const double search = s->width * pixelScale() / 2;
        QPainterPath patternBox, searchBox, cross;
        patternBox.addRect(
            QRectF(c.x() - h.width(), c.y() - h.height(), h.width() * 2, h.height() * 2));
        searchBox.addRect(QRectF(c.x() - search, c.y() - search, search * 2, search * 2));
        cross.moveTo(c - QPointF(6, 0));
        cross.lineTo(c + QPointF(6, 0));
        cross.moveTo(c - QPointF(0, 6));
        cross.lineTo(c + QPointF(0, 6));
        p.setBrush(Qt::NoBrush);
        p.setPen(QPen(QColor(0, 0, 0, 160), 3.0));
        p.drawPath(searchBox);
        p.setPen(QPen(QColor(255, 255, 255), 1.2, Qt::DashLine));
        p.drawPath(searchBox);
        stroke(patternBox);
        stroke(cross);
        handle(*handlePos(Handle::Size));
        handle(*handlePos(Handle::Width));
        // The other patterns: a box of the same size with its number; click one to make it
        // the active pattern.
        for (int i = 0; i < s->points.size() && s->patterns > 1; ++i) {
            if (i + 1 == s->activePattern)
                continue;
            const QPointF o = toWidget(s->points[i]);
            QPainterPath other;
            other.addRect(
                QRectF(o.x() - h.width(), o.y() - h.height(), h.width() * 2, h.height() * 2));
            p.setBrush(Qt::NoBrush);
            p.setPen(QPen(QColor(255, 255, 255, 200), 1.0, Qt::DashLine));
            p.drawPath(other);
            p.setPen(QColor(255, 255, 255));
            p.drawText(o + QPointF(h.width() + 3, -h.height()), QString::number(i + 1));
        }
        p.setPen(QColor(255, 255, 255));
        p.drawText(c + QPointF(h.width() + 3, -h.height()), QString::number(s->activePattern));
        return;
    }
    QTransform t = rotation(s->angleDeg);
    t = t * QTransform::fromTranslate(c.x(), c.y());
    QPainterPath shape;
    const QRectF local(-h.width(), -h.height(), h.width() * 2, h.height() * 2);
    if (s->keys.kind == compadapter::ViewerControl::Ellipse)
        shape.addEllipse(local);
    else
        shape.addRect(local);
    stroke(t.map(shape));
    // Centre cross and the rotation knob on its stem.
    QPainterPath cross;
    cross.moveTo(c - QPointF(6, 0));
    cross.lineTo(c + QPointF(6, 0));
    cross.moveTo(c - QPointF(0, 6));
    cross.lineTo(c + QPointF(0, 6));
    stroke(cross);
    if (const auto knob = handlePos(Handle::Angle)) {
        QPainterPath stem;
        stem.moveTo(*handlePos(Handle::Angle));
        stem.lineTo(c + rotation(s->angleDeg).map(QPointF(0, -h.height())));
        stroke(stem);
        if (!s->locked) {
            p.setPen(QPen(QColor(0, 0, 0, 160), 1.0));
            p.setBrush(sc.selection);
            p.drawEllipse(*knob, kHandleSizePx / 2 + 1, kHandleSizePx / 2 + 1);
        }
    }
    for (Handle hd : {Handle::Size, Handle::Width, Handle::Height}) {
        if (const auto hp = handlePos(hd))
            handle(*hp);
    }
    if (const auto pv = handlePos(Handle::Pivot)) {
        // The pivot: a ring with a dot, so it reads apart from the centre cross.
        p.setBrush(Qt::NoBrush);
        p.setPen(QPen(QColor(0, 0, 0, 160), 3.0));
        p.drawEllipse(*pv, 6.0, 6.0);
        p.setPen(QPen(sc.selection, 1.5));
        p.drawEllipse(*pv, 6.0, 6.0);
        p.setPen(Qt::NoPen);
        p.setBrush(sc.selection);
        p.drawEllipse(*pv, 1.5, 1.5);
    }
}

void CompViewerOverlay::mousePressEvent(QMouseEvent* event)
{
    if (const CompNode* n = ofxNode()) {
        if (event->button() != Qt::LeftButton || n->locked) {
            event->ignore();
            return;
        }
        m_ofxDrag = n->id;
        m_session->beginGesture(tr("Move Effect Control"));
        if (!ofxPen(int(ofx::OverlayEvent::PenDown), event->position())) {
            m_ofxDrag = 0;
            m_session->cancelGesture();
            event->ignore();
            return;
        }
        setFocus(Qt::MouseFocusReason);
        event->accept();
        return;
    }
    if (const CompNode* shader = shaderNode()) {
        if (event->button() != Qt::LeftButton
            || !m_surface->pictureRect().contains(event->position().toPoint())) {
            event->ignore();
            return;
        }
        m_pointNode = shader->id;
        m_session->beginGesture(tr("Shadertoy Mouse"));
        point(event->position(), true);
        setFocus(Qt::MouseFocusReason);
        event->accept();
        return;
    }
    if (cameraNode()) {
        if (event->button() != Qt::LeftButton) {
            event->ignore();
            return;
        }
        m_boxStart = m_boxEnd = event->position();
        setFocus(Qt::MouseFocusReason);
        event->accept();
        return;
    }
    if (const std::optional<State> st = state();
        st && st->keys.kind == compadapter::ViewerControl::Paint) {
        if (event->button() == Qt::LeftButton
            && paintBegin(event->position(), 1.0, event->modifiers().testFlag(Qt::AltModifier))) {
            setFocus(Qt::MouseFocusReason);
            event->accept();
        } else {
            event->ignore();
        }
        return;
    }
    if (m_drawing) {
        if (event->button() == Qt::LeftButton)
            drawClick(event->position(), event->modifiers().testFlag(Qt::ShiftModifier));
        else if (event->button() == Qt::RightButton)
            finishDrawing();
        setFocus(Qt::MouseFocusReason);
        event->accept();
        return;
    }
    int point = -1;
    const Handle h
        = event->button() == Qt::LeftButton ? handleAt(event->position(), &point) : Handle::None;
    if (h == Handle::None && event->button() == Qt::LeftButton && addPinAt(event->position())) {
        setFocus(Qt::MouseFocusReason);
        event->accept();
        return;
    }
    const std::optional<State> planar = state();
    const bool shapes = planar && planar->planarNode && !planar->locked
        && !planar->shapePoints.isEmpty() && event->button() == Qt::LeftButton;
    const bool more = event->modifiers() & (Qt::ShiftModifier | Qt::ControlModifier);
    if (shapes && (h == Handle::None || (h == Handle::Centre && more))) {
        // A box around several points of the shape.
        m_shapeBox = m_shapeBoxEnd = event->position();
        setFocus(Qt::MouseFocusReason);
        event->accept();
        return;
    }
    if (shapes) {
        const int shapePoint = h == Handle::Point ? point - int(planar->points.size()) : -1;
        QSet<int> selected = selectedShapePoints();
        if (shapePoint >= 0 && more) {
            // Shift / Ctrl: in or out of the selection, nothing moves.
            if (!selected.remove(shapePoint))
                selected.insert(shapePoint);
            setShapeSelection(*planar, selected);
            setFocus(Qt::MouseFocusReason);
            event->accept();
            return;
        }
        if (shapePoint >= 0 && !selected.contains(shapePoint))
            setShapeSelection(*planar, {shapePoint});
        else if (shapePoint < 0)
            setShapeSelection(*planar, {});
    }
    if (h == Handle::None || !m_session) {
        event->ignore();
        return;
    }
    static const char* const labels[] = {"", QT_TR_NOOP("Move"), QT_TR_NOOP("Resize"),
        QT_TR_NOOP("Resize"), QT_TR_NOOP("Resize"), QT_TR_NOOP("Rotate"), QT_TR_NOOP("Move"), QT_TR_NOOP("Move Point"),
        QT_TR_NOOP("Move Tangent"), QT_TR_NOOP("Move Tangent"), QT_TR_NOOP("Select Point")};
    // One label per Handle (None .. Segment); Pivot moves the pivot.
    static_assert(std::size(labels) == size_t(Handle::Segment) + 1);
    m_drag = h;
    m_dragPoint = point;
    m_pressPos = event->position();
    m_pressState = state();
    m_shiftDown = event->modifiers().testFlag(Qt::ShiftModifier);
    m_altDown = event->modifiers().testFlag(Qt::AltModifier);
    if (h == Handle::Point || h == Handle::TanIn || h == Handle::TanOut
        || (h == Handle::Angle && m_pressState
            && m_pressState->keys.kind == compadapter::ViewerControl::Puppet)) {
        setSelectedPoint(point);
        update();
    }
    m_snapImage = QImage();
    if (h == Handle::Point && m_pressState && m_pressState->roto && m_snapSource)
        m_snapImage = m_snapSource();
    const CompNode* n = m_session->composition().node(m_session->currentNode());
    const bool addOnShape = h == Handle::Segment && m_pressState && m_pressState->planarNode;
    const bool addPoint = addOnShape
        || (h == Handle::Segment && m_pressState
            && m_pressState->keys.kind == compadapter::ViewerControl::Polygon);
    m_session->beginGesture(
        tr("%1 %2").arg(addPoint ? tr("Add Point") : tr(labels[int(h)]), n ? n->name : QString()));
    if (addOnShape) {
        const int added = insertShapePoint(point, event->position());
        if (added < 0) {
            m_session->cancelGesture();
            m_drag = Handle::None;
            m_pressState.reset();
            return;
        }
        m_drag = Handle::Point;
        m_pressState = state();
        m_dragPoint = int(m_pressState->points.size()) + added;
        setShapeSelection(*m_pressState, {added});
        setSelectedPoint(m_dragPoint);
    } else if (addPoint) {
        // A press on a side puts a point there; the drag then moves it.
        double t = 0.5;
        const int side = sideAt(*m_pressState, event->position(), &t);
        int added = -1;
        const quint64 id = m_session->currentNode();
        m_session->modifyLive([&](Composition& comp) {
            if (CompNode* node = comp.node(id))
                added = compops::insertPolygonPoint(*node, side, t);
        });
        if (added < 0) {
            m_session->cancelGesture();
            m_drag = Handle::None;
            m_pressState.reset();
            return;
        }
        m_drag = Handle::Point;
        m_dragPoint = added;
        m_pressState = state();
        setSelectedPoint(added);
        update();
    }
    setFocus(Qt::MouseFocusReason);
}

void CompViewerOverlay::mouseMoveEvent(QMouseEvent* event)
{
    if (ofxNode()) {
        (void)ofxPen(int(ofx::OverlayEvent::PenMotion), event->position());
        event->accept();
        return;
    }
    if (m_pointNode && m_session) {
        point(event->position(), false);
        event->accept();
        return;
    }
    if (m_shapeBox) {
        m_shapeBoxEnd = event->position();
        update();
        event->accept();
        return;
    }
    if (m_boxStart) {
        m_boxEnd = event->position();
        update();
        event->accept();
        return;
    }
    if (hasMouseTracking()) {
        m_hover = event->position();
        m_hovering = true;
        if (m_painting)
            paintMove(event->position());
        else
            update();
        event->accept();
        return;
    }
    m_altDown = event->modifiers().testFlag(Qt::AltModifier);
    m_shiftDown = event->modifiers().testFlag(Qt::ShiftModifier);
    if (m_drag != Handle::None)
        applyDrag(event->position());
}

void CompViewerOverlay::applyDrag(QPointF pos)
{
    if (!m_pressState || !m_session)
        return;
    const State& s0 = *m_pressState;
    const QRectF pic = m_surface->pictureRect();
    if (pic.isEmpty())
        return;
    const QPointF c = toWidget(s0.boxCentre);
    QMap<QString, double> scalars;
    std::optional<std::pair<int, QPointF>> movedPoint; ///< polygon point index, new position
    std::function<void(MaskPath&)> pathEdit; ///< Bezier / Text path: edits the path in place
    QVector<std::pair<int, QPointF>> movedShapes; ///< planar shape points, normalised
    int activate = 0; ///< Tracker: the pattern that becomes the active one
    switch (m_drag) {
    case Handle::Centre: {
        const QPointF d = pos - m_pressPos;
        if (s0.keys.kind == compadapter::ViewerControl::Planar) {
            for (int i = 0; i < s0.points.size(); ++i) {
                scalars.insert(
                    nodekeys::planarCorner(i, false), s0.points[i].x() + d.x() / pic.width());
                scalars.insert(
                    nodekeys::planarCorner(i, true), s0.points[i].y() - d.y() / pic.height());
            }
            break;
        }
        scalars.insert(s0.keys.centerX, s0.centre.x() + d.x() / pic.width());
        scalars.insert(s0.keys.centerY, s0.centre.y() - d.y() / pic.height()); // y up
        break;
    }
    case Handle::Pivot: {
        // Transform: the handle sits at Pivot + (Center - frame centre).
        const QPointF n = toNormalised(pos) - (s0.centre - QPointF(0.5, 0.5));
        scalars.insert(s0.keys.pivotX, n.x());
        scalars.insert(s0.keys.pivotY, n.y());
        break;
    }
    case Handle::Size:
    case Handle::Width:
    case Handle::Height: {
        if (s0.keys.kind == compadapter::ViewerControl::Tracker) {
            // A square box: the farther of the two distances from the centre decides.
            const QPointF d = pos - c;
            const double side = 2 * std::max(std::abs(d.x()), std::abs(d.y())) / pixelScale();
            if (m_drag == Handle::Size) {
                scalars.insert(s0.keys.size, std::max(8.0, side));
                // The search box stays larger than the pattern (it would cover its handle).
                scalars.insert(s0.keys.width, std::max(s0.width, side * 1.25));
            } else
                scalars.insert(s0.keys.width, std::max(s0.size, side));
            break;
        }
        if (transformLike(s0.keys.kind)) {
            const double from = length(m_pressPos - c);
            if (from > 1)
                scalars.insert(s0.keys.size, std::max(0.0, s0.size * length(pos - c) / from));
            break;
        }
        const QPointF local = rotation(s0.angleDeg).inverted().map(pos - c);
        if (m_drag != Handle::Height)
            scalars.insert(s0.keys.width, 2 * std::abs(local.x()) / pic.width());
        if (m_drag != Handle::Width)
            scalars.insert(s0.keys.height, 2 * std::abs(local.y()) / pic.height());
        break;
    }
    case Handle::Angle: {
        if (s0.keys.kind == compadapter::ViewerControl::Puppet) {
            const int at = int(s0.pinSlots.indexOf(m_dragPoint));
            if (at >= 0) {
                const QPointF centre = toWidget(s0.points[at]);
                const QPointF a = m_pressPos - centre, b = pos - centre;
                double delta = std::atan2(b.y(), b.x()) - std::atan2(a.y(), a.x());
                delta = std::remainder(delta, 2 * std::numbers::pi);
                scalars.insert(nodekeys::puppetPin(m_dragPoint, "Angle"),
                    s0.pinAngles[at] - delta * 180.0 / std::numbers::pi);
            }
            break;
        }
        // Screen angles grow clockwise (y down); parameter angles counter-clockwise.
        const QPointF a = m_pressPos - c, b = pos - c;
        const double delta = std::atan2(b.y(), b.x()) - std::atan2(a.y(), a.x());
        scalars.insert(s0.keys.angle, s0.angleDeg - delta * 180.0 / std::numbers::pi);
        break;
    }
    case Handle::Point: {
        if (s0.keys.kind == compadapter::ViewerControl::Points) {
            if (m_dragPoint >= 0 && m_dragPoint < s0.points.size()) {
                const QPointF n = toNormalised(toWidget(s0.points[m_dragPoint]) + pos - m_pressPos);
                scalars.insert(s0.keys.points[m_dragPoint].first, std::clamp(n.x(), -1.0, 2.0));
                scalars.insert(
                    s0.keys.points[m_dragPoint].second, std::clamp(1.0 - n.y(), -1.0, 2.0));
            }
            break;
        }
        if (s0.keys.kind == compadapter::ViewerControl::Puppet) {
            const int at = int(s0.pinSlots.indexOf(m_dragPoint));
            if (at >= 0) {
                const QPointF n = toNormalised(toWidget(s0.points[at]) + pos - m_pressPos);
                scalars.insert(nodekeys::puppetPin(m_dragPoint, "X"), n.x());
                scalars.insert(nodekeys::puppetPin(m_dragPoint, "Y"), n.y());
            }
            break;
        }
        if (s0.keys.kind == compadapter::ViewerControl::Grid) {
            const int cols = int(s0.width), rows = int(s0.height);
            if (m_dragPoint >= 0 && m_dragPoint < cols * rows) {
                const int r = m_dragPoint / cols, c = m_dragPoint % cols;
                const QPointF n = toNormalised(pos);
                const QSize frame = m_session->frameSize();
                scalars.insert(
                    nodekeys::gridKey(r, c, 0), (n.x() - double(c) / (cols - 1)) * frame.width());
                scalars.insert(nodekeys::gridKey(r, c, 1),
                    -(n.y() - (1.0 - double(r) / (rows - 1))) * frame.height());
            }
            break;
        }
        if (s0.keys.kind == compadapter::ViewerControl::Tracker) {
            if (m_dragPoint >= 0 && m_dragPoint < s0.points.size()) {
                // Another pattern: it becomes the active one and moves.
                const QPointF n = toNormalised(pos);
                scalars.insert(nodekeys::patternKey(m_dragPoint + 1, false), n.x());
                scalars.insert(nodekeys::patternKey(m_dragPoint + 1, true), n.y());
                activate = m_dragPoint + 1;
            }
            break;
        }
        if (s0.keys.kind == compadapter::ViewerControl::Planar) {
            const int shape = m_dragPoint - int(s0.points.size());
            if (shape >= 0 && shape < s0.shapePoints.size()) {
                // The other selected points move by the same amount.
                const QPointF d = toNormalised(pos) - toNormalised(m_pressPos);
                QSet<int> moving = m_shapeSel;
                if (!moving.contains(shape))
                    moving = {shape};
                for (const int i : std::as_const(moving)) {
                    if (i >= 0 && i < s0.shapePoints.size())
                        movedShapes.append({i, s0.shapePoints[i] + d});
                }
                break;
            }
            if (m_dragPoint >= 0 && m_dragPoint < s0.points.size()) {
                const QPointF n = toNormalised(pos);
                scalars.insert(nodekeys::planarCorner(m_dragPoint, false), n.x());
                scalars.insert(nodekeys::planarCorner(m_dragPoint, true), n.y());
            }
            break;
        }
        const double k = s0.size * pixelScale();
        if (s0.showBez) {
            if (m_dragPoint >= 0 && m_dragPoint < s0.bez.size() && k > 0) {
                QPointF target = pos;
                if (!m_snapImage.isNull() && m_surface->pictureRect().width() > 0) {
                    const QRectF pr = m_surface->pictureRect();
                    const double f = m_snapImage.width() / pr.width();
                    const QPointF img((pos.x() - pr.left()) * f, (pos.y() - pr.top()) * f);
                    if (const auto snapped = roto::snapToEdge(m_snapImage, img, 12.0))
                        target = QPointF(pr.left() + snapped->x() / f, pr.top() + snapped->y() / f);
                }
                const QPointF local = rotation(s0.angleDeg).inverted().map(target - c) / k;
                const int idx = m_dragPoint;
                pathEdit = [idx, local](MaskPath& path) {
                    path[idx].x = local.x();
                    path[idx].y = local.y();
                };
            }
            break;
        }
        if (m_dragPoint >= 0 && m_dragPoint < s0.points.size() && k > 0) {
            QPointF local = rotation(s0.angleDeg).inverted().map(pos - c) / k;
            if (m_shiftDown && s0.points.size() > 1) {
                // Shift: the side from the previous point stays horizontal, vertical or at 45.
                const qsizetype n = s0.points.size();
                local = compops::constrainToAngles(s0.points[(m_dragPoint + n - 1) % n], local);
            }
            movedPoint = std::make_pair(m_dragPoint, local);
        }
        break;
    }
    case Handle::TanIn:
    case Handle::TanOut: {
        const double k = s0.size * pixelScale();
        if (m_dragPoint >= 0 && m_dragPoint < s0.bez.size() && k > 0) {
            const bool out = m_drag == Handle::TanOut;
            const bool breakSmooth = m_altDown;
            const int idx = m_dragPoint;
            const QPointF local = rotation(s0.angleDeg).inverted().map(pos - c) / k;
            pathEdit = [=](MaskPath& path) {
                MaskPoint& pt = path[idx];
                const QPointF v = local - pt.pos();
                (out ? pt.outX : pt.inX) = v.x();
                (out ? pt.outY : pt.inY) = v.y();
                if (breakSmooth) {
                    pt.smooth = false;
                } else if (pt.smooth) {
                    // Smooth: the other handle turns to stay on the same line, keeping its length.
                    const double mine = std::hypot(v.x(), v.y());
                    const double otherLen
                        = out ? std::hypot(pt.inX, pt.inY) : std::hypot(pt.outX, pt.outY);
                    const double len = otherLen > 1e-9 ? otherLen : mine;
                    if (mine > 1e-9) {
                        (out ? pt.inX : pt.outX) = -v.x() / mine * len;
                        (out ? pt.inY : pt.outY) = -v.y() / mine * len;
                    }
                }
            };
        }
        break;
    }
    case Handle::Segment:
        return;
    case Handle::None:
        return;
    }
    const quint64 id = m_session->currentNode();
    const int64_t frame = m_session->compFrame();
    m_session->modifyLive([&](Composition& comp) {
        CompNode* n = comp.node(id);
        if (!n)
            return;
        if (n->type == nodetypes::PlanarTracker) {
            correctSurface(*n, frame, scalars);
            for (const auto& [index, to] : std::as_const(movedShapes))
                moveShapePoint(*n, frame, index, to, m_session->frameSize());
        }
        for (auto it = scalars.cbegin(); it != scalars.cend(); ++it) {
            if (!it.key().isEmpty())
                n->params.animated(it.key(), it.value()).setValue(frame, it.value());
        }
        if (activate > 0)
            n->params.setBase(nodekeys::ActivePattern, activate);
        if (pathEdit) {
            MaskPath path = n->path.at(double(frame));
            pathEdit(path);
            n->path.setShape(frame, path);
        }
        if (movedPoint) {
            MaskPath path = n->path.at(double(frame));
            if (movedPoint->first < path.size()) {
                path[movedPoint->first].x = movedPoint->second.x();
                path[movedPoint->first].y = movedPoint->second.y();
                n->path.setShape(frame, path);
            }
        }
    });
}

void CompViewerOverlay::editPath(
    const QString& label, const std::function<void(CompNode&, int64_t)>& edit)
{
    const quint64 id = m_session->currentNode();
    const int64_t frame = m_session->compFrame();
    const CompNode* node = m_session->composition().node(id);
    if (!node)
        return;
    m_session->beginGesture(tr("%1 %2").arg(label, node->name));
    m_session->modifyLive([&](Composition& comp) {
        if (CompNode* n = comp.node(id))
            edit(*n, frame);
    });
    m_session->endGesture();
}

void CompViewerOverlay::mouseDoubleClickEvent(QMouseEvent* event)
{
    int index = -1;
    const std::optional<State> s = state();
    if (s && s->keys.kind == compadapter::ViewerControl::Puppet && m_session
        && handleAt(event->pos(), &index) == Handle::Point) {
        setSelectedPoint(index);
        update();
        QMenu menu(this);
        QAction* remove = menu.addAction(tr("Delete Pin"));
        if (menu.exec(event->globalPos()) == remove) {
            QKeyEvent key(QEvent::KeyPress, Qt::Key_Delete, Qt::NoModifier);
            keyPressEvent(&key);
        }
        return;
    }
    if (!s || !s->showBez || !m_session || event->button() != Qt::LeftButton) {
        event->ignore();
        return;
    }
    const Handle h = handleAt(event->position(), &index);
    if (h == Handle::Point) {
        // Smooth <-> corner: a smooth point gets Catmull-Rom tangents, a corner none.
        setSelectedPoint(index);
        editPath(tr("Smooth Point"), [&](CompNode& n, int64_t frame) {
            MaskPath path = n.path.at(double(frame));
            if (index >= path.size())
                return;
            if (path[index].smooth) {
                path[index].inX = path[index].inY = path[index].outX = path[index].outY = 0;
                path[index].smooth = false;
            } else {
                autoSmooth(path, index, s->bezClosed);
            }
            n.path.setShape(frame, path);
        });
    } else if (h == Handle::Segment) {
        double t = 0.5;
        const int seg = segmentAt(*s, event->position(), &t);
        if (seg < 0) {
            event->ignore();
            return;
        }
        editPath(tr("Add Point"), [&](CompNode& n, int64_t frame) {
            MaskData m;
            m.path = n.path;
            m.shape = MaskShape::Bezier;
            m.closed = s->bezClosed;
            const qsizetype at = insertPathPoint(m, seg, t);
            // The new point may snap to a nearby edge (Roto Assist).
            if (s->roto && m_snapSource && at >= 0) {
                const QImage img = m_snapSource();
                const QRectF pr = m_surface->pictureRect();
                if (!img.isNull() && pr.width() > 0) {
                    const double f = img.width() / pr.width();
                    const QPointF w = pointToWidget(*s, m.path.shapes[0][at].pos());
                    const QPointF imgPos((w.x() - pr.left()) * f, (w.y() - pr.top()) * f);
                    if (const auto snapped = roto::snapToEdge(img, imgPos, 12.0)) {
                        const QPointF target(
                            pr.left() + snapped->x() / f, pr.top() + snapped->y() / f);
                        const double k = s->size * pixelScale();
                        const QPointF local
                            = rotation(s->angleDeg).inverted().map(target - toWidget(s->centre))
                            / k;
                        m.path.forEachShape([&](MaskPath& sp) {
                            sp[at].x = local.x();
                            sp[at].y = local.y();
                        });
                    }
                }
            }
            n.path = m.path;
            setSelectedPoint(int(at));
            (void)frame;
        });
    } else {
        event->ignore();
        return;
    }
    event->accept();
}

bool CompViewerOverlay::followPoint(int index, quint64 sourceId)
{
    if (!m_session)
        return false;
    const quint64 id = m_session->currentNode();
    const int64_t frame = m_session->compFrame();
    const QSizeF frameSize(m_session->frameSize());
    const CompNode* source = m_session->composition().node(sourceId);
    return m_session->edit(
        tr("Follow %1").arg(source ? source->name : QString()), [=](Composition& c) {
            CompNode* t = c.node(id);
            const CompNode* s = c.node(sourceId);
            return t && s && tracking::followPoints(*t, {index}, *s, frame, frameSize);
        });
}

void CompViewerOverlay::contextMenuEvent(QContextMenuEvent* event)
{
    int index = -1;
    const std::optional<State> s = state();
    if (s && s->planarNode && !s->locked && m_session) {
        const Handle h = handleAt(event->pos(), &index);
        const int shape = h == Handle::Point ? index - int(s->points.size()) : -1;
        if (h != Handle::Segment && shape < 0) {
            event->ignore();
            return;
        }
        QMenu menu(this);
        QAction* add = nullptr;
        QAction* remove = nullptr;
        if (shape >= 0) {
            if (!selectedShapePoints().contains(shape))
                setShapeSelection(*s, {shape});
            const qsizetype count = selectedShapePoints().size();
            remove = menu.addAction(count > 1 ? tr("Delete Points") : tr("Delete Point"));
            remove->setEnabled(s->shapePoints.size() - count >= 3);
        } else {
            add = menu.addAction(tr("Add Point"));
        }
        const QAction* chosen = menu.exec(event->globalPos());
        if (chosen && chosen == remove) {
            deleteShapePoints();
        } else if (chosen && chosen == add) {
            m_session->beginGesture(tr("Add Point"));
            const int added = insertShapePoint(index, event->pos());
            m_session->endGesture();
            if (const std::optional<State> now = state(); now && added >= 0)
                setShapeSelection(*now, {added});
        }
        return;
    }
    if (!s || !s->showBez || !m_session || handleAt(event->pos(), &index) != Handle::Point) {
        event->ignore();
        return;
    }
    setSelectedPoint(index);
    update();
    QMenu menu(this);
    QAction* smooth
        = menu.addAction(s->bez[index].smooth ? tr("Corner Point") : tr("Smooth Point"));
    QAction* remove = menu.addAction(tr("Delete Point"));
    remove->setEnabled(s->bez.size() > (s->bezClosed ? 3 : 2));
    QMenu* follow = menu.addMenu(tr("Follow Track"));
    const std::vector<quint64> sources = tracking::trackSources(m_session->composition());
    for (const quint64 src : sources) {
        if (const CompNode* n = m_session->composition().node(src))
            follow->addAction(n->name)->setData(qulonglong(src));
    }
    follow->setEnabled(!sources.empty());
    QAction* chosen = menu.exec(event->globalPos());
    if (!chosen)
        return;
    if (chosen == smooth) {
        QMouseEvent dc(QEvent::MouseButtonDblClick, QPointF(event->pos()), event->globalPos(),
            Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
        mouseDoubleClickEvent(&dc);
    } else if (chosen == remove) {
        QKeyEvent key(QEvent::KeyPress, Qt::Key_Delete, Qt::NoModifier);
        keyPressEvent(&key);
    } else if (chosen->data().isValid()) {
        followPoint(index, chosen->data().toULongLong());
    }
}

void CompViewerOverlay::wheelEvent(QWheelEvent* event)
{
    // B-spline mask: the wheel over a point changes its weight (how hard it pulls the curve).
    int point = -1;
    const CompNode* node
        = m_session ? m_session->composition().node(m_session->currentNode()) : nullptr;
    if (!node || node->type != nodetypes::BSplineMask || m_drag != Handle::None
        || handleAt(event->position(), &point) != Handle::Point || point < 0
        || event->angleDelta().y() == 0) {
        event->ignore();
        return;
    }
    const double factor = std::pow(1.15, event->angleDelta().y() / 120.0);
    const quint64 id = node->id;
    const int64_t frame = m_session->compFrame();
    m_session->beginGesture(tr("Point Weight %1").arg(node->name));
    m_session->modifyLive([&](Composition& comp) {
        CompNode* n = comp.node(id);
        if (!n)
            return;
        MaskPath path = n->path.at(double(frame));
        if (point < path.size()) {
            path[point].weight = std::clamp(path[point].weight * factor, 0.05, 20.0);
            n->path.setShape(frame, path);
        }
    });
    m_session->endGesture();
    event->accept();
}

void CompViewerOverlay::mouseReleaseEvent(QMouseEvent* event)
{
    if (m_ofxDrag && m_session) {
        (void)ofxPen(int(ofx::OverlayEvent::PenUp), event->position());
        m_ofxDrag = 0;
        m_session->endGesture();
        event->accept();
        return;
    }
    if (m_pointNode && m_session) {
        stopPointing();
        event->accept();
        return;
    }
    if (m_shapeBox && m_session) {
        const QRectF box = QRectF(*m_shapeBox, event->position()).normalized();
        m_shapeBox.reset();
        if (const std::optional<State> s = state()) {
            QSet<int> selected = event->modifiers() & (Qt::ShiftModifier | Qt::ControlModifier)
                ? selectedShapePoints()
                : QSet<int>();
            for (int i = 0; i < s->shapePoints.size(); ++i) {
                if (box.contains(toWidget(s->shapePoints[i])))
                    selected.insert(i);
            }
            setShapeSelection(*s, selected);
        }
        update();
        event->accept();
        return;
    }
    if (m_boxStart && m_session) {
        const bool add = event->modifiers() & (Qt::ShiftModifier | Qt::ControlModifier);
        QSet<int> selected = add ? m_session->trackSelection() : QSet<int>();
        const QRectF box = QRectF(*m_boxStart, event->position()).normalized();
        const std::vector<TrackPoint> points = trackPoints();
        if (box.width() < 4 && box.height() < 4) {
            // A click: the nearest point, taken out again when it was selected.
            const TrackPoint* best = nullptr;
            for (const TrackPoint& t : points) {
                if (QLineF(t.pos, event->position()).length() < 9
                    && (!best || QLineF(t.pos, event->position()).length() < QLineF(best->pos, event->position()).length()))
                    best = &t;
            }
            if (best && !selected.remove(best->id))
                selected.insert(best->id);
        } else {
            for (const TrackPoint& t : points) {
                if (box.contains(t.pos))
                    selected.insert(t.id);
            }
        }
        m_boxStart.reset();
        m_session->setTrackSelection(selected);
        update();
        event->accept();
        return;
    }
    if (m_painting) {
        paintEnd(event->position());
        event->accept();
        return;
    }
    if (m_drag == Handle::None) {
        event->ignore();
        return;
    }
    m_altDown = event->modifiers().testFlag(Qt::AltModifier);
    m_shiftDown = event->modifiers().testFlag(Qt::ShiftModifier);
    applyDrag(event->position());
    m_drag = Handle::None;
    m_pressState.reset();
    if (m_session)
        m_session->endGesture();
}

void CompViewerOverlay::keyPressEvent(QKeyEvent* event)
{
    if (m_ofxDrag && m_session && event->key() == Qt::Key_Escape) {
        m_ofxDrag = 0;
        m_session->cancelGesture();
        event->accept();
        return;
    }
    if (ofxKey(int(ofx::OverlayEvent::KeyDown), *event)) {
        event->accept();
        return;
    }
    if (m_pointNode && m_session && event->key() == Qt::Key_Escape) {
        m_pointNode = 0;
        m_session->cancelGesture();
        event->accept();
        return;
    }
    if (cameraNode() && !m_session->trackSelection().isEmpty()) {
        if (event->key() == Qt::Key_Delete || event->key() == Qt::Key_Backspace) {
            const quint64 id = m_session->currentNode();
            const QSet<int> gone = m_session->trackSelection();
            m_session->edit(tr("Delete Track Points"), [id, gone](Composition& comp) {
                return camtrack::deleteTracks(comp, id, gone);
            });
            m_session->setTrackSelection({});
            event->accept();
            return;
        }
        if (event->key() == Qt::Key_Escape) {
            m_session->setTrackSelection({});
            event->accept();
            return;
        }
    }
    if (m_drawing) {
        if (event->key() == Qt::Key_Escape) {
            stopDrawing();
            if (m_session)
                m_session->endDrawPolygon();
        } else if (event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter) {
            finishDrawing();
        } else if (event->key() == Qt::Key_Backspace || event->key() == Qt::Key_Delete) {
            if (!m_drawPoints.isEmpty())
                m_drawPoints.removeLast();
            update();
        } else {
            QWidget::keyPressEvent(event);
            return;
        }
        event->accept();
        return;
    }
    if (m_drag == Handle::None && !selectedShapePoints().isEmpty()) {
        if (event->key() == Qt::Key_Delete || event->key() == Qt::Key_Backspace) {
            deleteShapePoints();
            event->accept();
            return;
        }
        if (event->key() == Qt::Key_Escape) {
            m_shapeSel.clear();
            update();
            event->accept();
            return;
        }
    }
    if ((event->key() == Qt::Key_Delete || event->key() == Qt::Key_Backspace) && m_session
        && m_drag == Handle::None && m_selPoint >= 0) {
        const std::optional<State> s = state();
        if (s && s->keys.kind == compadapter::ViewerControl::Puppet && !s->locked
            && s->pinSlots.contains(m_selPoint)) {
            const quint64 id = m_session->currentNode();
            const int pin = m_selPoint;
            m_session->edit(tr("Delete Pin"), [id, pin](Composition& c) {
                CompNode* n = c.node(id);
                return n && render::compmath::removePuppetPin(*n, pin);
            });
            setSelectedPoint(-1);
            event->accept();
            return;
        }
        if (s && s->keys.kind == compadapter::ViewerControl::Polygon && !s->locked
            && m_selPoint < s->points.size()) {
            const int index = m_selPoint;
            if (s->points.size() > 3) {
                editPath(tr("Delete Point"),
                    [index](CompNode& n, int64_t) { (void)compops::removePolygonPoint(n, index); });
                setSelectedPoint(-1);
            }
            event->accept();
            return;
        }
    }
    if ((event->key() == Qt::Key_Delete || event->key() == Qt::Key_Backspace) && m_session
        && m_drag == Handle::None && m_selPoint >= 0) {
        const std::optional<State> s = state();
        const int index = m_selPoint;
        const qsizetype minimum = s && s->bezClosed ? 3 : 2;
        if (s && s->showBez && !s->locked && s->bez.size() > minimum && index < s->bez.size()) {
            editPath(tr("Delete Point"), [&](CompNode& n, int64_t) {
                MaskData m;
                m.path = n.path;
                m.shape = MaskShape::Bezier;
                removePathPoint(m, index);
                n.path = m.path;
            });
            setSelectedPoint(-1);
            event->accept();
            return;
        }
    }
    if (event->key() == Qt::Key_Escape && m_painting && m_session) {
        // Cancel the stroke: abandon the open edit, so the node is back as it was and no
        // undo step is left.
        m_painting = false;
        m_session->cancelGesture();
        event->accept();
        return;
    }
    if (event->key() == Qt::Key_Escape && m_drag != Handle::None && m_pressState) {
        // Cancel: put the values from the press back, then close the (now empty) gesture.
        const QPointF press = m_pressPos;
        applyDrag(press);
        m_drag = Handle::None;
        m_pressState.reset();
        if (m_session)
            m_session->endGesture();
        return;
    }
    QWidget::keyPressEvent(event);
}

void CompViewerOverlay::tabletEvent(QTabletEvent* event)
{
    if (!hasMouseTracking() || !m_session) {
        event->ignore();
        return;
    }
    const QPointF pos = event->position();
    m_hover = pos;
    m_hovering = true;
    const double pressure = std::clamp(event->pressure(), 0.0, 1.0);
    if (event->type() == QEvent::TabletPress && event->button() == Qt::LeftButton) {
        paintBegin(pos, std::max(0.05, pressure), event->modifiers().testFlag(Qt::AltModifier));
    } else if (event->type() == QEvent::TabletMove && m_painting) {
        paintMove(pos, pressure);
    } else if (event->type() == QEvent::TabletRelease && m_painting) {
        paintEnd(pos, pressure);
    }
    event->accept();
}

void CompViewerOverlay::leaveEvent(QEvent* event)
{
    m_hovering = false;
    update();
    QWidget::leaveEvent(event);
}

bool CompViewerOverlay::paintBegin(QPointF pos, double pressure, bool alt)
{
    const std::optional<State> s = state();
    if (!s || s->keys.kind != compadapter::ViewerControl::Paint || s->locked || !m_session
        || m_painting)
        return false;
    const QRectF pic = m_surface->pictureRect();
    if (pic.isEmpty())
        return false;
    const quint64 id = m_session->currentNode();
    const CompNode* node = m_session->composition().node(id);
    if (!node)
        return false;
    if (alt) {
        // Alt-click: the Clone source. The next stroke's first point makes the offset from it.
        m_cloneSource = toNormalised(pos);
        m_cloneArmed = true;
        update();
        return true;
    }
    const int64_t frame = m_session->compFrame();
    const QPointF start = toNormalised(pos);
    m_session->beginGesture(tr("Paint Stroke %1").arg(node->name));
    const std::optional<QPointF> source = m_cloneArmed ? m_cloneSource : std::nullopt;
    m_session->modifyLive([&](Composition& comp) {
        CompNode* n = comp.node(id);
        if (!n)
            return;
        if (source) {
            n->params.setBase(nodekeys::CloneOffsetX, source->x() - start.x());
            n->params.setBase(nodekeys::CloneOffsetY, source->y() - start.y());
        }
        kk::paint::Stroke stroke = kk::paint::newStroke(n->params, frame);
        stroke.points.append({float(start.x()), float(start.y()), float(pressure)});
        QVector<kk::paint::Stroke> strokes = kk::paint::strokesOf(n->params);
        strokes.append(stroke);
        kk::paint::setStrokes(n->params, strokes);
    });
    m_cloneArmed = false;
    m_painting = true;
    return true;
}

void CompViewerOverlay::paintAppend(QPointF pos, double pressure)
{
    const quint64 id = m_session->currentNode();
    const QPointF p = toNormalised(pos);
    m_session->modifyLive([&](Composition& comp) {
        CompNode* n = comp.node(id);
        if (!n)
            return;
        QVector<kk::paint::Stroke> strokes = kk::paint::strokesOf(n->params);
        if (strokes.isEmpty())
            return;
        strokes.last().points.append({float(p.x()), float(p.y()), float(pressure)});
        kk::paint::setStrokes(n->params, strokes);
    });
}

void CompViewerOverlay::paintMove(QPointF pos, double pressure)
{
    if (!m_painting || !m_session)
        return;
    paintAppend(pos, pressure);
}

void CompViewerOverlay::paintEnd(QPointF pos, double pressure)
{
    if (!m_painting || !m_session)
        return;
    paintAppend(pos, pressure);
    m_painting = false;
    m_session->endGesture();
}

bool CompViewerOverlay::beginDrawing()
{
    const std::optional<State> s = state();
    if (!s
        || (s->keys.kind != compadapter::ViewerControl::Polygon && !s->planarNode)
        || s->locked || m_drawing
        || m_drag != Handle::None)
        return false;
    m_drawing = true;
    m_drawNode = m_session->currentNode();
    m_drawPoints.clear();
    setSelectedPoint(-1);
    refresh();
    setFocus(Qt::OtherFocusReason);
    return true;
}

void CompViewerOverlay::drawClick(QPointF pos, bool shift)
{
    const std::optional<State> s = state();
    if (!s)
        return;
    if (m_drawPoints.size() > 2
        && length(pointToWidget(*s, m_drawPoints[0]) - pos) <= kHandleHitPx) {
        finishDrawing();
        return;
    }
    std::optional<QPointF> local = toLocal(*s, pos);
    if (!local)
        return;
    if (shift && !m_drawPoints.isEmpty())
        local = compops::constrainToAngles(m_drawPoints.last(), *local);
    m_drawPoints.append(*local);
    update();
}

void CompViewerOverlay::finishDrawing()
{
    if (!m_drawing || !m_session)
        return;
    if (m_drawPoints.size() < 3) {
        update(); // not a shape yet: keep drawing
        return;
    }
    const quint64 id = m_session->currentNode();
    const QVector<QPointF> points = m_drawPoints;
    if (const std::optional<State> s = state(); s && s->planarNode) {
        tracking::PlanarLayer layer;
        for (const QPointF& local : points)
            layer.points.append(toNormalised(pointToWidget(*s, local)));
        layer.refFrame = m_session->compFrame();
        m_session->edit(tr("Draw Shape"), [id, layer](Composition& c) {
            CompNode* n = c.node(id);
            if (!n || n->locked)
                return false;
            tracking::PlanarLayers layers = tracking::decodeLayers(
                n->params.staticValue(nodekeys::PlanarLayerList, QString()).toString());
            tracking::PlanarLayer added = layer;
            added.name = tr("Shape %1").arg(layers.size() + 1);
            layers.prepend(added);
            n->params.setStatic(nodekeys::PlanarLayerList, tracking::encodeLayers(layers));
            n->params.setBase(nodekeys::PlanarActiveLayer, 0);
            return true;
        });
        stopDrawing();
        m_session->endDrawPolygon();
        return;
    }
    m_session->edit(tr("Draw Polygon"), [id, points](Composition& c) {
        CompNode* n = c.node(id);
        if (!n || n->locked)
            return false;
        compops::setPolygonPoints(*n, points);
        return true;
    });
    stopDrawing();
    m_session->endDrawPolygon();
}

void CompViewerOverlay::stopDrawing()
{
    m_drawing = false;
    m_drawPoints.clear();
    refresh();
}

void CompViewerOverlay::paintDrawn(QPainter& p, const State& s0)
{
    const State* s = &s0;
    const auto stroke = [&p](const QPainterPath& path) {
        p.setBrush(Qt::NoBrush);
        p.setPen(QPen(QColor(0, 0, 0, 160), 3.0));
        p.drawPath(path);
        p.setPen(QPen(QColor(255, 255, 255), 1.0));
        p.drawPath(path);
    };
    const auto handle = [&p](QPointF w) {
        p.setPen(QPen(QColor(0, 0, 0, 160), 1.0));
        p.setBrush(QColor(255, 255, 255));
        p.drawRect(QRectF(w.x() - kHandleSizePx / 2, w.y() - kHandleSizePx / 2, kHandleSizePx,
            kHandleSizePx));
    };
    QPainterPath drawn;
    for (int i = 0; i < m_drawPoints.size(); ++i) {
        const QPointF w = pointToWidget(*s, m_drawPoints[i]);
        i == 0 ? drawn.moveTo(w) : drawn.lineTo(w);
    }
    if (!m_drawPoints.isEmpty() && m_hovering) {
        QPointF to = m_hover;
        if (QGuiApplication::keyboardModifiers().testFlag(Qt::ShiftModifier)) {
            if (const auto local = toLocal(*s, m_hover))
                to = pointToWidget(*s, compops::constrainToAngles(m_drawPoints.last(), *local));
        }
        drawn.lineTo(to);
    }
    stroke(drawn);
    for (const QPointF& pt : m_drawPoints)
        handle(pointToWidget(*s, pt));
    if (m_drawPoints.size() > 2 && m_hovering
        && length(pointToWidget(*s, m_drawPoints[0]) - m_hover) <= kHandleHitPx) {
        p.setPen(QPen(QColor(255, 255, 255), 1.5));
        p.setBrush(Qt::NoBrush);
        p.drawEllipse(pointToWidget(*s, m_drawPoints[0]), kHandleSizePx, kHandleSizePx);
    }
}

int CompViewerOverlay::selectedPinAt(const State& s) const
{
    return int(s.pinSlots.indexOf(m_selPoint));
}

void CompViewerOverlay::paintPuppet(QPainter& p, const State& s)
{
    const SchemeColors& sc = schemeColors();
    const CompNode* n = m_session->composition().node(m_session->currentNode());
    const QSizeF frame = m_session->frameSize();
    if (n && !s.locked && !frame.isEmpty()
        && n->params.staticValue(nodekeys::PuppetShowMesh, true).toBool()) {
        const render::compmath::PuppetWarp warp = render::compmath::puppetWarp(
            n->params, double(m_session->compFrame()), frame, true);
        if (warp.deformer) {
            const puppet::Mesh& mesh = warp.deformer->mesh();
            QVector<QPointF> at;
            at.reserve(qsizetype(warp.deformed.size()));
            for (const QPointF& v : warp.deformed)
                at.append(toWidget(QPointF(v.x() / frame.width(), 1 - v.y() / frame.height())));
            QVector<QLineF> lines;
            lines.reserve(qsizetype(mesh.triangles.size()));
            for (size_t t = 0; t + 2 < mesh.triangles.size(); t += 3) {
                for (int k = 0; k < 3; ++k) {
                    const int a = mesh.triangles[t + size_t(k)],
                              b = mesh.triangles[t + size_t((k + 1) % 3)];
                    if (a < b) // the other triangle of an inner edge draws it the other way round
                        lines.append(QLineF(at[a], at[b]));
                }
            }
            p.setRenderHint(QPainter::Antialiasing, false);
            p.setPen(QPen(QColor(255, 255, 255, 70), 0));
            p.drawLines(lines);
            p.setRenderHint(QPainter::Antialiasing);
        }
    }
    const int sel = selectedPinAt(s);
    for (int i = 0; i < s.points.size(); ++i) {
        const QPointF w = toWidget(s.points[i]);
        p.setBrush(Qt::NoBrush);
        p.setPen(QPen(QColor(0, 0, 0, 160), 3.5));
        p.drawEllipse(w, kHandleSizePx / 2 + 1, kHandleSizePx / 2 + 1);
        p.setBrush(i == sel ? QBrush(sc.selection) : QBrush(QColor(255, 255, 255)));
        p.setPen(QPen(QColor(255, 255, 255), 1.5));
        p.drawEllipse(w, kHandleSizePx / 2 + 1, kHandleSizePx / 2 + 1);
    }
    if (sel >= 0 && !s.locked) {
        const QPointF w = toWidget(s.points[sel]);
        const QPointF knob = w + rotation(s.pinAngles[sel]).map(QPointF(0, -kKnobDistancePx));
        p.setPen(QPen(QColor(0, 0, 0, 160), 3.0));
        p.drawLine(w, knob);
        p.setPen(QPen(QColor(255, 255, 255), 1.0));
        p.drawLine(w, knob);
        p.setPen(QPen(QColor(0, 0, 0, 160), 1.0));
        p.setBrush(QColor(255, 255, 255));
        p.drawEllipse(knob, 4.0, 4.0);
    }
}

bool CompViewerOverlay::addPinAt(QPointF pos)
{
    const std::optional<State> s = state();
    if (!s || s->keys.kind != compadapter::ViewerControl::Puppet || s->locked || !m_session
        || !QRectF(m_surface->pictureRect()).contains(pos))
        return false;
    const quint64 id = m_session->currentNode();
    const CompNode* n = m_session->composition().node(id);
    if (!n)
        return false;
    QString outline;
    const bool first = s->pinSlots.isEmpty()
        && n->params.staticValue(nodekeys::PuppetOutline, QString()).toString().isEmpty();
    if (first && m_outlineSource)
        outline = m_outlineSource(id);
    const int64_t frame = m_session->compFrame();
    const QSizeF size = m_session->frameSize();
    const QPointF at = toNormalised(pos);
    int slot = -1;
    m_session->beginGesture(tr("Add Pin"));
    m_session->modifyLive([&](Composition& c) {
        if (CompNode* node = c.node(id)) {
            if (!outline.isEmpty())
                node->params.setStatic(nodekeys::PuppetOutline, outline);
            slot = render::compmath::addPuppetPin(*node, frame, at, size);
        }
    });
    if (slot < 0) {
        m_session->cancelGesture();
        return false;
    }
    setSelectedPoint(slot);
    m_drag = Handle::Point;
    m_dragPoint = slot;
    m_pressPos = pos;
    m_pressState = state();
    update();
    return true;
}

} // namespace kk
