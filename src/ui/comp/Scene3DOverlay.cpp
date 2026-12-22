// SPDX-License-Identifier: GPL-3.0-or-later
// Scene3DOverlay implementation (spec 349, 350).
#include "ui/comp/Scene3DOverlay.h"

#include "core/NodeRegistry.h"
#include "ui/comp/CompSession.h"
#include "ui/viewer/ViewerSurface.h"

#include <QKeyEvent>
#include <QLineF>
#include <QMouseEvent>
#include <QPainter>

#include <cmath>
#include <numbers>

namespace kk {

namespace s3 = render::scene3d;
namespace g3 = render::gizmo3d;
namespace k = nodekeys;

namespace {

constexpr double kIconRadius = 10.0;

bool isFixture(const QString& type)
{
    return type == nodetypes::Camera3D || type == nodetypes::AmbientLight
        || type == nodetypes::DirectionalLight || type == nodetypes::PointLight
        || type == nodetypes::SpotLight;
}

QColor partColor(g3::Part part, bool hot)
{
    if (hot)
        return QColor(255, 220, 60);
    switch (part) {
    case g3::Part::X:
    case g3::Part::YZ:
        return QColor(232, 80, 80);
    case g3::Part::Y:
    case g3::Part::XZ:
        return QColor(100, 200, 90);
    case g3::Part::Z:
    case g3::Part::XY:
        return QColor(80, 140, 240);
    default:
        return QColor(230, 230, 230);
    }
}

} // namespace

Scene3DOverlay::Scene3DOverlay(CompSession* session, ViewerSurface* surface,
    std::function<quint64()> shown, QWidget* parent)
    : QWidget(parent)
    , m_session(session)
    , m_surface(surface)
    , m_shown(std::move(shown))
{
    setObjectName(QStringLiteral("CompScene3DOverlay"));
    setMouseTracking(true);
    setFocusPolicy(Qt::ClickFocus);
    parent->installEventFilter(this);
    setGeometry(parent->rect());
    connect(session, &CompSession::compositionChanged, this, [this] { refresh(); });
    connect(session, &CompSession::selectionChanged, this, [this] { refresh(); });
    hide();
}

void Scene3DOverlay::setMode(g3::Mode mode)
{
    m_mode = mode;
    update();
}

void Scene3DOverlay::setLocalAxes(bool local)
{
    m_local = local;
    update();
}

bool Scene3DOverlay::shows3D() const
{
    const CompNode* n = m_session->composition().node(m_shown());
    const NodeDescriptor* d = n ? NodeRegistry::instance().find(n->type) : nullptr;
    return d && d->outputKind == PortKind::Scene3D;
}

void Scene3DOverlay::refresh()
{
    const bool on = shows3D();
    if (on) {
        setGeometry(parentWidget()->rect());
        raise();
    }
    setVisible(on);
    update();
}

bool Scene3DOverlay::eventFilter(QObject* watched, QEvent* event)
{
    if (watched == parentWidget() && event->type() == QEvent::Resize)
        setGeometry(parentWidget()->rect());
    return QWidget::eventFilter(watched, event);
}

std::optional<g3::View> Scene3DOverlay::view(const s3::Scene& fixtures) const
{
    const QRectF rect(m_surface->pictureRect());
    const QSize frame = m_session->frameSize();
    if (rect.isEmpty() || frame.isEmpty())
        return std::nullopt;
    const s3::Camera camera = s3::viewerCamera(fixtures, s3::viewerOrbit());
    g3::View v;
    v.viewProj = s3::projectionMatrix(camera, double(frame.width()) / frame.height())
        * s3::viewMatrix(camera);
    v.eye = camera.model.column(3).toVector3D();
    v.forward = -camera.model.column(2).toVector3D().normalized();
    v.orthographic = camera.orthographic;
    v.rect = rect;
    return v;
}

g3::Values Scene3DOverlay::valuesOf(quint64 node) const
{
    g3::Values out;
    const CompNode* n = m_session->composition().node(node);
    const NodeDescriptor* d = n ? NodeRegistry::instance().find(n->type) : nullptr;
    if (!d)
        return out;
    const int64_t frame = m_session->compFrame();
    for (const QString& key : {k::TranslateX, k::TranslateY, k::TranslateZ, k::RotateX,
             k::RotateY, k::RotateZ, k::ScaleUniform, k::ScaleX, k::ScaleY, k::ScaleZ}) {
        if (const ParamDescriptor* p = d->param(key))
            out.insert(key, n->params.value(key, frame, p->def));
    }
    return out;
}

std::optional<Scene3DOverlay::Target> Scene3DOverlay::target() const
{
    if (!shows3D())
        return std::nullopt;
    const quint64 id = m_session->currentNode();
    const CompNode* n = m_session->composition().node(id);
    const NodeDescriptor* d = n ? NodeRegistry::instance().find(n->type) : nullptr;
    if (!d || d->outputKind != PortKind::Scene3D || n->locked || id == lookThrough())
        return std::nullopt;
    // The handles need a parameter to write: a light without a place has no move handles.
    const QString& needed = m_mode == g3::Mode::Move ? k::TranslateX
        : m_mode == g3::Mode::Rotate                 ? k::RotateX
                                                     : k::ScaleX;
    if (!d->param(needed))
        return std::nullopt;
    const int64_t frame = m_session->compFrame();
    const auto at = s3::placementOf(m_session->composition(), m_shown(), id, frame);
    if (!at)
        return std::nullopt;
    const auto v = view(s3::fixturesOf(m_session->composition(), m_shown(), frame));
    if (!v)
        return std::nullopt;
    return Target {g3::gizmoFor(*v, at->world, m_mode, m_local), *v, at->parent, id};
}

QVector<g3::Shape> Scene3DOverlay::handles() const
{
    const auto t = target();
    return t ? g3::shapesOf(t->gizmo, t->view) : QVector<g3::Shape>();
}

quint64 Scene3DOverlay::lookThrough() const
{
    const quint64 camera = s3::viewerOrbit().cameraNode;
    if (!camera || !shows3D())
        return 0;
    return s3::placementOf(m_session->composition(), m_shown(), camera, m_session->compFrame())
        ? camera
        : 0;
}

std::optional<QPointF> Scene3DOverlay::iconPos(quint64 node) const
{
    if (!shows3D() || node == lookThrough())
        return std::nullopt;
    const int64_t frame = m_session->compFrame();
    const auto at = s3::placementOf(m_session->composition(), m_shown(), node, frame);
    const auto v = view(s3::fixturesOf(m_session->composition(), m_shown(), frame));
    if (!at || !v)
        return std::nullopt;
    return v->project(at->world.column(3).toVector3D());
}

void Scene3DOverlay::paintEvent(QPaintEvent*)
{
    if (!shows3D())
        return;
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    p.setClipRect(m_surface->pictureRect());
    const int64_t frame = m_session->compFrame();
    const s3::Scene fixtures = s3::fixturesOf(m_session->composition(), m_shown(), frame);
    const auto v = view(fixtures);
    if (!v)
        return;
    const quint64 current = m_session->currentNode();
    const quint64 through = lookThrough();
    const auto icon = [&](quint64 node, const QVector3D& at, const QVector3D& direction,
                          const QColor& color, bool camera) {
        const auto c = v->project(at);
        if (!c || node == through)
            return;
        p.setPen(QPen(node == current ? QColor(255, 220, 60) : color, 1.5));
        p.setBrush(Qt::NoBrush);
        if (camera) {
            p.drawRect(QRectF(c->x() - 8, c->y() - 5, 11, 10));
            p.drawPolygon(QPolygonF {*c + QPointF(3, -2), *c + QPointF(9, -6), *c + QPointF(9, 6),
                *c + QPointF(3, 2)});
        } else {
            p.drawEllipse(*c, 4, 4);
            for (int i = 0; i < 8; ++i) {
                const double a = i * std::numbers::pi / 4;
                const QPointF d(std::cos(a), std::sin(a));
                p.drawLine(*c + d * 6, *c + d * 9);
            }
        }
        if (!direction.isNull()) {
            const auto end = v->project(at + float(v->unitsPerPixel(at) * 36) * direction);
            if (end)
                p.drawLine(*c, *end);
        }
    };
    for (const s3::Camera& c : fixtures.cameras)
        icon(c.node, c.model.column(3).toVector3D(), -c.model.column(2).toVector3D().normalized(),
            QColor(200, 200, 210), true);
    for (const s3::Light& l : fixtures.lights) {
        const bool aimed = l.type == s3::LightType::Directional || l.type == s3::LightType::Spot;
        icon(l.node, l.model.column(3).toVector3D(),
            aimed ? -l.model.column(2).toVector3D().normalized() : QVector3D(),
            QColor(240, 200, 120), false);
    }
    const auto t = target();
    if (!t)
        return;
    const g3::Part hot = m_part != g3::Part::None ? m_part : m_hover;
    for (const g3::Shape& s : g3::shapesOf(t->gizmo, t->view)) {
        const QColor color = partColor(s.part, s.part == hot);
        if (s.area) {
            QColor fill = color;
            fill.setAlpha(110);
            p.setPen(QPen(color, 1));
            p.setBrush(fill);
            p.drawPolygon(s.points);
        } else {
            p.setPen(QPen(color, s.part == hot ? 3 : 2, Qt::SolidLine, Qt::RoundCap));
            p.drawPolyline(s.points);
            if (t->gizmo.mode == g3::Mode::Rotate || s.points.size() != 2)
                continue;
            // Arrow tip (move) or box (scale) at the far end.
            const QPointF end = s.points.last();
            const QLineF line(s.points.first(), end);
            const QPointF along = (end - s.points.first()) / std::max(1.0, line.length());
            const QPointF across(-along.y(), along.x());
            p.setPen(Qt::NoPen);
            p.setBrush(color);
            if (t->gizmo.mode == g3::Mode::Move)
                p.drawPolygon(QPolygonF {end + along * 10, end + across * 5, end - across * 5});
            else
                p.drawRect(QRectF(end - QPointF(5, 5), QSizeF(10, 10)));
        }
    }
}

void Scene3DOverlay::write(quint64 node, const g3::Values& values)
{
    const int64_t frame = m_session->compFrame();
    m_session->modifyLive([&](Composition& comp) {
        CompNode* n = comp.node(node);
        if (!n)
            return;
        for (auto it = values.cbegin(); it != values.cend(); ++it)
            n->params.animated(it.key(), it.value()).setValue(frame, it.value());
    });
}

void Scene3DOverlay::mousePressEvent(QMouseEvent* event)
{
    if (event->button() != Qt::LeftButton) {
        event->ignore();
        return;
    }
    if (const auto t = target()) {
        const g3::Part part = g3::hit(g3::shapesOf(t->gizmo, t->view), event->position());
        if (part != g3::Part::None) {
            const CompNode* n = m_session->composition().node(t->node);
            const QString label = m_mode == g3::Mode::Move ? tr("Move %1")
                : m_mode == g3::Mode::Rotate               ? tr("Rotate %1")
                                                           : tr("Scale %1");
            m_part = part;
            m_drag = *t;
            m_press = event->position();
            m_start = valuesOf(t->node);
            m_touched.clear();
            m_session->beginGesture(label.arg(n->name));
            update();
            event->accept();
            return;
        }
    }
    if (shows3D()) {
        const int64_t frame = m_session->compFrame();
        const s3::Scene fixtures = s3::fixturesOf(m_session->composition(), m_shown(), frame);
        QVector<quint64> ids;
        for (const s3::Camera& c : fixtures.cameras)
            ids << c.node;
        for (const s3::Light& l : fixtures.lights)
            ids << l.node;
        for (quint64 id : std::as_const(ids)) {
            const auto at = iconPos(id);
            if (at && id != m_session->currentNode()
                && QLineF(*at, event->position()).length() <= kIconRadius) {
                m_session->setSelection({id});
                event->accept();
                return;
            }
        }
    }
    event->ignore();
}

void Scene3DOverlay::mouseMoveEvent(QMouseEvent* event)
{
    if (m_part != g3::Part::None) {
        const g3::Values changed = g3::dragged(m_drag.gizmo, m_drag.view, m_part, m_press,
            event->position(), m_start, m_drag.parent,
            event->modifiers().testFlag(Qt::ControlModifier));
        for (auto it = changed.cbegin(); it != changed.cend(); ++it)
            m_touched.insert(it.key());
        g3::Values values;
        for (const QString& key : std::as_const(m_touched))
            values.insert(key, changed.value(key, m_start.value(key)));
        write(m_drag.node, values);
        update();
        event->accept();
        return;
    }
    if (event->buttons() == Qt::NoButton) {
        const g3::Part hover = g3::hit(handles(), event->position());
        if (hover != m_hover) {
            m_hover = hover;
            update();
        }
    }
    event->ignore();
}

void Scene3DOverlay::mouseReleaseEvent(QMouseEvent* event)
{
    if (m_part != g3::Part::None && event->button() == Qt::LeftButton) {
        m_part = g3::Part::None;
        m_session->endGesture();
        update();
        event->accept();
        return;
    }
    event->ignore();
}

void Scene3DOverlay::keyPressEvent(QKeyEvent* event)
{
    if (event->key() == Qt::Key_Escape && m_part != g3::Part::None) {
        m_part = g3::Part::None;
        m_session->cancelGesture();
        update();
        return;
    }
    event->ignore();
}

void Scene3DOverlay::beginNavigate()
{
    const quint64 id = lookThrough();
    const CompNode* n = m_session->composition().node(id);
    if (!n || n->locked)
        return;
    const auto at = s3::placementOf(m_session->composition(), m_shown(), id, m_session->compFrame());
    if (!at)
        return;
    m_navNode = id;
    m_navWorld = at->world;
    m_navParent = at->parent;
    m_navStart = valuesOf(id);
    m_navDistance = m_navEndDistance = s3::viewerOrbit().distance;
    m_session->beginGesture(tr("Move %1").arg(n->name));
}

void Scene3DOverlay::navigate(g3::Navigation kind, double dx, double dy)
{
    if (!m_navNode)
        return;
    const CompNode* n = m_session->composition().node(m_navNode);
    if (!n)
        return;
    const auto [world, distance] = g3::navigated(m_navWorld, m_navDistance, kind, dx, dy,
        m_surface->pictureRect().width(),
        s3::angleOfViewOf(n->params, m_session->compFrame()));
    m_navEndDistance = distance;
    const g3::Values v = g3::cameraValues(world, m_navParent, m_navStart);
    // Only what moved gets a value (and, when animated, a key).
    g3::Values changed;
    for (auto it = v.cbegin(); it != v.cend(); ++it) {
        if (std::abs(it.value() - m_navStart.value(it.key())) > 1e-4)
            changed.insert(it.key(), it.value());
    }
    write(m_navNode, changed);
}

void Scene3DOverlay::endNavigate()
{
    if (!m_navNode)
        return;
    m_navNode = 0;
    s3::Orbit o = s3::viewerOrbit();
    o.distance = m_navEndDistance;
    s3::setViewerOrbit(o);
    m_session->endGesture();
}

} // namespace kk
