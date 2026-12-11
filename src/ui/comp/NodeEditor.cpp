// SPDX-License-Identifier: GPL-3.0-or-later
// NodeEditor implementation: view maths, hit testing, mouse / key gestures, drag and drop.
// Painting is in NodeEditorPaint.cpp.
#include "ui/comp/NodeEditor.h"

#include "core/CompGroups.h"
#include "core/MacroFiles.h"

#include "core/CompOps.h"
#include "core/NodeRegistry.h"
#include "ui/common/ActionRegistry.h"
#include "ui/common/DragMime.h"
#include "ui/common/StyleTokens.h"
#include "ui/comp/CompNodeOps.h"
#include "ui/comp/CompSession.h"

#include <QAction>
#include <QApplication>
#include <QColorDialog>
#include <QDir>
#include <QHelpEvent>
#include <QContextMenuEvent>
#include <QDrag>
#include <QKeyEvent>
#include <QLineEdit>
#include <QMenu>
#include <QMimeData>
#include <QMouseEvent>
#include <QIcon>
#include <QPixmap>
#include <QPlainTextEdit>
#include <QSet>
#include <QToolTip>
#include <QWheelEvent>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <limits>
#include <utility>

namespace kk {

namespace {

bool isFindKey(const QKeyEvent* e)
{
    return e->key() == Qt::Key_F && (e->modifiers() & ~Qt::KeypadModifier) == Qt::ControlModifier;
}

/// Ctrl+G groups the selected nodes, Ctrl+Shift+G ungroups (panel-local, spec 120).
bool isGroupKey(const QKeyEvent* e)
{
    return e->key() == Qt::Key_G && (e->modifiers() & ~Qt::KeypadModifier) == Qt::ControlModifier;
}

bool isUngroupKey(const QKeyEvent* e)
{
    return e->key() == Qt::Key_G
        && (e->modifiers() & ~Qt::KeypadModifier) == (Qt::ControlModifier | Qt::ShiftModifier);
}

bool isPasteSettingsKey(const QKeyEvent* e)
{
    return e->key() == Qt::Key_V
        && (e->modifiers() & ~Qt::KeypadModifier) == (Qt::ControlModifier | Qt::ShiftModifier);
}

/// Port hit radius in pixels (at least; grows with the zoom).
constexpr double kPortHitPx = 7.0;
/// Distance (pixels) within which a click hits a link.
constexpr double kLinkHitPx = 6.0;
/// Samples per link curve for hit testing (cheap, exact enough at 6 px tolerance).
constexpr int kCurveSamples = 20;
/// Wheel zoom: factor per 120 eighths of a degree (one notch).
constexpr double kWheelZoomStep = 1.2;
/// Tile pictures: at most one round of renders per interval, collected by polling.
constexpr int kThumbIntervalMs = 400;
constexpr int kThumbPollMs = 50;
constexpr int kThumbHeightPx = 64;
constexpr int kThumbsPerRound = 6;
/// Preset colours of Set Color (name, colour).
struct ColorPreset
{
    const char* name;
    const char* hex;
};
constexpr ColorPreset kColorPresets[] = {{"Red", "#a63a3a"}, {"Orange", "#b3702d"},
    {"Yellow", "#a89a2f"}, {"Green", "#3f8f4e"}, {"Teal", "#2f8f8f"}, {"Blue", "#3a62a8"},
    {"Purple", "#7a4aa8"}, {"Pink", "#a84a86"}, {"Gray", "#6a6a6a"}};
/// Margin around the graph after Fit, in grid units.
constexpr double kFitMargin = 1.0;

QPointF bezier(QPointF a, QPointF b, QPointF c, QPointF d, double t)
{
    const double u = 1.0 - t;
    return u * u * u * a + 3 * u * u * t * b + 3 * u * t * t * c + t * t * t * d;
}

double distanceToSegment(QPointF p, QPointF a, QPointF b)
{
    const QPointF ab = b - a;
    const double len2 = QPointF::dotProduct(ab, ab);
    const double t = len2 > 0 ? std::clamp(QPointF::dotProduct(p - a, ab) / len2, 0.0, 1.0) : 0.0;
    const QPointF q = a + t * ab;
    return std::hypot(p.x() - q.x(), p.y() - q.y());
}

} // namespace

double NodeEditor::unitPx()
{
    return style::resolveLook() ? kUnitPx : kOldUnitPx;
}

double NodeEditor::tileHeightPx()
{
    return style::resolveLook() ? kTileHeightPx : kOldTileHeightPx;
}

NodeEditor::NodeEditor(CompSession* session, ActionRegistry* actions, QWidget* parent)
    : QWidget(parent)
    , m_session(session)
    , m_actions(actions)
{
    setObjectName(QStringLiteral("NodeEditor"));
    new CompNodeOps(this, session, actions); // the keys of Vim mode (spec 83)
    setProperty("kkNodeEditor", true); // Edit > Cut / Copy / Paste / Delete / Select All
    setFocusPolicy(Qt::StrongFocus);
    setMouseTracking(true);
    setAcceptDrops(true);
    // No WA_OpaquePaintEvent (issue 66): Qt clears the dirty area itself before paintEvent(), so
    // a partial repaint (rounded differently at 125 % on Wayland) can never keep old tile or
    // link pixels, whatever the paint code draws.
    setMinimumSize(200, 120);
    m_thumbTimer.setSingleShot(true);
    m_thumbTimer.setInterval(kThumbIntervalMs);
    connect(&m_thumbTimer, &QTimer::timeout, this, [this] { refreshTilePictures(); });
    m_thumbPoll.setInterval(kThumbPollMs);
    connect(&m_thumbPoll, &QTimer::timeout, this, [this] { collectTilePictures(); });
    connect(session, &CompSession::compositionChanged, this, [this] {
        update();
        scheduleTilePictures();
    });
    connect(session, &CompSession::selectionChanged, this, qOverload<>(&QWidget::update));
    connect(session, &CompSession::nodeAdded, this, [this](quint64 id) { ensureNodeVisible(id); });
    connect(session, &CompSession::viewersChanged, this, qOverload<>(&QWidget::update));
    connect(session, &CompSession::clipChanged, this, [this] {
        commitRename(false);
        commitNoteEdit(false);
        const Composition& c = m_session->composition();
        if (c.nodes.isEmpty())
            return;
        if (c.viewZoom > 0 && (c.viewCentre != QPointF() || c.viewZoom != 1.0))
            setView(c.viewCentre, c.viewZoom);
        else
            fitToView();
    });
}

// ---- View ----

void NodeEditor::setView(QPointF centre, double zoom)
{
    zoom = std::clamp(zoom, kMinZoom, kMaxZoom);
    if (centre == m_centre && zoom == m_zoom)
        return;
    m_centre = centre;
    m_zoom = zoom;
    if (m_session)
        m_session->setViewState(m_centre, m_zoom);
    emit viewChanged(m_centre, m_zoom);
    update();
}

void NodeEditor::zoomAt(QPointF anchor, double factor)
{
    const QPointF before = toGrid(anchor);
    const double zoom = std::clamp(m_zoom * factor, kMinZoom, kMaxZoom);
    // Keep `before` under the anchor: centre = before - (anchor - widgetCentre) / newScale.
    const QPointF offset = (anchor - QRectF(rect()).center()) / (unitPx() * zoom);
    setView(before - offset, zoom);
}

void NodeEditor::fitToView()
{
    if (!m_session)
        return;
    const Composition& c = m_session->composition();
    QRectF bounds;
    for (const CompNode& n : c.nodes)
        bounds |= QRectF(n.position, QSizeF(kTileWidth, 1.0));
    for (const CompNote& n : c.notes)
        bounds |= QRectF(n.position, n.size);
    if (bounds.isNull()) {
        setView(QPointF(), 1.0);
        return;
    }
    bounds.adjust(-kFitMargin, -kFitMargin, kFitMargin, kFitMargin);
    const double zx = width() / (bounds.width() * unitPx());
    const double zy = height() / (bounds.height() * unitPx());
    setView(bounds.center(), std::min({zx, zy, 1.0}));
}

void NodeEditor::ensureNodeVisible(quint64 nodeId)
{
    if (!m_session || width() <= 0)
        return;
    const CompNode* n = m_session->composition().node(nodeId);
    if (!n)
        return;
    const double scale = unitPx() * m_zoom;
    const QRectF visible(
        m_centre - QPointF(width(), height()) / (2 * scale), QSizeF(width(), height()) / scale);
    const QRectF tile(n->position, QSizeF(kTileWidth, 1.0));
    const QRectF inner = visible.adjusted(0.5, 0.5, -0.5, -0.5);
    if (inner.contains(tile))
        return;
    QPointF centre = m_centre;
    if (tile.left() < inner.left())
        centre.rx() -= inner.left() - tile.left();
    else if (tile.right() > inner.right())
        centre.rx() += tile.right() - inner.right();
    if (tile.top() < inner.top())
        centre.ry() -= inner.top() - tile.top();
    else if (tile.bottom() > inner.bottom())
        centre.ry() += tile.bottom() - inner.bottom();
    setView(centre, m_zoom);
}

QPointF NodeEditor::toGrid(QPointF widgetPos) const
{
    return m_centre + (widgetPos - QRectF(rect()).center()) / (unitPx() * m_zoom);
}

QPointF NodeEditor::fromGrid(QPointF gridPos) const
{
    return QRectF(rect()).center() + (gridPos - m_centre) * (unitPx() * m_zoom);
}

QPointF NodeEditor::pastePosition() const
{
    const QPoint local = mapFromGlobal(QCursor::pos());
    return rect().contains(local) ? toGrid(local) : m_centre;
}

// ---- Geometry ----

bool NodeEditor::isMoving(quint64 nodeId) const
{
    if (m_drag != Drag::Move || !m_session)
        return false;
    const QVector<quint64>& selected = m_session->selectedNodes();
    if (selected.contains(nodeId))
        return true;
    // The members of a moving group, and the nodes under a moving underlay, go with it.
    const Composition& c = m_session->composition();
    const CompNode* n = c.node(nodeId);
    if (!n)
        return false;
    for (quint64 g = n->group; g != 0;) {
        if (selected.contains(g))
            return true;
        const CompNode* parent = c.node(g);
        g = parent ? parent->group : 0;
    }
    for (const CompNote& note : c.notes) {
        if (note.underlay && m_session->selectedNotes().contains(note.id)
            && QRectF(note.position, note.size).contains(n->position + QPointF(1.7, 0.5)))
            return true;
    }
    return false;
}

bool NodeEditor::isHidden(const CompNode& node) const
{
    return m_session && compgroups::hiddenBy(m_session->composition(), node) != nullptr;
}

QRectF NodeEditor::groupFrame(const CompNode& group) const
{
    const Composition& c = m_session->composition();
    QRectF bounds;
    for (const CompNode& n : c.nodes) {
        if (n.group != group.id || n.id == group.id)
            continue;
        bounds |= tileRect(n);
    }
    if (bounds.isNull())
        return QRectF(fromGrid(livePosition(group)),
            QSizeF(kTileWidth * unitPx(), tileHeightPx()) * m_zoom);
    const double s = unitPx() * m_zoom;
    return bounds.adjusted(-0.5 * s, -1.4 * s, 0.5 * s, 0.5 * s);
}

QPointF NodeEditor::livePosition(const CompNode& node) const
{
    return isMoving(node.id) ? node.position + m_moveDelta : node.position;
}

QRectF NodeEditor::tileRect(const CompNode& node) const
{
    const double s = unitPx() * m_zoom;
    if (m_session) {
        if (const CompNode* hidden = compgroups::hiddenBy(m_session->composition(), node))
            return tileRect(*hidden);
        if (compgroups::isGroup(node) && !node.collapsed) {
            const QRectF frame = groupFrame(node);
            return QRectF(frame.topLeft(), QSizeF(frame.width(), 0.9 * s));
        }
    }
    return QRectF(fromGrid(livePosition(node)), QSizeF(kTileWidth * s, tileHeightPx() * m_zoom));
}

bool NodeEditor::isTopPort(const compadapter::NodeTypeInfo& info, const QString& port)
{
    return port != info.mainInput();
}

QPointF NodeEditor::inputPos(const CompNode& node, const QString& port) const
{
    const compadapter::NodeTypeInfo* info = compadapter::nodeType(node.type);
    if (!info || info->inputIndex(port) < 0)
        return {};
    const QRectF r = tileRect(node);
    const int side = inputSide(node, port);
    if (side == 0)
        return QPointF(r.left(), r.center().y());
    // Top / bottom edge: the inputs on that edge spread evenly, ordered by where their sources
    // sit (left to right, so links do not cross); free inputs after them in descriptor order.
    const auto sourceX = [this, &node](const QString& id) {
        const NodeLink link = node.inputs.value(id);
        const CompNode* source = m_session && link.isConnected()
            ? m_session->composition().node(link.nodeId)
            : nullptr;
        return source ? outputPos(*source).x() : std::numeric_limits<double>::max();
    };
    QVector<std::pair<double, QString>> onEdge;
    for (const compadapter::PortInfo& p : info->inputs) {
        if (inputSide(node, p.id) == side)
            onEdge.append({sourceX(p.id), p.id});
    }
    std::stable_sort(onEdge.begin(), onEdge.end(),
        [](const auto& a, const auto& b) { return a.first < b.first; });
    int index = 0;
    for (int i = 0; i < onEdge.size(); ++i) {
        if (onEdge[i].second == port)
            index = i;
    }
    const int count = int(onEdge.size());
    return QPointF(
        r.left() + r.width() * (index + 1) / (count + 1), side > 0 ? r.bottom() : r.top());
}

int NodeEditor::inputSide(const CompNode& node, const QString& port) const
{
    const compadapter::NodeTypeInfo* info = compadapter::nodeType(node.type);
    if (!info || info->inputIndex(port) < 0)
        return 0;
    const bool main = !isTopPort(*info, port);
    const NodeLink link = node.inputs.value(port);
    const CompNode* source
        = m_session && link.isConnected() ? m_session->composition().node(link.nodeId) : nullptr;
    if (!source || source->id == node.id)
        return main ? 0 : -1;
    const QRectF r = tileRect(node);
    const QPointF s = outputPos(*source);
    if (main) {
        // The usual left-to-right flow keeps the left edge; a source above or below and to
        // the right comes in across the top / bottom instead of looping back.
        if (s.x() <= r.left() + r.width() * 0.25)
            return 0;
        return s.y() <= r.center().y() ? -1 : 1;
    }
    return s.y() > r.bottom() + r.height() * 0.5 ? 1 : -1;
}

QPointF NodeEditor::outputPos(const CompNode& node) const
{
    const QRectF r = tileRect(node);
    return QPointF(r.right(), r.center().y());
}

void NodeEditor::linkCurve(QPointF from, QPointF to, int side, QPointF& c1, QPointF& c2)
{
    const double dx = std::max(30.0, std::abs(to.x() - from.x()) * 0.5);
    c1 = from + QPointF(dx, 0);
    if (side != 0) {
        // Across the top / bottom edge; a short lead-in when the source is about level, so
        // a neighbour's link does not loop high over the tile.
        const double dy = std::max(16.0, std::abs(to.y() - from.y()) * 0.5);
        c2 = to + QPointF(0, side * dy);
    } else {
        c2 = to - QPointF(dx, 0);
    }
}

NodeEditor::Hit NodeEditor::linkAt(QPointF pos, quint64 exclude) const
{
    Hit best;
    if (!m_session)
        return best;
    const Composition& c = m_session->composition();
    double bestDist = kLinkHitPx;
    for (const CompNode& to : c.nodes) {
        const compadapter::NodeTypeInfo* info = compadapter::nodeType(to.type);
        if (!info)
            continue;
        for (auto it = to.inputs.cbegin(); it != to.inputs.cend(); ++it) {
            const CompNode* from = c.node(it->nodeId);
            if (!from || (exclude && (to.id == exclude || from->id == exclude)))
                continue;
            if (const CompNode* g = compgroups::hiddenBy(c, to); g && g == compgroups::hiddenBy(c, *from))
                continue; // both inside one collapsed group: not drawn
            const QPointF a = outputPos(*from), d = inputPos(to, it.key());
            QRectF box = QRectF(a, d).normalized().adjusted(-60, -60, 60, 60);
            if (!box.contains(pos))
                continue; // cheap reject before sampling the curve
            QPointF b, cc;
            linkCurve(a, d, inputSide(to, it.key()), b, cc);
            QPointF prev = a;
            for (int i = 1; i <= kCurveSamples; ++i) {
                const QPointF q = bezier(a, b, cc, d, double(i) / kCurveSamples);
                const double dist = distanceToSegment(pos, prev, q);
                if (dist < bestDist) {
                    bestDist = dist;
                    best = Hit {Hit::Kind::Link, to.id, it.key(), 0};
                }
                prev = q;
            }
        }
    }
    return best;
}

NodeEditor::Hit NodeEditor::hitTest(QPointF pos) const
{
    if (!m_session)
        return {};
    const Composition& c = m_session->composition();
    const double portR = std::max(kPortHitPx, 0.25 * unitPx() * m_zoom);
    // Tiles drawn last are on top: search backwards.
    for (auto it = c.nodes.crbegin(); it != c.nodes.crend(); ++it) {
        const CompNode& n = *it;
        if (isHidden(n))
            continue;
        const QRectF r = tileRect(n);
        if (!r.adjusted(-portR, -portR, portR, portR).contains(pos))
            continue;
        const compadapter::NodeTypeInfo* info = compadapter::nodeType(n.type);
        if (info) {
            for (const compadapter::PortInfo& p : info->inputs) {
                const QPointF d = inputPos(n, p.id) - pos;
                if (std::hypot(d.x(), d.y()) <= portR)
                    return Hit {Hit::Kind::Input, n.id, p.id, 0};
            }
            if (info->outputCount > 0) {
                const QPointF d = outputPos(n) - pos;
                if (std::hypot(d.x(), d.y()) <= portR)
                    return Hit {Hit::Kind::Output, n.id, {}, 0};
            }
        }
        if (r.contains(pos))
            return Hit {Hit::Kind::Tile, n.id, {}, 0};
    }
    for (auto it = c.notes.crbegin(); it != c.notes.crend(); ++it) {
        const double s = unitPx() * m_zoom;
        const QPointF p = m_drag == Drag::Move && m_session->selectedNotes().contains(it->id)
            ? it->position + m_moveDelta
            : it->position;
        // An underlay is grabbed by its title strip only: the nodes on it stay clickable.
        const QSizeF size = it->underlay ? QSizeF(it->size.width(), 0.9) : it->size;
        if (QRectF(fromGrid(p), size * s).contains(pos))
            return Hit {Hit::Kind::Note, 0, {}, it->id};
    }
    return linkAt(pos);
}

NodeEditor::Hit NodeEditor::insertTarget() const
{
    if (m_drag != Drag::Move || !m_session || m_session->selectedNodes().size() != 1
        || !m_session->selectedNotes().isEmpty())
        return {};
    const Composition& c = m_session->composition();
    const CompNode* n = c.node(m_session->selectedNodes().first());
    const compadapter::NodeTypeInfo* info = n ? compadapter::nodeType(n->type) : nullptr;
    if (!info || info->outputCount == 0 || info->mainInput().isEmpty())
        return {};
    // A connected tile is inserted only with Shift held (it leaves its place, spec 93.1).
    if (!m_moveShift) {
        if (n->inputs.value(info->mainInput()).isConnected())
            return {};
        for (const CompNode& other : c.nodes)
            for (const NodeLink& l : other.inputs)
                if (l.nodeId == n->id)
                    return {}; // its output is in use
    }
    return linkAt(tileRect(*n).center(), n->id);
}

// ---- Keys ----

QString NodeEditor::actionForKey(const QKeyEvent* event) const
{
    if (!m_actions || event->key() == 0 || event->key() == Qt::Key_unknown)
        return {};
    // Number pad digits count as the digits (View in Left / Right Viewer).
    const Qt::KeyboardModifiers mods = event->modifiers() & ~Qt::KeypadModifier;
    const QKeySequence seq(QKeyCombination(mods, Qt::Key(event->key())));
    for (const QString& id : m_actions->menuEntries(QStringLiteral("comp"))) {
        if (!m_actions->contains(id))
            continue;
        const QAction* a = m_actions->action(id);
        if (!a->isEnabled())
            continue;
        for (const QKeySequence& k : a->shortcuts())
            if (k == seq)
                return id;
    }
    return {};
}

bool NodeEditor::event(QEvent* event)
{
    if (event->type() == QEvent::ToolTip) {
        auto* help = static_cast<QHelpEvent*>(event);
        const QString text = m_drag == Drag::None ? tooltipAt(help->pos()) : QString();
        if (text.isEmpty()) {
            QToolTip::hideText();
            event->ignore();
        } else {
            QToolTip::showText(help->globalPos(), text, this);
        }
        return true;
    }
    if (event->type() == QEvent::ShortcutOverride) {
        auto* key = static_cast<QKeyEvent*>(event);
        // Find (Ctrl+F) and Paste Settings (Ctrl+Shift+V) belong to the editor only while it
        // has the focus; a key the keymap gives to a comp command stays that command's.
        if (actionForKey(key).isEmpty()
            && (isFindKey(key) || isPasteSettingsKey(key) || isGroupKey(key) || isUngroupKey(key))) {
            event->accept();
            return true;
        }
        // Space pans while held (and plays / stops on a plain tap, see keyReleaseEvent()).
        if ((key->key() == Qt::Key_Space && key->modifiers() == Qt::NoModifier)
            || (key->key() == Qt::Key_Escape && m_drag != Drag::None)
            || !actionForKey(key).isEmpty()) {
            event->accept();
            return true;
        }
    }
    return QWidget::event(event);
}

void NodeEditor::keyPressEvent(QKeyEvent* event)
{
    if (event->key() == Qt::Key_Space && event->modifiers() == Qt::NoModifier) {
        if (!event->isAutoRepeat()) {
            m_spaceHeld = true;
            m_spacePanned = false;
            setCursor(Qt::OpenHandCursor);
        }
        return;
    }
    if (event->key() == Qt::Key_Escape) {
        if (m_drag != Drag::None) {
            m_moveDelta = {};
            setDrag(Drag::None);
            update();
        }
        commitRename(false);
        commitNoteEdit(false);
        return;
    }
    const QString id = actionForKey(event);
    if (!id.isEmpty()) {
        m_actions->action(id)->trigger();
        return;
    }
    if (isFindKey(event)) {
        startFind();
        return;
    }
    if (isPasteSettingsKey(event)) {
        if (m_session)
            m_session->pasteSettings();
        return;
    }
    if (isGroupKey(event)) {
        if (m_session)
            m_session->groupSelection();
        return;
    }
    if (isUngroupKey(event)) {
        if (m_session)
            m_session->ungroupSelection();
        return;
    }
    QWidget::keyPressEvent(event);
}

void NodeEditor::keyReleaseEvent(QKeyEvent* event)
{
    if (event->key() == Qt::Key_Space && !event->isAutoRepeat()) {
        const bool tap = m_spaceHeld && !m_spacePanned && m_drag != Drag::Pan;
        m_spaceHeld = false;
        unsetCursor();
        if (m_drag == Drag::Pan)
            setDrag(Drag::None);
        // A tap without panning is the transport's Space (play / stop), as everywhere else.
        if (tap && m_actions && m_actions->contains(QStringLiteral("transport.play_pause")))
            m_actions->action(QStringLiteral("transport.play_pause"))->trigger();
        return;
    }
    QWidget::keyReleaseEvent(event);
}

void NodeEditor::focusOutEvent(QFocusEvent* event)
{
    m_spaceHeld = false;
    QWidget::focusOutEvent(event);
}

// ---- Mouse ----

void NodeEditor::setDrag(Drag drag)
{
    m_drag = drag;
    if (drag == Drag::None) {
        m_moveDelta = {};
        m_linkSource = 0;
        m_moveShift = false;
        m_pendingToggle = false;
    }
}

void NodeEditor::mousePressEvent(QMouseEvent* event)
{
    setFocus(Qt::MouseFocusReason);
    commitRename(true);
    commitNoteEdit(true);
    m_pressPos = m_mousePos = event->position();
    m_pressMods = event->modifiers();
    m_pressNode = m_pressNote = 0;
    m_pressPort.clear();
    if (!m_session || !m_session->clipId())
        return;
    if (event->button() == Qt::MiddleButton || (event->button() == Qt::LeftButton && m_spaceHeld)) {
        setDrag(Drag::Pan);
        m_spacePanned = true;
        setCursor(Qt::ClosedHandCursor);
        return;
    }
    if (event->button() != Qt::LeftButton)
        return;
    const Hit hit = hitTest(m_pressPos);
    const bool toggle = m_pressMods & (Qt::ControlModifier | Qt::ShiftModifier);
    const Composition& comp = m_session->composition();
    switch (hit.kind) {
    case Hit::Kind::Output:
        m_pressNode = hit.node;
        setDrag(Drag::Connect);
        return;
    case Hit::Kind::Input: {
        m_pressNode = hit.node;
        m_pressPort = hit.port;
        const CompNode* n = comp.node(hit.node);
        const NodeLink link = n ? n->inputs.value(hit.port) : NodeLink {};
        if (link.isConnected()) {
            m_linkSource = link.nodeId;
            setDrag(Drag::Reconnect);
        } else {
            setDrag(Drag::ConnectReverse);
        }
        update();
        return;
    }
    case Hit::Kind::Tile: {
        m_pressNode = hit.node;
        QVector<quint64> nodes = m_session->selectedNodes();
        QVector<quint64> notes = m_session->selectedNotes();
        const bool shiftOnly = m_pressMods.testFlag(Qt::ShiftModifier)
            && !m_pressMods.testFlag(Qt::ControlModifier);
        if (toggle && shiftOnly && nodes.contains(hit.node)) {
            // Shift on a selected tile: it may be dragged (Shift-drag onto a link inserts it);
            // a plain click without moving deselects it on release.
            m_pendingToggle = true;
        } else if (toggle) {
            if (nodes.contains(hit.node))
                nodes.removeAll(hit.node);
            else
                nodes.append(hit.node);
        } else if (!nodes.contains(hit.node)) {
            nodes = {hit.node};
            notes.clear();
        }
        m_session->setSelection(nodes, notes, hit.node);
        const bool pending = nodes.contains(hit.node);
        setDrag(pending ? Drag::Pending : Drag::None);
        if (!pending)
            m_pendingToggle = false;
        return;
    }
    case Hit::Kind::Note: {
        m_pressNote = hit.note;
        QVector<quint64> nodes = m_session->selectedNodes();
        QVector<quint64> notes = m_session->selectedNotes();
        if (toggle) {
            if (notes.contains(hit.note))
                notes.removeAll(hit.note);
            else
                notes.append(hit.note);
        } else if (!notes.contains(hit.note)) {
            notes = {hit.note};
            nodes.clear();
        }
        m_session->setSelection(nodes, notes, m_session->currentNode());
        setDrag(notes.contains(hit.note) ? Drag::Pending : Drag::None);
        return;
    }
    case Hit::Kind::Link:
        if (m_pressMods.testFlag(Qt::ShiftModifier) && !m_pressMods.testFlag(Qt::ControlModifier)) {
            m_pressNode = hit.node;
            m_pressPort = hit.port;
            setDrag(Drag::CutLink);
            update();
            return;
        }
        [[fallthrough]];
    case Hit::Kind::None:
        setDrag(Drag::Box);
        update();
        return;
    }
}

void NodeEditor::mouseMoveEvent(QMouseEvent* event)
{
    const QPointF pos = event->position();
    const QPointF last = m_mousePos;
    m_mousePos = pos;
    const double scale = unitPx() * m_zoom;
    switch (m_drag) {
    case Drag::None:
        return;
    case Drag::Pan:
        setView(m_centre - (pos - last) / scale, m_zoom);
        return;
    case Drag::Pending:
        if ((pos - m_pressPos).manhattanLength() < QApplication::startDragDistance())
            return;
        setDrag(Drag::Move);
        [[fallthrough]];
    case Drag::Move:
        m_moveShift = event->modifiers().testFlag(Qt::ShiftModifier);
        // Out of the editor with a node: hand it to the viewers as a drag (spec 42b).
        if (m_pressNode && !rect().contains(pos.toPoint())) {
            const quint64 node = m_pressNode;
            setDrag(Drag::None);
            update();
            startNodeDrag(node);
            return;
        }
        m_moveDelta = (pos - m_pressPos) / scale;
        update();
        return;
    default:
        update();
        return;
    }
}

void NodeEditor::mouseReleaseEvent(QMouseEvent* event)
{
    const QPointF pos = event->position();
    m_mousePos = pos;
    if (!m_session)
        return;
    switch (m_drag) {
    case Drag::Pan:
        setCursor(m_spaceHeld ? Qt::OpenHandCursor : Qt::ArrowCursor);
        if (!m_spaceHeld)
            unsetCursor();
        break;
    case Drag::Pending:
        if (m_pendingToggle) {
            QVector<quint64> nodes = m_session->selectedNodes();
            nodes.removeAll(m_pressNode);
            m_session->setSelection(nodes, m_session->selectedNotes());
            break;
        }
        // A plain click on a node of a multiple selection selects only that node.
        if (!(m_pressMods & (Qt::ControlModifier | Qt::ShiftModifier))) {
            if (m_pressNode)
                m_session->setSelection({m_pressNode}, {}, m_pressNode);
            else if (m_pressNote)
                m_session->setSelection({}, {m_pressNote});
        }
        break;
    case Drag::Move: {
        const Hit target = insertTarget();
        const QPointF delta = m_moveDelta;
        setDrag(Drag::None); // paint the stored positions from here on
        if (!delta.isNull())
            m_session->moveSelection(delta, target.node, target.port);
        break;
    }
    case Drag::Box:
        finishBox(m_pressMods);
        break;
    case Drag::CutLink:
        // Shift-drag on a link pulls it off both its ends (spec 93.8).
        if ((pos - m_pressPos).manhattanLength() >= QApplication::startDragDistance())
            m_session->disconnectInput(m_pressNode, m_pressPort);
        break;
    case Drag::Connect:
    case Drag::ConnectReverse:
    case Drag::Reconnect:
        finishConnect(pos);
        break;
    case Drag::None:
        break;
    }
    setDrag(Drag::None);
    update();
}

void NodeEditor::mouseDoubleClickEvent(QMouseEvent* event)
{
    const Hit hit = hitTest(event->position());
    if (hit.kind == Hit::Kind::Note) {
        startNoteEdit(hit.note);
        return;
    }
    if (hit.kind == Hit::Kind::Tile) {
        // A group opens and closes with a double-click, other nodes rename.
        const CompNode* n = m_session ? m_session->composition().node(hit.node) : nullptr;
        if (n && compgroups::isGroup(*n))
            m_session->toggleGroupCollapsed(hit.node);
        else
            startRename(hit.node);
        return;
    }
    QWidget::mouseDoubleClickEvent(event);
}

void NodeEditor::wheelEvent(QWheelEvent* event)
{
    const int delta = event->angleDelta().y();
    if (delta == 0)
        return;
    const double factor = std::pow(kWheelZoomStep, delta / 120.0);
    if (!m_wheelZoom)
        m_wheelZoom = new smoothmotion::SmoothZoom(
            this, [this](QPointF anchor, double f) { zoomAt(anchor, f); });
    m_wheelZoom->zoomBy(event->position(), factor); // eased; ends where an instant zoom ends
    event->accept();
}

void NodeEditor::finishBox(Qt::KeyboardModifiers mods)
{
    const QRectF box = QRectF(m_pressPos, m_mousePos).normalized();
    const bool add = mods & (Qt::ControlModifier | Qt::ShiftModifier);
    QVector<quint64> nodes = add ? m_session->selectedNodes() : QVector<quint64> {};
    QVector<quint64> notes = add ? m_session->selectedNotes() : QVector<quint64> {};
    const Composition& c = m_session->composition();
    const double s = unitPx() * m_zoom;
    if (box.width() >= 2 || box.height() >= 2) {
        for (const CompNode& n : c.nodes)
            if (!isHidden(n) && box.intersects(tileRect(n)) && !nodes.contains(n.id))
                nodes.append(n.id);
        for (const CompNote& n : c.notes)
            if (box.intersects(QRectF(fromGrid(n.position), n.size * s)) && !notes.contains(n.id))
                notes.append(n.id);
    }
    m_session->setSelection(nodes, notes, nodes.isEmpty() ? 0 : nodes.last());
}

void NodeEditor::finishConnect(QPointF pos)
{
    const Hit hit = hitTest(pos);
    const Composition& c = m_session->composition();
    // The input of a tile that a link dropped on it should take: the main input when free,
    // else the first free one, else the main input.
    // The input of a tile that a link dropped on it should take: for a mask source the first
    // free mask input; else the main input when free, else the first free one, else the main.
    const quint64 sourceId = m_drag == Drag::Reconnect ? m_linkSource : m_pressNode;
    const CompNode* source = c.node(sourceId);
    const compadapter::NodeTypeInfo* sourceInfo
        = source ? compadapter::nodeType(source->type) : nullptr;
    const bool maskSource = sourceInfo && sourceInfo->outputKind == PortKind::Mask;
    auto inputForTile = [&c, maskSource](quint64 nodeId) -> QString {
        const CompNode* n = c.node(nodeId);
        const compadapter::NodeTypeInfo* info = n ? compadapter::nodeType(n->type) : nullptr;
        if (!info || info->inputs.isEmpty())
            return {};
        if (maskSource) {
            for (const compadapter::PortInfo& p : info->inputs)
                if (p.kind == PortKind::Mask && !n->inputs.value(p.id).isConnected())
                    return p.id;
        }
        const QString main = info->mainInput();
        if (!main.isEmpty() && !n->inputs.value(main).isConnected())
            return main;
        // A picture dropped on a tile whose main input is taken goes to its Foreground (a
        // Tracker's picture that follows the track, spec 263) before any other free input; the
        // tracking source and the masks are only taken by a drop on their own port.
        for (const compadapter::PortInfo& p : info->inputs)
            if (p.id == nodeports::Foreground && !n->inputs.value(p.id).isConnected())
                return p.id;
        for (const compadapter::PortInfo& p : info->inputs)
            if (p.kind != PortKind::Mask && !n->inputs.value(p.id).isConnected()
                && !(n->type == nodetypes::Tracker && p.id == nodeports::Source))
                return p.id;
        return main.isEmpty() ? info->inputs.first().id : main;
    };
    switch (m_drag) {
    case Drag::Connect: {
        quint64 to = 0;
        QString port;
        if (hit.kind == Hit::Kind::Output && hit.node != m_pressNode) {
            // Dropped on another node's output: a Merge combines the two (Fusion).
            const quint64 fg = m_pressNode;
            const quint64 bg = hit.node;
            quint64 merge = 0;
            if (m_session->edit(tr("Merge"), [&](Composition& g) {
                    merge = compops::mergeOnto(g, fg, bg);
                    return merge != 0;
                }))
                m_session->setSelection({merge}, {}, merge);
            return;
        }
        if (hit.kind == Hit::Kind::Input) {
            to = hit.node;
            port = hit.port;
        } else if (hit.kind == Hit::Kind::Tile) {
            to = hit.node;
            port = inputForTile(to);
        }
        if (to && !port.isEmpty())
            m_session->connectNodes(m_pressNode, to, port);
        return;
    }
    case Drag::ConnectReverse:
        if ((hit.kind == Hit::Kind::Output || hit.kind == Hit::Kind::Tile)
            && hit.node != m_pressNode)
            m_session->connectNodes(hit.node, m_pressNode, m_pressPort);
        return;
    case Drag::Reconnect: {
        const quint64 oldTo = m_pressNode;
        const QString oldPort = m_pressPort;
        const quint64 source = m_linkSource;
        quint64 to = 0;
        QString port;
        if (hit.kind == Hit::Kind::Input) {
            to = hit.node;
            port = hit.port;
        } else if (hit.kind == Hit::Kind::Tile && hit.node != oldTo) {
            to = hit.node;
            port = inputForTile(to);
        }
        if (to == oldTo && port == oldPort)
            return; // dropped back where it was
        if (to && !port.isEmpty()) {
            m_session->edit(tr("Connect"), [&](Composition& g) {
                compadapter::disconnectInput(g, oldTo, oldPort);
                return compadapter::connectNodes(g, source, 0, to, port);
            });
        } else {
            m_session->disconnectInput(oldTo, oldPort);
        }
        return;
    }
    default:
        return;
    }
}

void NodeEditor::startNodeDrag(quint64 nodeId)
{
    auto* mime = new QMimeData;
    mime->setData(QLatin1String(mime::CompNode), QByteArray::number(nodeId));
    auto* drag = new QDrag(this);
    drag->setMimeData(mime);
    drag->exec(Qt::CopyAction);
}

// ---- Context menu ----

QMenu* NodeEditor::buildContextMenu(QPointF pos, QWidget* parent)
{
    auto* menu = new QMenu(parent);
    menu->setObjectName(QStringLiteral("NodeEditorMenu"));
    if (!m_session || !m_session->clipId() || !m_actions)
        return menu;
    auto add = [this, menu](const char* id) {
        if (m_actions->contains(QLatin1String(id)))
            menu->addAction(m_actions->action(QLatin1String(id)));
    };
    const Hit hit = hitTest(pos);
    if (hit.kind == Hit::Kind::Tile || hit.kind == Hit::Kind::Input
        || hit.kind == Hit::Kind::Output) {
        if (!m_session->selectedNodes().contains(hit.node))
            m_session->setSelection({hit.node}, {}, hit.node);
        const CompNode* n = m_session->composition().node(hit.node);
        if (n && m_actions->contains(QStringLiteral("comp.pass_through"))) {
            m_actions->action(QStringLiteral("comp.pass_through"))->setChecked(!n->enabled);
            m_actions->action(QStringLiteral("comp.lock"))->setChecked(n->locked);
        }
        add("comp.view_left");
        add("comp.view_right");
        menu->addSeparator();
        add("comp.rename");
        add("comp.pass_through");
        add("comp.lock");
        add("comp.swap_inputs");
        menu->addSeparator();
        if (n)
            addNodeMenuItems(menu, *n);
        addGroupMenuItems(menu, n);
        menu->addSeparator();
        add("comp.cut");
        add("comp.copy");
        add("comp.duplicate");
        if (m_session->canPasteSettings())
            menu->addAction(tr("Paste Settings\tCtrl+Shift+V"), this,
                [this] { m_session->pasteSettings(); });
        add("comp.delete");
        return menu;
    }
    if (hit.kind == Hit::Kind::Note) {
        menu->addAction(tr("Edit Note"), this, [this, id = hit.note] { startNoteEdit(id); });
        if (!m_session->selectedNotes().contains(hit.note))
            m_session->setSelection({}, {hit.note});
        add("comp.delete");
        return menu;
    }
    // Background: add any node here.
    QMenu* addMenu = menu->addMenu(tr("Add Node"));
    addMenu->setObjectName(QStringLiteral("AddNodeMenu"));
    // The folders are long: the search (Shift+Space) is the first entry.
    if (m_actions && m_actions->contains(QStringLiteral("comp.select_node"))) {
        addMenu->addAction(m_actions->action(QStringLiteral("comp.select_node")));
        addMenu->addSeparator();
    }
    const QPointF at = toGrid(pos) - QPointF(kTileWidth / 2, 0.5);
    for (const QString& category : compadapter::categories()) {
        QMenu* sub = addMenu->addMenu(category);
        // The long folders (Effects, Plugins) are grouped by subject, like Fusion's Add Tool menu.
        QHash<QString, QMenu*> groups;
        for (const QString& group : compadapter::groupsOf(category))
            groups.insert(group, sub->addMenu(group));
        for (const compadapter::NodeTypeInfo& info : compadapter::nodeTypes()) {
            if (info.category != category || info.singleton)
                continue;
            const QString type = info.type;
            QMenu* target = groups.value(info.group, sub);
            target->addAction(
                info.name, this, [this, type, at] { m_session->addNodeAt(type, at); });
        }
    }
    add("comp.select_node");
    add("comp.add_note");
    {
        QAction* underlay = menu->addAction(tr("Add Underlay"), this, [this, at = toGrid(pos)] {
            m_session->addUnderlay(QRectF(at - QPointF(4, 0.5), QSizeF(8, 5)));
        });
        underlay->setObjectName(QStringLiteral("AddUnderlayAction"));
        underlay->setToolTip(tr("A box behind nodes: the nodes on it move with it"));
        if (!QDir(macrofiles::directory()).isEmpty()) {
            QMenu* macros = menu->addMenu(tr("Insert Macro"));
            macros->setObjectName(QStringLiteral("InsertMacroMenu"));
            for (const macrofiles::Entry& e : macrofiles::list())
                macros->addAction(e.name, this, [this, path = e.path, at = toGrid(pos)] {
                    m_session->insertMacro(path, at);
                });
            if (macros->isEmpty())
                menu->removeAction(macros->menuAction());
        }
    }
    menu->addSeparator();
    add("comp.paste");
    add("comp.select_all");
    menu->addSeparator();
    add("comp.fit");
    add("comp.snap_grid");
    return menu;
}

void NodeEditor::addGroupMenuItems(QMenu* menu, const CompNode* node)
{
    if (!node)
        return;
    menu->addSeparator();
    const quint64 id = node->id;
    if (compgroups::isGroup(*node)) {
        QAction* fold = menu->addAction(node->collapsed ? tr("Expand Group") : tr("Collapse Group"),
            this, [this, id] { m_session->toggleGroupCollapsed(id); });
        fold->setObjectName(QStringLiteral("CollapseGroupAction"));
        fold->setToolTip(tr("Shows the nodes inside the group, or hides them behind one tile (double-click does the same)"));
        QAction* un = menu->addAction(tr("Ungroup\tCtrl+Shift+G"), this, [this] { m_session->ungroupSelection(); });
        un->setObjectName(QStringLiteral("UngroupAction"));
        un->setToolTip(tr("Takes the nodes out of the group"));
        QAction* mk = menu->addAction(node->macro ? tr("Edit Macro Controls...") : tr("Make Macro..."), this,
            [this, id] { emit makeMacroRequested(id); });
        mk->setObjectName(QStringLiteral("MakeMacroAction"));
        mk->setToolTip(tr("Chooses which parameters of the nodes inside the group the macro shows as its own controls"));
        QAction* save = menu->addAction(tr("Save Macro as Title..."), this, [this, id] { emit saveMacroRequested(id); });
        save->setObjectName(QStringLiteral("SaveMacroAction"));
        save->setToolTip(tr("Saves the group as a title in the Effects Library, to use on any clip"));
        return;
    }
    QAction* group = menu->addAction(tr("Group\tCtrl+G"), this, [this] { m_session->groupSelection(); });
    group->setObjectName(QStringLiteral("GroupAction"));
    group->setToolTip(tr("Puts the selected nodes in a group"));
    if (node->type != nodetypes::MediaIn && node->type != nodetypes::MediaOut) {
        QAction* inst = menu->addAction(tr("Create Instance"), this, [this, id] {
            const CompNode* n = m_session->composition().node(id);
            m_session->makeInstance(id, (n ? n->position : QPointF()) + QPointF(0.5, 1.5));
        });
        inst->setObjectName(QStringLiteral("CreateInstanceAction"));
        inst->setToolTip(tr("A copy that shares this node's settings: change the original and the copy follows"));
    }
    if (node->instanceOf != 0) {
        QAction* indep = menu->addAction(tr("Make Independent"), this, [this, id] { m_session->makeIndependent(id); });
        indep->setObjectName(QStringLiteral("MakeIndependentAction"));
        indep->setToolTip(tr("Cuts the instance loose: it keeps a copy of the settings and has its own from now on"));
    }
    QAction* under = menu->addAction(tr("Underlay Around Selection"), this, [this] { m_session->addUnderlay(); });
    under->setObjectName(QStringLiteral("UnderlayAction"));
    under->setToolTip(tr("A box behind the selected nodes: they move with it"));
}

void NodeEditor::addNodeMenuItems(QMenu* menu, const CompNode& node)
{
    // Replace Tool: types with the same input shape.
    const QStringList types = compops::replacementTypes(node.type);
    if (!types.isEmpty() && !node.locked) {
        QMenu* replace = menu->addMenu(tr("Replace With"));
        replace->setObjectName(QStringLiteral("ReplaceToolMenu"));
        for (const QString& type : types) {
            const compadapter::NodeTypeInfo* info = compadapter::nodeType(type);
            if (!info)
                continue;
            replace->addAction(info->name, this,
                [this, id = node.id, type] { m_session->replaceNode(id, type); });
        }
    }
    QMenu* colors = menu->addMenu(tr("Set Color"));
    colors->setObjectName(QStringLiteral("SetColorMenu"));
    for (const ColorPreset& preset : kColorPresets) {
        QPixmap swatch(14, 14);
        swatch.fill(QColor(QLatin1String(preset.hex)));
        colors->addAction(QIcon(swatch), tr(preset.name), this,
            [this, hex = QString::fromLatin1(preset.hex)] { m_session->setNodeColor(QColor(hex)); });
    }
    colors->addAction(tr("Other..."), this, [this] {
        const CompNode* n = m_session->composition().node(m_session->currentNode());
        const QColor c = QColorDialog::getColor(n ? n->color : QColor(), this, tr("Tile Color"));
        if (c.isValid())
            m_session->setNodeColor(c);
    });
    colors->addSeparator();
    colors->addAction(tr("Default"), this, [this] { m_session->setNodeColor(QColor()); });
    QAction* thumb = menu->addAction(tr("Tile Picture"));
    thumb->setObjectName(QStringLiteral("TilePictureAction"));
    thumb->setCheckable(true);
    thumb->setChecked(node.thumbnail);
    connect(thumb, &QAction::triggered, this,
        [this](bool on) { m_session->setNodeThumbnails(on); });
}

void NodeEditor::contextMenuEvent(QContextMenuEvent* event)
{
    QMenu* menu = buildContextMenu(event->pos(), this);
    menu->setAttribute(Qt::WA_DeleteOnClose);
    menu->popup(event->globalPos());
}

// ---- Drag and drop (Nodes library) ----

namespace {

/// Media pool items of a drag that a MediaIn node can read (spec 42b.30).
QStringList droppedPictures(const QMimeData* data, const CompSession* session)
{
    QStringList out;
    if (!session || !data->hasFormat(QLatin1String(mime::MediaItems)))
        return out;
    const QString text = QString::fromUtf8(data->data(QLatin1String(mime::MediaItems)));
    for (const QString& id : text.split(QLatin1Char('\n'), Qt::SkipEmptyParts)) {
        if (session->canReadIntoMediaIn(id))
            out.append(id);
    }
    return out;
}

} // namespace

void NodeEditor::dragEnterEvent(QDragEnterEvent* event)
{
    if (m_session && m_session->clipId()
        && (event->mimeData()->hasFormat(QLatin1String(mime::CompNodeType))
            || !droppedPictures(event->mimeData(), m_session).isEmpty()))
        event->acceptProposedAction();
    else
        event->ignore();
}

void NodeEditor::dragMoveEvent(QDragMoveEvent* event)
{
    if (!droppedPictures(event->mimeData(), m_session).isEmpty()) {
        event->acceptProposedAction(); // a new unconnected MediaIn: no link to insert into
        return;
    }
    if (!event->mimeData()->hasFormat(QLatin1String(mime::CompNodeType))) {
        event->ignore();
        return;
    }
    m_dropLink = linkAt(event->position());
    event->acceptProposedAction();
    update();
}

void NodeEditor::dragLeaveEvent(QDragLeaveEvent* event)
{
    m_dropLink = {};
    update();
    QWidget::dragLeaveEvent(event);
}

void NodeEditor::dropEvent(QDropEvent* event)
{
    // Media pool items: one unconnected MediaIn each, stacked down from the drop point (as a
    // clip dragged into Resolve's node editor), the last one selected.
    const QStringList pictures = droppedPictures(event->mimeData(), m_session);
    if (!pictures.isEmpty()) {
        m_dropLink = {};
        m_session->addMediaIns(pictures, toGrid(event->position()) - QPointF(kTileWidth / 2, 0.5));
        event->acceptProposedAction();
        setFocus();
        update();
        return;
    }
    const QString type
        = QString::fromUtf8(event->mimeData()->data(QLatin1String(mime::CompNodeType)));
    const Hit link = linkAt(event->position());
    m_dropLink = {};
    if (!m_session || type.isEmpty())
        return;
    m_session->addNodeAt(
        type, toGrid(event->position()) - QPointF(kTileWidth / 2, 0.5), link.node, link.port);
    event->acceptProposedAction();
    setFocus();
    update();
}

// ---- Inline editors ----

void NodeEditor::startRename(quint64 id)
{
    commitRename(false);
    const CompNode* n = m_session ? m_session->composition().node(id) : nullptr;
    if (!n)
        return;
    m_renameNode = id;
    m_rename = new QLineEdit(n->name, this);
    m_rename->setObjectName(QStringLiteral("NodeRenameField"));
    m_rename->setFrame(true);
    m_rename->setAlignment(Qt::AlignCenter);
    QRect r = tileRect(*n).toAlignedRect();
    r.setHeight(std::max(r.height(), m_rename->sizeHint().height()));
    r.setWidth(std::max(r.width(), 120));
    m_rename->setGeometry(r);
    m_rename->selectAll();
    m_rename->show();
    m_rename->setFocus();
    m_rename->installEventFilter(this);
    connect(m_rename, &QLineEdit::returnPressed, this, [this] { commitRename(true); });
}

void NodeEditor::commitRename(bool accept)
{
    if (!m_rename)
        return;
    QLineEdit* field = std::exchange(m_rename, nullptr);
    const QString name = field->text();
    const quint64 id = std::exchange(m_renameNode, 0);
    field->removeEventFilter(this);
    if (field->hasFocus())
        setFocus(); // keep the keys in the editor (not when focus already went elsewhere)
    field->hide();
    field->deleteLater();
    if (accept && m_session)
        m_session->renameNode(id, name);
}

void NodeEditor::startNoteEdit(quint64 id)
{
    commitNoteEdit(false);
    if (!m_session)
        return;
    const Composition& c = m_session->composition();
    const auto it = std::find_if(
        c.notes.cbegin(), c.notes.cend(), [id](const CompNote& n) { return n.id == id; });
    if (it == c.notes.cend())
        return;
    m_editNote = id;
    m_noteEdit = new QPlainTextEdit(it->text, this);
    m_noteEdit->setObjectName(QStringLiteral("NoteEditField"));
    m_noteEdit->setGeometry(
        QRectF(fromGrid(it->position), it->size * (unitPx() * m_zoom)).toAlignedRect());
    m_noteEdit->show();
    m_noteEdit->setFocus();
    m_noteEdit->installEventFilter(this);
}

void NodeEditor::commitNoteEdit(bool accept)
{
    if (!m_noteEdit)
        return;
    QPlainTextEdit* field = std::exchange(m_noteEdit, nullptr);
    const QString text = field->toPlainText();
    const quint64 id = std::exchange(m_editNote, 0);
    field->removeEventFilter(this);
    field->hide();
    field->deleteLater();
    if (accept && m_session)
        m_session->setNoteText(id, text);
}

// ---- Tooltip ----

QString NodeEditor::tooltipAt(QPointF pos) const
{
    if (!m_session)
        return {};
    const Hit hit = hitTest(pos);
    if (hit.kind != Hit::Kind::Tile)
        return {};
    const CompNode* n = m_session->composition().node(hit.node);
    if (!n)
        return {};
    const compadapter::NodeTypeInfo* info = compadapter::nodeType(n->type);
    QStringList lines {QStringLiteral("%1 (%2)").arg(n->name, info ? info->name : n->type)};
    int shown = 0;
    const int64_t frame = m_session->compFrame();
    if (info) {
        for (const ParamDescriptor& p : info->params) {
            if (shown >= 4)
                break;
            if (p.hidden)
                continue;
            QString value;
            if (p.isScalar()) {
                if (!n->params.values.contains(p.key))
                    continue;
                const double v = p.displayed(n->params.value(p.key, frame, p.def));
                value = QLocale().toString(v, 'g', 4) + (p.unit.isEmpty() ? QString() : p.unit);
            } else if (p.type == ParamType::Bool) {
                value = n->params.staticValue(p.key, p.defStatic).toBool() ? tr("On") : tr("Off");
            } else if (p.type == ParamType::Choice) {
                const QString v = n->params.staticValue(p.key, p.defStatic).toString();
                const int i = p.choices.indexOf(v);
                value = i >= 0 && i < p.choiceLabels.size() ? p.choiceLabels.at(i) : v;
            } else {
                continue;
            }
            lines << QStringLiteral("%1: %2").arg(p.label, value);
            ++shown;
        }
    }
    if (!n->enabled)
        lines << tr("Pass-through");
    if (n->locked)
        lines << tr("Locked");
    return lines.join(QLatin1Char('\n'));
}

// ---- Find ----

void NodeEditor::startFind()
{
    if (!m_session || !m_session->clipId())
        return;
    closeFind();
    m_find = new QLineEdit(this);
    m_find->setObjectName(QStringLiteral("NodeFindField"));
    m_find->setPlaceholderText(tr("Find node by name or type"));
    m_find->setClearButtonEnabled(true);
    const int w = std::min(260, std::max(120, width() - 16));
    m_find->setGeometry(8, 8, w, m_find->sizeHint().height());
    m_find->show();
    m_find->setFocus();
    m_find->installEventFilter(this);
    connect(m_find, &QLineEdit::textChanged, this, [this](const QString& text) {
        if (!text.isEmpty())
            findNodes(text);
    });
    connect(m_find, &QLineEdit::returnPressed, this, [this] {
        findNodes(m_find->text());
        closeFind();
    });
}

void NodeEditor::closeFind()
{
    if (!m_find)
        return;
    QLineEdit* field = std::exchange(m_find, nullptr);
    field->removeEventFilter(this);
    const bool hadFocus = field->hasFocus();
    field->hide();
    field->deleteLater();
    if (hadFocus)
        setFocus();
}

int NodeEditor::findNodes(const QString& text)
{
    if (!m_session || text.trimmed().isEmpty())
        return 0;
    const QString needle = text.trimmed();
    const Composition& c = m_session->composition();
    QVector<quint64> found;
    QRectF bounds;
    for (const CompNode& n : c.nodes) {
        const compadapter::NodeTypeInfo* info = compadapter::nodeType(n.type);
        if (n.name.contains(needle, Qt::CaseInsensitive)
            || (info && info->name.contains(needle, Qt::CaseInsensitive))) {
            found.append(n.id);
            bounds |= QRectF(n.position, QSizeF(kTileWidth, 1.0));
        }
    }
    m_session->setSelection(found, {}, found.isEmpty() ? 0 : found.last());
    if (!found.isEmpty()) {
        bounds.adjust(-kFitMargin, -kFitMargin, kFitMargin, kFitMargin);
        const double zx = width() / (bounds.width() * unitPx());
        const double zy = height() / (bounds.height() * unitPx());
        setView(bounds.center(), std::clamp(std::min({zx, zy, 1.0}), kMinZoom, kMaxZoom));
    }
    return int(found.size());
}

// ---- Tile pictures ----

void NodeEditor::setThumbnailSource(ThumbnailSource source)
{
    m_thumbSource = std::move(source);
    scheduleTilePictures();
}

void NodeEditor::scheduleTilePictures()
{
    if (m_thumbSource && !m_thumbTimer.isActive())
        m_thumbTimer.start();
}

int NodeEditor::refreshTilePictures()
{
    if (!m_thumbSource || !m_session || !m_session->clipId() || !m_pendingPictures.empty())
        return 0;
    const Composition& c = m_session->composition();
    const QSize frame = m_session->frameSize();
    const double aspect = frame.height() > 0 ? double(frame.width()) / frame.height() : 16.0 / 9.0;
    const QSize px(std::max(1, int(kThumbHeightPx * aspect)), kThumbHeightPx);
    const QRectF visible = rect();
    QSet<quint64> alive;
    int started = 0;
    for (const CompNode& n : c.nodes) {
        if (!n.thumbnail)
            continue;
        alive.insert(n.id);
        if (started >= kThumbsPerRound || !visible.intersects(tileRect(n)))
            continue;
        std::future<RenderedFramePtr> f = m_thumbSource(n.id, px);
        if (!f.valid())
            continue;
        m_pendingPictures.push_back({n.id, std::move(f)});
        ++started;
    }
    for (auto it = m_thumbs.begin(); it != m_thumbs.end();)
        it = alive.contains(it.key()) ? std::next(it) : m_thumbs.erase(it);
    if (started > 0)
        m_thumbPoll.start();
    return started;
}

void NodeEditor::collectTilePictures()
{
    bool changed = false;
    for (auto it = m_pendingPictures.begin(); it != m_pendingPictures.end();) {
        if (it->frame.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
            ++it;
            continue;
        }
        const RenderedFramePtr frame = it->frame.get();
        if (frame && frame->ok && !frame->image.isNull()) {
            m_thumbs.insert(it->node, frame->image);
            changed = true;
        }
        it = m_pendingPictures.erase(it);
    }
    if (m_pendingPictures.empty())
        m_thumbPoll.stop();
    if (changed)
        update();
}

bool NodeEditor::eventFilter(QObject* watched, QEvent* event)
{
    if (watched == m_find && event && event->type() == QEvent::KeyPress
        && static_cast<QKeyEvent*>(event)->key() == Qt::Key_Escape) {
        closeFind();
        return true;
    }
    if ((watched == m_rename || watched == m_noteEdit) && event) {
        if (event->type() == QEvent::KeyPress) {
            auto* key = static_cast<QKeyEvent*>(event);
            if (key->key() == Qt::Key_Escape) {
                if (watched == m_rename)
                    commitRename(false);
                else
                    commitNoteEdit(false);
                setFocus();
                return true;
            }
            if (watched == m_noteEdit
                && (key->key() == Qt::Key_Return || key->key() == Qt::Key_Enter)
                && (key->modifiers() & Qt::ControlModifier)) {
                commitNoteEdit(true);
                setFocus();
                return true;
            }
        } else if (event->type() == QEvent::FocusOut) {
            if (watched == m_rename)
                QMetaObject::invokeMethod(
                    this, [this] { commitRename(true); }, Qt::QueuedConnection);
            else
                QMetaObject::invokeMethod(
                    this, [this] { commitNoteEdit(true); }, Qt::QueuedConnection);
        }
    }
    return QWidget::eventFilter(watched, event);
}

} // namespace kk
