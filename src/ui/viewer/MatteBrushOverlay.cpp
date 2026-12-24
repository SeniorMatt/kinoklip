// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/viewer/MatteBrushOverlay.h"

#include "core/MediaPool.h"
#include "core/Project.h"
#include "core/Timeline.h"
#include "core/EditOps.h"
#include "core/VideoEffectKeys.h"
#include "ui/common/AppContext.h"
#include "ui/viewer/TransformGesture.h"
#include "ui/viewer/ViewerSurface.h"

#include <QEvent>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>

namespace kk {

namespace {

/// The clip and effect the brush paints on, if it is under the playhead of the timeline.
struct Painted
{
    const ClipData* clip = nullptr;
    const EffectInstance* effect = nullptr;
};

Painted painted(const AppContext& ctx)
{
    Painted out;
    if (!ctx.selection || !ctx.selection->matteBrush().isActive())
        return out;
    const MatteBrush& brush = ctx.selection->matteBrush();
    const TimelineData& data = ctx.project->timeline()->data();
    const auto loc = editops::findClip(data, brush.clipId);
    if (!loc || loc->track.type != TrackType::Video || data.track(loc->track)->locked)
        return out;
    const ClipData& clip = data.track(loc->track)->clips[size_t(loc->clipIndex)];
    if (!clip.contains(ctx.project->timeline()->playhead()))
        return out;
    for (const EffectInstance& e : clip.effects) {
        if (e.id == brush.effectId) {
            out.clip = &clip;
            out.effect = &e;
        }
    }
    return out;
}

/// The source time the renderers use for the playhead frame of @p clip.
int64_t sourceUs(const AppContext& ctx, const ClipData& clip)
{
    const Rational fps = ctx.project->timeline()->data().fps;
    return fps.isValid() ? clip.sourceTimeUsAt(ctx.project->timeline()->playhead(), fps) : 0;
}

} // namespace

MatteBrushOverlay::MatteBrushOverlay(AppContext& ctx, ViewerSurface* surface)
    : QWidget(surface->widget())
    , m_ctx(ctx)
    , m_surface(surface)
{
    setObjectName(QStringLiteral("MatteBrushOverlay"));
    setAttribute(Qt::WA_TranslucentBackground);
    setAttribute(Qt::WA_NoSystemBackground);
    setAttribute(Qt::WA_TransparentForMouseEvents);
    setFocusPolicy(Qt::ClickFocus);
    setMouseTracking(true);
    setCursor(Qt::CrossCursor);
    surface->widget()->installEventFilter(this);
    setGeometry(surface->widget()->rect());
    Timeline* timeline = ctx.project->timeline();
    connect(timeline, &Timeline::changed, this, &MatteBrushOverlay::refresh);
    connect(timeline, &Timeline::playheadChanged, this, &MatteBrushOverlay::refresh);
    if (ctx.selection) {
        connect(ctx.selection, &SelectionModel::matteBrushChanged, this,
            &MatteBrushOverlay::refresh);
        connect(ctx.selection, &SelectionModel::changed, this, [this] {
            // Another clip was selected: the brush goes off with its Inspector.
            const MatteBrush b = m_ctx.selection->matteBrush();
            if (b.isActive() && m_ctx.selection->currentClip() != b.clipId) {
                MatteBrush off = b;
                off.clipId = off.effectId = 0;
                m_ctx.selection->setMatteBrush(off);
            }
            refresh();
        });
    }
    hide();
}

void MatteBrushOverlay::refresh()
{
    const bool active = painted(m_ctx).effect != nullptr;
    if (active != m_active) {
        m_active = active;
        m_painting = false;
        m_hover.reset();
        setAttribute(Qt::WA_TransparentForMouseEvents, !active);
        if (active)
            setFocus();
    }
    setVisible(active);
    if (active)
        raise();
    update();
}

std::optional<QTransform> MatteBrushOverlay::pictureToWidget() const
{
    const Painted target = painted(m_ctx);
    const TimelineData& data = m_ctx.project->timeline()->data();
    const QRect pic = m_surface->pictureRect();
    if (!target.clip || pic.isEmpty() || data.width <= 0 || data.height <= 0)
        return std::nullopt;
    const TransformPicture p = transformgesture::picture(*target.clip,
        target.clip->localFrame(m_ctx.project->timeline()->playhead()),
        QSizeF(data.width, data.height), m_ctx.project->mediaPool());
    if (p.content.isEmpty())
        return std::nullopt;
    return QTransform(p.content.width(), 0, 0, p.content.height(), -p.content.width() / 2,
               -p.content.height() / 2)
        * p.contentToFrame
        * QTransform::fromScale(
            double(pic.width()) / data.width, double(pic.height()) / data.height)
        * QTransform::fromTranslate(pic.x(), pic.y());
}

bool MatteBrushOverlay::event(QEvent* event)
{
    if (event->type() == QEvent::ShortcutOverride && m_active) {
        // The brush keys come before any global shortcut on the same key.
        auto* key = static_cast<QKeyEvent*>(event);
        if (key->modifiers() == Qt::NoModifier
            && (key->key() == Qt::Key_BracketLeft || key->key() == Qt::Key_BracketRight
                || key->key() == Qt::Key_Escape)) {
            event->accept();
            return true;
        }
    }
    if (event->type() == QEvent::Leave) {
        m_hover.reset();
        update();
    }
    return QWidget::event(event);
}

bool MatteBrushOverlay::eventFilter(QObject* watched, QEvent* event)
{
    if (watched == parentWidget() && event->type() == QEvent::Resize) {
        setGeometry(parentWidget()->rect());
        refresh();
    }
    return QWidget::eventFilter(watched, event);
}

void MatteBrushOverlay::paintEvent(QPaintEvent*)
{
    const Painted target = painted(m_ctx);
    const auto toWidget = pictureToWidget();
    if (!target.effect || !toWidget)
        return;
    QVector<matting::BrushStroke> strokes = matting::strokesFromText(
        target.effect->params.staticValue(fxkeys::BgStrokes).toString());
    QVector<int> active = matting::activeStrokes(strokes, sourceUs(m_ctx, *target.clip));
    if (m_painting) {
        active.push_back(int(strokes.size()));
        strokes.push_back(m_stroke);
    }
    // The size of the picture on screen (at most 960 wide), in source proportions.
    const QPointF origin = toWidget->map(QPointF(0, 0));
    const double w = QLineF(origin, toWidget->map(QPointF(1, 0))).length();
    const double h = QLineF(origin, toWidget->map(QPointF(0, 1))).length();
    if (w < 1 || h < 1)
        return;
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    p.setRenderHint(QPainter::SmoothPixmapTransform);
    if (!active.isEmpty()) {
        const double k = std::min(1.0, 960.0 / w);
        const QImage image = matting::strokeOverlay(strokes, active,
            QSize(std::max(1, int(w * k)), std::max(1, int(h * k))));
        p.save();
        p.setTransform(*toWidget);
        p.drawImage(QRectF(0, 0, 1, 1), image);
        p.restore();
    }
    if (m_hover && m_ctx.selection) {
        const double radius = m_ctx.selection->matteBrush().size * w / 2.0;
        p.setBrush(Qt::NoBrush);
        p.setPen(QPen(Qt::black, 3));
        p.drawEllipse(*m_hover, radius, radius);
        p.setPen(QPen(Qt::white, 1));
        p.drawEllipse(*m_hover, radius, radius);
    }
}

void MatteBrushOverlay::mousePressEvent(QMouseEvent* event)
{
    const Painted target = painted(m_ctx);
    const auto toWidget = pictureToWidget();
    if (event->button() != Qt::LeftButton || !target.effect || !toWidget) {
        event->ignore();
        return;
    }
    emit pressed();
    setFocus();
    m_target = m_ctx.selection->matteBrush();
    m_stroke = {};
    m_stroke.tool = matting::BrushStroke::Tool(std::clamp(m_target.tool, 0, 2));
    m_stroke.range = matting::BrushStroke::Range(std::clamp(m_target.range, 0, 2));
    m_stroke.size = m_target.size;
    m_stroke.timeUs = sourceUs(m_ctx, *target.clip);
    // Half a frame of the footage (of the timeline when its rate is unknown).
    double rate = m_ctx.project->timeline()->data().fps.toDouble();
    if (m_ctx.project->mediaPool())
        if (const MediaItem* item = m_ctx.project->mediaPool()->item(target.clip->mediaId))
            if (item->info.frameRate.isValid())
                rate = item->info.frameRate.toDouble();
    m_stroke.halfUs = std::max<int64_t>(1, std::llround(490000.0 / std::max(1.0, rate)));
    m_stroke.points = {toWidget->inverted().map(event->position())};
    m_painting = true;
    update();
}

void MatteBrushOverlay::mouseMoveEvent(QMouseEvent* event)
{
    m_hover = event->position();
    if (m_painting) {
        if (const auto toWidget = pictureToWidget()) {
            const QPointF at = toWidget->inverted().map(event->position());
            if (QLineF(toWidget->map(m_stroke.points.back()), event->position()).length() >= 2.0)
                m_stroke.points.push_back(at);
        }
    }
    update();
}

void MatteBrushOverlay::mouseReleaseEvent(QMouseEvent* event)
{
    if (event->button() != Qt::LeftButton || !m_painting)
        return;
    m_painting = false;
    commitStroke();
    update();
}

void MatteBrushOverlay::commitStroke()
{
    using Tool = matting::BrushStroke::Tool;
    m_ctx.project->beginEdit(m_stroke.tool == Tool::Keep ? tr("Paint Keep Stroke")
            : m_stroke.tool == Tool::Remove              ? tr("Paint Remove Stroke")
                                                         : tr("Erase Brush Strokes"));
    if (ClipData* clip
        = editops::clipById(m_ctx.project->timeline()->mutableData(), m_target.clipId)) {
        for (EffectInstance& e : clip->effects) {
            if (e.id != m_target.effectId)
                continue;
            auto strokes = matting::strokesFromText(
                e.params.staticValue(fxkeys::BgStrokes).toString());
            strokes.push_back(m_stroke);
            e.params.setStatic(fxkeys::BgStrokes, matting::strokesToText(strokes));
        }
    }
    m_ctx.project->timeline()->notifyChanged();
    m_ctx.project->endEdit();
}

void MatteBrushOverlay::resizeBrush(double steps)
{
    MatteBrush brush = m_ctx.selection->matteBrush();
    brush.size *= std::pow(1.15, steps);
    m_ctx.selection->setMatteBrush(brush);
}

void MatteBrushOverlay::wheelEvent(QWheelEvent* event)
{
    if (!m_active || event->angleDelta().y() == 0 || event->modifiers() != Qt::NoModifier) {
        event->ignore();
        return;
    }
    resizeBrush(event->angleDelta().y() / 120.0);
    event->accept();
}

void MatteBrushOverlay::keyPressEvent(QKeyEvent* event)
{
    if (m_active && event->key() == Qt::Key_BracketLeft) {
        resizeBrush(-1);
    } else if (m_active && event->key() == Qt::Key_BracketRight) {
        resizeBrush(1);
    } else if (m_active && event->key() == Qt::Key_Escape) {
        MatteBrush off = m_ctx.selection->matteBrush();
        off.clipId = off.effectId = 0;
        m_painting = false;
        m_ctx.selection->setMatteBrush(off);
    } else {
        QWidget::keyPressEvent(event);
    }
}

} // namespace kk
