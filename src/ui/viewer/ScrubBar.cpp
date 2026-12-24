// SPDX-License-Identifier: GPL-3.0-or-later
// ScrubBar painting and mouse handling.
#include "ui/viewer/ScrubBar.h"

#include "ui/common/SchemeColors.h"

#include <QHelpEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QToolTip>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>

namespace kk {

namespace {
constexpr int kHeight = 20; ///< widget height (px)
constexpr int kSideMargin = 8; ///< track inset, matches the picture margin
constexpr int kTrackHeight = 4;
constexpr int kHeadSize = 5; ///< playhead triangle half-width
constexpr double kMarkerHalf = 2.5; ///< half width of a marker (px)
constexpr int kMarkerGrabPx = 4; ///< a click this near goes to the marker
constexpr int kMarkerTop = 13; ///< markers stand under the track, clear of the playhead's head
constexpr int kRangeAlpha = 90; ///< in/out band: the focus colour, translucent
} // namespace

ScrubBar::ScrubBar(QWidget* parent)
    : QWidget(parent)
{
    setObjectName(QStringLiteral("ViewerScrubBar"));
    setFixedHeight(kHeight);
    setFocusPolicy(Qt::NoFocus);
    setCursor(Qt::PointingHandCursor);
    setToolTip(tr("Drag to scrub"));
}

QSize ScrubBar::sizeHint() const
{
    return QSize(200, kHeight);
}

void ScrubBar::setDuration(int64_t frames)
{
    frames = std::max<int64_t>(0, frames);
    if (frames != m_duration) {
        m_duration = frames;
        // A different length is another clip (or an edit of it): show all of it again.
        m_viewFirst = 0;
        m_viewFrames = 0;
        update();
        Q_EMIT viewChanged(0, m_duration);
    }
}

void ScrubBar::setViewRange(int64_t first, int64_t frames)
{
    constexpr int64_t kMinFrames = 8;
    if (frames <= 0 || frames >= m_duration) {
        first = 0;
        frames = 0;
    } else {
        frames = std::max(frames, std::min(kMinFrames, m_duration));
        first = std::clamp<int64_t>(first, 0, m_duration - frames);
    }
    if (first == m_viewFirst && frames == m_viewFrames) {
        return;
    }
    m_viewFirst = first;
    m_viewFrames = frames;
    update();
    Q_EMIT viewChanged(m_viewFirst, viewFrames());
}

void ScrubBar::keepPlayheadInView()
{
    if (!isZoomed() || m_dragging) {
        return;
    }
    const int64_t n = viewFrames();
    if (m_position < m_viewFirst || m_position >= m_viewFirst + n) {
        // Page to the playhead (a quarter in from the left edge).
        setViewRange(m_position - n / 4, n);
    }
}

void ScrubBar::setPosition(int64_t frame)
{
    if (frame != m_position) {
        // Repaint only the old and new playhead columns: during playback this runs every
        // frame, a full repaint of a wide bar is wasted work.
        const int oldX = int(xOf(m_position));
        m_position = frame;
        keepPlayheadInView();
        const int newX = int(xOf(m_position));
        update(QRect(oldX - kHeadSize - 1, 0, 2 * kHeadSize + 3, height()));
        update(QRect(newX - kHeadSize - 1, 0, 2 * kHeadSize + 3, height()));
    }
}

void ScrubBar::setMarks(int64_t in, int64_t out)
{
    if (in != m_in || out != m_out) {
        m_in = in;
        m_out = out;
        update();
    }
}

void ScrubBar::setMarkers(const QVector<Marker>& markers)
{
    if (markers != m_markers) {
        m_markers = markers;
        update();
    }
}

const Marker* ScrubBar::markerAt(int x) const
{
    const Marker* best = nullptr;
    double nearest = kMarkerGrabPx + 0.5;
    if (m_duration <= 0) {
        return nullptr;
    }
    for (const Marker& m : m_markers) {
        const double d = std::abs(xOf(m.frame) - x);
        if (m.frame < m_duration && d < nearest) {
            nearest = d;
            best = &m;
        }
    }
    return best;
}

bool ScrubBar::event(QEvent* event)
{
    if (event->type() == QEvent::ToolTip) {
        const auto* help = static_cast<QHelpEvent*>(event);
        if (const Marker* m = markerAt(help->pos().x()); m && !(m->name.isEmpty() && m->note.isEmpty())) {
            QToolTip::showText(help->globalPos(),
                m->note.isEmpty() ? m->name : m->name.isEmpty() ? m->note : m->name + QLatin1Char('\n') + m->note,
                this);
            return true;
        }
    }
    return QWidget::event(event);
}

QRect ScrubBar::trackRect() const
{
    return QRect(kSideMargin, 0, std::max(1, width() - 2 * kSideMargin), height());
}

double ScrubBar::xOf(int64_t frame) const
{
    const QRect t = trackRect();
    if (m_duration <= 0) {
        return t.left();
    }
    return t.left() + double(frame - m_viewFirst) * t.width() / double(viewFrames());
}

int64_t ScrubBar::frameAt(int x) const
{
    const QRect t = trackRect();
    if (m_duration <= 0) {
        return 0;
    }
    const int64_t f = m_viewFirst
        + int64_t(std::floor(double(x - t.left()) * double(viewFrames()) / t.width()));
    return std::clamp<int64_t>(f, 0, m_duration - 1);
}

void ScrubBar::paintEvent(QPaintEvent*)
{
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    // Same roles as the timeline: in/out in the focus colour, the playhead in negative.
    const SchemeColors& sc = schemeColors();
    const QRect t = trackRect();
    const int midY = height() / 2;
    p.setClipRect(t.adjusted(-kHeadSize, 0, kHeadSize, 0));
    p.fillRect(QRect(t.left(), midY - kTrackHeight / 2, t.width(), kTrackHeight), mixColors(sc.view, sc.shadow, 0.25));
    if (m_duration <= 0) {
        return;
    }
    // In/out band with brackets.
    if (m_in >= 0 || m_out > 0) {
        const double x0 = xOf(m_in >= 0 ? m_in : 0);
        const double x1 = xOf(m_out > 0 ? m_out : m_duration);
        p.fillRect(QRectF(x0, 2, std::max(1.0, x1 - x0), height() - 4), withAlpha(sc.focus, kRangeAlpha));
        p.setPen(QPen(sc.focus.lighter(130), 2));
        if (m_in >= 0) {
            p.drawLine(QPointF(x0 + 1, 2), QPointF(x0 + 1, height() - 2));
            p.drawLine(QPointF(x0 + 1, 2), QPointF(x0 + 5, 2));
            p.drawLine(QPointF(x0 + 1, height() - 2), QPointF(x0 + 5, height() - 2));
        }
        if (m_out > 0) {
            p.drawLine(QPointF(x1 - 1, 2), QPointF(x1 - 1, height() - 2));
            p.drawLine(QPointF(x1 - 1, 2), QPointF(x1 - 5, 2));
            p.drawLine(QPointF(x1 - 1, height() - 2), QPointF(x1 - 5, height() - 2));
        }
    }
    // Markers, under the track: a ranged one is a bar over its frames.
    p.setPen(Qt::NoPen);
    for (const Marker& m : m_markers) {
        if (m.end() <= m_viewFirst || m.frame >= m_viewFirst + viewFrames()) {
            continue;
        }
        const double x = xOf(m.frame);
        p.setBrush(m.color);
        if (m.duration > 1) {
            p.drawRect(QRectF(x, kMarkerTop + 1.5, std::max(1.0, xOf(m.end()) - x), 2));
        }
        p.drawRoundedRect(QRectF(x - kMarkerHalf, kMarkerTop, 2 * kMarkerHalf, height() - kMarkerTop - 1), 1.5, 1.5);
    }
    // Playhead: centred on its frame.
    const double frameWidth = double(t.width()) / double(viewFrames());
    const double x = xOf(m_position) + std::min(frameWidth, 4.0) / 2.0;
    p.setPen(QPen(sc.playhead, 1.5));
    p.drawLine(QPointF(x, 0), QPointF(x, height()));
    p.setPen(Qt::NoPen);
    p.setBrush(sc.playhead);
    const QPointF head[] = {{x - kHeadSize, 0}, {x + kHeadSize, 0}, {x, double(kHeadSize)}};
    p.drawPolygon(head, 3);
}

void ScrubBar::mousePressEvent(QMouseEvent* event)
{
    if (event->button() != Qt::LeftButton || m_duration <= 0) {
        QWidget::mousePressEvent(event);
        return;
    }
    m_dragging = true;
    Q_EMIT scrubStarted();
    const int x = int(event->position().x());
    const Marker* marker = markerAt(x);
    Q_EMIT scrubbed(marker ? marker->frame : frameAt(x));
}

void ScrubBar::mouseMoveEvent(QMouseEvent* event)
{
    if (m_dragging) {
        Q_EMIT scrubbed(frameAt(int(event->position().x())));
    }
}

void ScrubBar::mouseReleaseEvent(QMouseEvent* event)
{
    if (m_dragging && event->button() == Qt::LeftButton) {
        m_dragging = false;
        Q_EMIT scrubFinished();
    }
}

void ScrubBar::mouseDoubleClickEvent(QMouseEvent* event)
{
    if (event->button() == Qt::LeftButton && isZoomed()) {
        setViewRange(0, 0);
    }
    event->accept();
}

void ScrubBar::wheelEvent(QWheelEvent* event)
{
    const int steps = event->angleDelta().y() / 120;
    if (steps != 0 && m_duration > 0 && (event->modifiers() & Qt::ControlModifier)) {
        // Zoom around the frame under the pointer; it stays where it is.
        const double n = double(viewFrames());
        const double anchor = double(frameAt(int(event->position().x())));
        const double ratio = (anchor - double(m_viewFirst)) / n;
        const double next = std::clamp(n * std::pow(0.8, steps), 8.0, double(m_duration));
        setViewRange(int64_t(std::llround(anchor - ratio * next)), int64_t(std::llround(next)));
    } else if (steps != 0 && m_duration > 0 && (event->modifiers() & Qt::ShiftModifier)) {
        setViewRange(m_viewFirst - steps * std::max<int64_t>(1, viewFrames() / 10), viewFrames());
    } else if (steps != 0 && m_duration > 0) {
        // Wheel down = forward, like a jog wheel turned towards you.
        Q_EMIT scrubbed(std::clamp<int64_t>(m_position - steps, 0, m_duration - 1));
    }
    event->accept();
}

} // namespace kk
