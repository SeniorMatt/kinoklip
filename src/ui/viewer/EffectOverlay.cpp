// SPDX-License-Identifier: GPL-3.0-or-later
// EffectOverlay implementation: mapping (viewer picture rect x clip transform), painting of the
// Transform / Feathered Crop effect handles, hit testing and the undoable drags.
#include "ui/viewer/EffectOverlay.h"
#include "ui/viewer/OfxOverlay.h"

#include "core/EditOps.h"
#include "core/EffectRegistry.h"
#include "core/Project.h"
#include "core/SelectionModel.h"
#include "core/ShadertoyShader.h"
#include "core/Timeline.h"
#include "core/VideoEffectKeys.h"
#include "render/TimelineEval.h"
#include "ui/common/AppContext.h"
#include "ui/common/ClipGeometry.h"
#include "ui/inspector/ParamAccess.h"
#include "ui/viewer/ViewerSurface.h"

#include <QKeyEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>

#include <algorithm>
#include <cmath>
#include <numbers>

namespace kk {

namespace {

namespace k = fxkeys;

constexpr double kHandleRadius = 4.0; ///< half size of a square handle, px
constexpr double kHitRadius = 8.0; ///< pick distance, px
constexpr double kRotateOffset = 28.0; ///< rotate handle distance beyond the top edge, px
constexpr double kRotateSnapDegrees = 15.0;

// Fixed exception, like the mask overlay: drawn over arbitrary video, so white with a black halo.
const QColor kLine(255, 255, 255, 235);
const QColor kHalo(0, 0, 0, 150);
const QColor kFeather(255, 255, 255, 140);

double len(QPointF d)
{
    return std::sqrt(d.x() * d.x() + d.y() * d.y());
}

double scalar(const ParamSet& p, const QString& key, int64_t local, double def)
{
    return p.value(key, local, def);
}

} // namespace

EffectOverlay::EffectOverlay(AppContext& ctx, ViewerSurface* surface)
    : QWidget(surface->widget())
    , m_ctx(ctx)
    , m_surface(surface)
{
    setObjectName(QStringLiteral("EffectOverlay"));
    setAttribute(Qt::WA_TranslucentBackground);
    setAttribute(Qt::WA_NoSystemBackground);
    setMouseTracking(true);
    surface->widget()->installEventFilter(this);
    setGeometry(surface->widget()->rect());
    Timeline* timeline = ctx.project->timeline();
    connect(timeline, &Timeline::changed, this, &EffectOverlay::refresh);
    connect(timeline, &Timeline::playheadChanged, this, &EffectOverlay::refresh);
    if (ctx.selection) {
        connect(ctx.selection, &SelectionModel::changed, this, &EffectOverlay::refresh);
        connect(ctx.selection, &SelectionModel::activeEffectChanged, this, &EffectOverlay::refresh);
    }
    refresh();
}

EffectOverlay::~EffectOverlay()
{
    if (m_gesture)
        finishGesture();
}

std::optional<EffectOverlay::View> EffectOverlay::view() const
{
    if (!m_ctx.selection || m_ctx.selection->activeEffect() == 0)
        return std::nullopt;
    const quint64 clipId = m_ctx.selection->currentClip();
    const TimelineData& data = m_ctx.project->timeline()->data();
    const auto loc = clipId ? editops::findClip(data, clipId) : std::nullopt;
    if (!loc || loc->track.type != TrackType::Video)
        return std::nullopt;
    const ClipData& clip = data.track(loc->track)->clips[size_t(loc->clipIndex)];
    const EffectInstance* effect = nullptr;
    for (const EffectInstance& fx : clip.effects) {
        if (fx.id == m_ctx.selection->activeEffect())
            effect = &fx;
    }
    if (!effect || !effect->enabled)
        return std::nullopt;
    const bool transform = effect->type == QLatin1String(fxid::Transform);
    const bool crop = effect->type == QLatin1String(fxid::FeatheredCrop);
    const bool shader = effect->type == QLatin1String(fxid::Shadertoy);
    QVector<QPair<const ParamDescriptor*, const ParamDescriptor*>> points;
    if (const EffectDescriptor* desc = EffectRegistry::instance().find(effect->type);
        desc && !desc->plugin.isEmpty()) {
        for (qsizetype i = 0; i + 1 < desc->params.size(); ++i) {
            if (desc->params[i].pointAxis == 1)
                points.emplace_back(&desc->params[i], &desc->params[i + 1]);
        }
    }
    const bool ofx = OfxOverlay::hasOverlay(effect->type);
    if (!transform && !crop && !shader && !ofx && points.isEmpty())
        return std::nullopt;
    const int64_t playhead = m_ctx.project->timeline()->playhead();
    if (!clip.contains(playhead))
        return std::nullopt;
    const QRect pic = m_surface->pictureRect();
    if (pic.isEmpty() || data.width <= 0 || data.height <= 0)
        return std::nullopt;
    View v;
    v.clip = &clip;
    v.effect = effect;
    v.crop = crop;
    v.shader = shader;
    v.ofx = ofx;
    v.points = points;
    v.local = clip.localFrame(playhead);
    v.content = clipContentSize(m_ctx.project, clip, QSizeF(data.width, data.height));
    v.toWidget = render::clipTransform(
                     clip, v.local, QSizeF(data.width, data.height), true, data.fps)
        * QTransform::fromScale(
            double(pic.width()) / data.width, double(pic.height()) / data.height)
        * QTransform::fromTranslate(pic.x(), pic.y());
    bool invertible = false;
    v.toContent = v.toWidget.inverted(&invertible);
    if (!invertible)
        return std::nullopt;
    return v;
}

std::optional<QTransform> EffectOverlay::contentToWidget() const
{
    const auto v = view();
    return v ? std::optional<QTransform>(v->toWidget) : std::nullopt;
}

EffectOverlay::TransformValues EffectOverlay::transformValues(const View& v)
{
    const ParamSet& p = v.effect->params;
    TransformValues t;
    t.offX = scalar(p, k::OffsetX, v.local, 0);
    t.offY = scalar(p, k::OffsetY, v.local, 0);
    t.scale = std::max(1.0, scalar(p, k::Scale, v.local, 100));
    t.rotation = scalar(p, k::Rotation, v.local, 0);
    t.pivX = scalar(p, k::CenterX, v.local, 0);
    t.pivY = scalar(p, k::CenterY, v.local, 0);
    return t;
}

EffectOverlay::CropValues EffectOverlay::cropValues(const View& v)
{
    const ParamSet& p = v.effect->params;
    CropValues c;
    c.left = scalar(p, k::Left, v.local, 0);
    c.right = scalar(p, k::Right, v.local, 0);
    c.top = scalar(p, k::Top, v.local, 0);
    c.bottom = scalar(p, k::Bottom, v.local, 0);
    c.feather = scalar(p, k::Feather, v.local, 20);
    return c;
}

QTransform EffectOverlay::effectMatrix(const TransformValues& t)
{
    // out = pivot + R S (src - pivot) + offset (render/GlExtraEffects.cpp, transform_fx)
    QTransform m;
    m.translate(t.offX + t.pivX, t.offY + t.pivY);
    m.rotate(t.rotation);
    m.scale(t.scale / 100.0, t.scale / 100.0);
    m.translate(-t.pivX, -t.pivY);
    return m;
}

namespace {

/// The kept rectangle of a Feathered Crop in content coordinates.
QRectF keptRect(QSizeF content, double l, double r, double t, double b)
{
    const double w = content.width();
    const double h = content.height();
    return QRectF(QPointF(-w / 2 + l / 100.0 * w, -h / 2 + t / 100.0 * h),
        QPointF(w / 2 - r / 100.0 * w, h / 2 - b / 100.0 * h));
}

/// Corner @p i (clockwise from the top left) of @p r.
QPointF cornerOf(const QRectF& r, int i)
{
    switch (i) {
    case 0:
        return r.topLeft();
    case 1:
        return r.topRight();
    case 2:
        return r.bottomRight();
    default:
        return r.bottomLeft();
    }
}

/// Edge midpoint @p i (top, right, bottom, left) of @p r.
QPointF edgeOf(const QRectF& r, int i)
{
    switch (i) {
    case 0:
        return QPointF(r.center().x(), r.top());
    case 1:
        return QPointF(r.right(), r.center().y());
    case 2:
        return QPointF(r.center().x(), r.bottom());
    default:
        return QPointF(r.left(), r.center().y());
    }
}

} // namespace

std::optional<QPointF> EffectOverlay::handleAt(const View& v, Part part, int index) const
{
    if (v.shader || v.ofx)
        return std::nullopt;
    if (!v.points.isEmpty()) {
        if (part != Part::Point || index < 0 || index >= v.points.size())
            return std::nullopt;
        const auto& [px, py] = v.points[index];
        const double x = scalar(v.effect->params, px->key, v.local, px->def);
        const double y = scalar(v.effect->params, py->key, v.local, py->def);
        return v.toWidget.map(
            QPointF((x - 0.5) * v.content.width(), (y - 0.5) * v.content.height()));
    }
    const QRectF whole(-v.content.width() / 2, -v.content.height() / 2, v.content.width(),
        v.content.height());
    if (v.crop) {
        const CropValues c = cropValues(v);
        const QRectF r = keptRect(v.content, c.left, c.right, c.top, c.bottom);
        if (part == Part::Corner)
            return v.toWidget.map(cornerOf(r, index));
        if (part == Part::Edge)
            return v.toWidget.map(edgeOf(r, index));
        if (part == Part::Body)
            return v.toWidget.map(r.center());
        return std::nullopt;
    }
    const TransformValues t = transformValues(v);
    const QTransform total = effectMatrix(t) * v.toWidget;
    switch (part) {
    case Part::Corner:
        return total.map(cornerOf(whole, index));
    case Part::Body:
        return total.map(QPointF(0, 0));
    case Part::Pivot:
        return v.toWidget.map(QPointF(t.pivX + t.offX, t.pivY + t.offY));
    case Part::Rotate: {
        const QPointF top = total.map(edgeOf(whole, 0));
        const QPointF centre = total.map(QPointF(0, 0));
        QPointF dir = top - centre;
        const double l = len(dir);
        dir = l > 1e-6 ? dir / l : QPointF(0, -1);
        return top + dir * kRotateOffset;
    }
    default:
        return std::nullopt;
    }
}

std::optional<QPointF> EffectOverlay::handlePosition(int part, int index) const
{
    const auto v = view();
    if (!v)
        return std::nullopt;
    switch (part) {
    case 1:
        return handleAt(*v, Part::Body, 0);
    case 2:
        return handleAt(*v, Part::Corner, index);
    case 3:
        return handleAt(*v, Part::Rotate, 0);
    case 4:
        return handleAt(*v, Part::Pivot, 0);
    case 5:
        return handleAt(*v, Part::Edge, index);
    case 6:
        return handleAt(*v, Part::Point, index);
    default:
        return std::nullopt;
    }
}

EffectOverlay::Hit EffectOverlay::hitTest(const View& v, QPointF pos) const
{
    auto near = [&](Part part, int index) {
        const auto p = handleAt(v, part, index);
        return p && len(*p - pos) <= kHitRadius;
    };
    if (v.shader) {
        const QRectF whole(-v.content.width() / 2, -v.content.height() / 2, v.content.width(),
            v.content.height());
        if (whole.contains(v.toContent.map(pos)))
            return {Part::Pointer, 0};
        return {};
    }
    if (v.ofx)
        return {}; // the plugin says itself (mousePressEvent)
    if (!v.points.isEmpty()) {
        for (int i = int(v.points.size()) - 1; i >= 0; --i) {
            if (near(Part::Point, i))
                return {Part::Point, i};
        }
        return {};
    }
    if (v.crop) {
        for (int i = 0; i < 4; ++i) {
            if (near(Part::Corner, i))
                return {Part::Corner, i};
        }
        for (int i = 0; i < 4; ++i) {
            if (near(Part::Edge, i))
                return {Part::Edge, i};
        }
        return {};
    }
    if (near(Part::Rotate, 0))
        return {Part::Rotate, 0};
    if (near(Part::Pivot, 0))
        return {Part::Pivot, 0};
    for (int i = 0; i < 4; ++i) {
        if (near(Part::Corner, i))
            return {Part::Corner, i};
    }
    const QTransform total = effectMatrix(transformValues(v)) * v.toWidget;
    const QRectF whole(-v.content.width() / 2, -v.content.height() / 2, v.content.width(),
        v.content.height());
    if (total.map(QPolygonF(whole)).containsPoint(pos, Qt::OddEvenFill))
        return {Part::Body, 0};
    return {};
}

void EffectOverlay::refresh()
{
    const auto v = view();
    const bool editing = v.has_value();
    if (editing != m_editing) {
        m_editing = editing;
        setAttribute(Qt::WA_TransparentForMouseEvents, !editing);
        if (!editing && m_gesture)
            finishGesture();
    }
    setVisible(editing);
    if (editing)
        raise();
    update();
}

bool EffectOverlay::eventFilter(QObject* watched, QEvent* event)
{
    if (watched == parentWidget() && event->type() == QEvent::Resize) {
        setGeometry(parentWidget()->rect());
        refresh();
    }
    return QWidget::eventFilter(watched, event);
}

void EffectOverlay::paintEvent(QPaintEvent*)
{
    const auto v = view();
    if (!v || v->shader)
        return;
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    p.setClipRect(m_surface->pictureRect().adjusted(-40, -40, 40, 40));
    if (v->ofx) {
        if (OfxOverlay* o = ofxOverlay(*v))
            p.drawImage(QPointF(0, 0), o->render(size(), canonicalToWidget(*v), devicePixelRatioF()));
        return;
    }
    const QRectF whole(-v->content.width() / 2, -v->content.height() / 2, v->content.width(),
        v->content.height());
    auto outline = [&](const QPolygonF& poly, const QPen& pen) {
        p.setBrush(Qt::NoBrush);
        p.setPen(QPen(kHalo, 3.0));
        p.drawPolygon(poly);
        p.setPen(pen);
        p.drawPolygon(poly);
    };
    auto square = [&](QPointF at) {
        const QRectF r(at.x() - kHandleRadius, at.y() - kHandleRadius, 2 * kHandleRadius,
            2 * kHandleRadius);
        p.setPen(QPen(kHalo, 1.0));
        p.setBrush(kLine);
        p.drawRect(r);
    };
    if (!v->points.isEmpty()) {
        for (int i = 0; i < v->points.size(); ++i) {
            const QPointF at = *handleAt(*v, Part::Point, i);
            p.setBrush(Qt::NoBrush);
            p.setPen(QPen(kHalo, 3.0));
            p.drawEllipse(at, 6.0, 6.0);
            p.setPen(QPen(kLine, 1.4));
            p.drawEllipse(at, 6.0, 6.0);
            p.setPen(QPen(kHalo, 1.0));
            p.setBrush(kLine);
            p.drawEllipse(at, 2.0, 2.0);
            // The parameter's name without its " X", when there is more than one point.
            if (v->points.size() > 1) {
                const QString label = v->points[i].first->label.chopped(2);
                p.setPen(kHalo);
                p.drawText(at + QPointF(10, -5), label);
                p.setPen(kLine);
                p.drawText(at + QPointF(9, -6), label);
            }
        }
        return;
    }
    if (v->crop) {
        const CropValues c = cropValues(*v);
        outline(v->toWidget.map(QPolygonF(whole)), QPen(QColor(255, 255, 255, 120), 1.0, Qt::DashLine));
        const QRectF kept = keptRect(v->content, c.left, c.right, c.top, c.bottom);
        outline(v->toWidget.map(QPolygonF(kept)), QPen(kLine, 1.4));
        if (c.feather > 0.5 && kept.width() > 2 * c.feather && kept.height() > 2 * c.feather) {
            p.setPen(QPen(kFeather, 1.0, Qt::DotLine));
            p.setBrush(Qt::NoBrush);
            p.drawPolygon(v->toWidget.map(QPolygonF(kept.adjusted(c.feather, c.feather, -c.feather, -c.feather))));
        }
        for (int i = 0; i < 4; ++i) {
            square(*handleAt(*v, Part::Corner, i));
            square(*handleAt(*v, Part::Edge, i));
        }
        return;
    }
    const TransformValues t = transformValues(*v);
    const QTransform total = effectMatrix(t) * v->toWidget;
    outline(total.map(QPolygonF(whole)), QPen(kLine, 1.4));
    for (int i = 0; i < 4; ++i)
        square(*handleAt(*v, Part::Corner, i));
    const QPointF top = total.map(QPointF(0, -v->content.height() / 2));
    const QPointF rot = *handleAt(*v, Part::Rotate, 0);
    p.setPen(QPen(kHalo, 3.0));
    p.drawLine(top, rot);
    p.setPen(QPen(kLine, 1.2));
    p.drawLine(top, rot);
    p.setPen(QPen(kHalo, 1.0));
    p.setBrush(kLine);
    p.drawEllipse(rot, kHandleRadius, kHandleRadius);
    const QPointF piv = *handleAt(*v, Part::Pivot, 0);
    p.setBrush(Qt::NoBrush);
    p.setPen(QPen(kHalo, 3.0));
    p.drawEllipse(piv, 6.0, 6.0);
    p.drawLine(piv - QPointF(9, 0), piv + QPointF(9, 0));
    p.drawLine(piv - QPointF(0, 9), piv + QPointF(0, 9));
    p.setPen(QPen(kLine, 1.2));
    p.drawEllipse(piv, 6.0, 6.0);
    p.drawLine(piv - QPointF(9, 0), piv + QPointF(9, 0));
    p.drawLine(piv - QPointF(0, 9), piv + QPointF(0, 9));
}

void EffectOverlay::mousePressEvent(QMouseEvent* event)
{
    const auto v = view();
    if (!v || event->button() != Qt::LeftButton) {
        event->ignore();
        return;
    }
    if (v->ofx) {
        m_clipId = v->clip->id;
        m_effectId = v->effect->id;
        m_local = v->local;
        m_toContent = v->toContent;
        m_content = v->content;
        m_pointing = false;
        m_cropGesture = false;
        m_dragHit = {};
        m_ctx.project->beginEdit(tr("Move Effect Control"));
        m_gesture = true;
        if (!ofxPen(*v, int(ofx::OverlayEvent::PenDown), event->position())) {
            m_gesture = false;
            m_ctx.project->cancelEdit(); // nothing changed: no undo step
            event->ignore();
            return;
        }
        emit pressed();
        setFocus(Qt::MouseFocusReason);
        return;
    }
    const Hit hit = hitTest(*v, event->position());
    if (hit.part == Part::None) {
        event->ignore();
        return;
    }
    emit pressed();
    m_gesture = true;
    m_dragHit = hit;
    m_clipId = v->clip->id;
    m_effectId = v->effect->id;
    m_cropGesture = v->crop;
    m_pointing = v->shader;
    m_local = v->local;
    m_toContent = v->toContent;
    m_content = v->content;
    m_pressContent = v->toContent.map(event->position());
    m_startT = transformValues(*v);
    m_startC = cropValues(*v);
    m_pointKeyX.clear();
    if (hit.part == Part::Point) {
        const auto& [px, py] = v->points[hit.index];
        m_pointKeyX = px->key;
        m_pointKeyY = py->key;
        m_startPoint = QPointF(scalar(v->effect->params, px->key, v->local, px->def),
            scalar(v->effect->params, py->key, v->local, py->def));
        m_ctx.project->beginEdit(tr("Move Effect Point"));
        return;
    }
    if (m_pointing) {
        m_ctx.project->beginEdit(tr("Shadertoy Mouse"));
        point(event->position(), true);
        return;
    }
    m_ctx.project->beginEdit(v->crop ? tr("Edit Feathered Crop") : tr("Edit Transform Effect"));
}

void EffectOverlay::point(QPointF pos, bool press)
{
    Timeline* timeline = m_ctx.project->timeline();
    ClipData* clip = editops::clipById(timeline->mutableData(), m_clipId);
    if (!clip || m_content.isEmpty())
        return;
    const QPointF c = m_toContent.map(pos);
    const double x = (c.x() / m_content.width() + 0.5) * 100.0;
    const double y = (0.5 - c.y() / m_content.height()) * 100.0; // Shadertoy counts upwards
    // The frame on screen: it moves on when the drag happens during playback.
    const int64_t frame = clip->localFrame(timeline->playhead());
    for (EffectInstance& fx : clip->effects) {
        if (fx.id != m_effectId)
            continue;
        if (press)
            shadertoy::pointerDown(fx.params, frame, x, y);
        else
            shadertoy::pointerMove(fx.params, frame, x, y);
    }
    timeline->notifyChanged();
}

void EffectOverlay::write(const QString& key, double value)
{
    Timeline* timeline = m_ctx.project->timeline();
    ClipData* clip = editops::clipById(timeline->mutableData(), m_clipId);
    const EffectInstance* fx = clip ? paramaccess::effect(*clip, m_effectId) : nullptr;
    const EffectDescriptor* desc = fx ? EffectRegistry::instance().find(fx->type) : nullptr;
    const ParamDescriptor* param = desc ? desc->param(key) : nullptr;
    if (!param)
        return;
    paramaccess::setScalar(*clip,
        ParamRef {m_clipId, ParamScope::Effect, m_effectId, key}, *param, m_local, value);
}

void EffectOverlay::dragTo(QPointF pos, Qt::KeyboardModifiers mods)
{
    if (m_pointing) {
        point(pos, false);
        return;
    }
    const QPointF c = m_toContent.map(pos);
    if (m_dragHit.part == Part::Point) {
        if (m_content.isEmpty())
            return;
        const QPointF d = c - m_pressContent;
        write(m_pointKeyX, std::clamp(m_startPoint.x() + d.x() / m_content.width(), -1.0, 2.0));
        write(m_pointKeyY, std::clamp(m_startPoint.y() + d.y() / m_content.height(), -1.0, 2.0));
        m_ctx.project->timeline()->notifyChanged();
        return;
    }
    if (m_cropGesture) {
        const double w = m_content.width();
        const double h = m_content.height();
        const CropValues& s = m_startC;
        // Edge positions as percent of the clip's size; each side keeps a sliver of picture.
        const auto fromLeft = [&] {
            return std::clamp((c.x() + w / 2) / w * 100.0, 0.0, 100.0 - s.right - 0.1);
        };
        const auto fromRight = [&] {
            return std::clamp((w / 2 - c.x()) / w * 100.0, 0.0, 100.0 - s.left - 0.1);
        };
        const auto fromTop = [&] {
            return std::clamp((c.y() + h / 2) / h * 100.0, 0.0, 100.0 - s.bottom - 0.1);
        };
        const auto fromBottom = [&] {
            return std::clamp((h / 2 - c.y()) / h * 100.0, 0.0, 100.0 - s.top - 0.1);
        };
        const int i = m_dragHit.index;
        const bool corner = m_dragHit.part == Part::Corner;
        // Corner i: 0 top left, 1 top right, 2 bottom right, 3 bottom left. Edge i: top, right,
        // bottom, left.
        if (corner ? (i == 0 || i == 3) : i == 3)
            write(k::Left, fromLeft());
        if (corner ? (i == 1 || i == 2) : i == 1)
            write(k::Right, fromRight());
        if (corner ? (i == 0 || i == 1) : i == 0)
            write(k::Top, fromTop());
        if (corner ? (i == 2 || i == 3) : i == 2)
            write(k::Bottom, fromBottom());
        m_ctx.project->timeline()->notifyChanged();
        return;
    }
    const TransformValues& s = m_startT;
    const QPointF pivotOut(s.pivX + s.offX, s.pivY + s.offY);
    switch (m_dragHit.part) {
    case Part::Body: {
        const QPointF d = c - m_pressContent;
        write(k::OffsetX, s.offX + d.x());
        write(k::OffsetY, s.offY + d.y());
        break;
    }
    case Part::Corner: {
        const double from = std::max(1e-6, len(m_pressContent - pivotOut));
        write(k::Scale, std::clamp(s.scale * len(c - pivotOut) / from, 1.0, 1000.0));
        break;
    }
    case Part::Rotate: {
        const auto angle = [&](QPointF p) {
            return std::atan2(p.y() - pivotOut.y(), p.x() - pivotOut.x()) * 180.0
                / std::numbers::pi;
        };
        double rotation = s.rotation + angle(c) - angle(m_pressContent);
        if (mods & Qt::ShiftModifier)
            rotation = std::round(rotation / kRotateSnapDegrees) * kRotateSnapDegrees;
        write(k::Rotation, std::clamp(rotation, -3600.0, 3600.0));
        break;
    }
    case Part::Pivot: {
        // The picture stays where it is: offset' = offset + (I - M)(pivot - pivot'), M = R S.
        const QPointF d = c - m_pressContent;
        const QPointF pivot(s.pivX, s.pivY);
        const QPointF moved = pivot + d;
        QTransform m;
        m.rotate(s.rotation);
        m.scale(s.scale / 100.0, s.scale / 100.0);
        const QPointF v = pivot - moved;
        const QPointF offset = QPointF(s.offX, s.offY) + (v - m.map(v));
        write(k::CenterX, moved.x());
        write(k::CenterY, moved.y());
        write(k::OffsetX, offset.x());
        write(k::OffsetY, offset.y());
        break;
    }
    default:
        return;
    }
    m_ctx.project->timeline()->notifyChanged();
}

void EffectOverlay::mouseMoveEvent(QMouseEvent* event)
{
    if (const auto v = view(); v && v->ofx) {
        (void)ofxPen(*v, int(ofx::OverlayEvent::PenMotion), event->position());
        if (!m_gesture)
            event->ignore();
        return;
    }
    if (m_gesture) {
        dragTo(event->position(), event->modifiers());
        return;
    }
    const auto v = view();
    if (!v) {
        event->ignore();
        return;
    }
    switch (hitTest(*v, event->position()).part) {
    case Part::Body:
        setCursor(Qt::SizeAllCursor);
        break;
    case Part::Corner:
    case Part::Edge:
    case Part::Rotate:
    case Part::Pivot:
    case Part::Pointer:
    case Part::Point:
        setCursor(Qt::CrossCursor);
        break;
    default:
        unsetCursor();
        break;
    }
}

void EffectOverlay::mouseReleaseEvent(QMouseEvent* event)
{
    if (m_gesture && event->button() == Qt::LeftButton) {
        if (const auto v = view(); v && v->ofx)
            (void)ofxPen(*v, int(ofx::OverlayEvent::PenUp), event->position());
        finishGesture();
    }
    else
        event->ignore();
}

QTransform EffectOverlay::canonicalToWidget(const View& v)
{
    return QTransform::fromTranslate(-v.content.width() / 2, -v.content.height() / 2) * v.toWidget;
}

OfxOverlay* EffectOverlay::ofxOverlay(const View& v)
{
    if (!m_ofx || m_ofxEffect != v.effect->id || m_ofx->type() != v.effect->type) {
        m_ofx = OfxOverlay::create(v.effect->type);
        m_ofxEffect = v.effect->id;
    }
    if (m_ofx)
        m_ofx->setState(v.effect->params, double(v.local), v.content);
    return m_ofx.get();
}

bool EffectOverlay::ofxPen(const View& v, int event, QPointF pos)
{
    OfxOverlay* o = ofxOverlay(v);
    if (!o)
        return false;
    const QTransform to = canonicalToWidget(v);
    const double pixelScale = 1.0 / std::max(1e-6, std::hypot(to.m11(), to.m12()));
    QVector<OfxOverlay::Change> changes;
    bool redraw = false;
    const bool taken = o->send(static_cast<ofx::OverlayEvent>(event), to.inverted().map(pos),
        pixelScale, &changes, &redraw);
    if (m_gesture)
        writeChanges(changes);
    if (redraw || !changes.isEmpty())
        update();
    return taken;
}

void EffectOverlay::ofxKey(int event, QKeyEvent* key)
{
    const auto v = view();
    OfxOverlay* o = v && v->ofx ? ofxOverlay(*v) : nullptr;
    if (!o) {
        key->ignore();
        return;
    }
    QVector<OfxOverlay::Change> changes;
    bool redraw = false;
    const bool taken
        = o->sendKey(static_cast<ofx::OverlayEvent>(event), *key, &changes, &redraw);
    if (!changes.isEmpty() && !m_gesture) {
        m_clipId = v->clip->id;
        m_effectId = v->effect->id;
        m_local = v->local;
        m_ctx.project->beginEdit(tr("Move Effect Control"));
        writeChanges(changes);
        m_ctx.project->endEdit();
    }
    if (redraw || !changes.isEmpty())
        update();
    if (!taken)
        key->ignore();
}

void EffectOverlay::writeChanges(const QVector<OfxOverlay::Change>& changes)
{
    if (changes.isEmpty())
        return;
    Timeline* timeline = m_ctx.project->timeline();
    for (const OfxOverlay::Change& c : changes) {
        if (c.isNumber) {
            write(c.key, c.number);
            continue;
        }
        if (ClipData* clip = editops::clipById(timeline->mutableData(), m_clipId)) {
            for (EffectInstance& fx : clip->effects) {
                if (fx.id == m_effectId)
                    fx.params.setStatic(c.key, c.value);
            }
        }
    }
    timeline->notifyChanged();
}

void EffectOverlay::keyPressEvent(QKeyEvent* event)
{
    ofxKey(int(ofx::OverlayEvent::KeyDown), event);
}

void EffectOverlay::keyReleaseEvent(QKeyEvent* event)
{
    ofxKey(int(ofx::OverlayEvent::KeyUp), event);
}

void EffectOverlay::finishGesture()
{
    if (!m_gesture)
        return;
    m_gesture = false;
    if (m_pointing) {
        m_pointing = false;
        Timeline* timeline = m_ctx.project->timeline();
        if (ClipData* clip = editops::clipById(timeline->mutableData(), m_clipId)) {
            for (EffectInstance& fx : clip->effects) {
                if (fx.id == m_effectId)
                    shadertoy::pointerUp(fx.params);
            }
            timeline->notifyChanged();
        }
    }
    m_ctx.project->endEdit();
    update();
}

} // namespace kk
