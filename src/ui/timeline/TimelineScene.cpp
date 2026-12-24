// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/timeline/TimelineScene.h"

#include "core/MediaPool.h"
#include "core/ParamKeys.h"
#include "core/Retime.h"

#include <QPainter>

#include <cmath>

namespace kk {

using namespace timelinemetrics;

namespace {
class SceneCanvas : public QWidget
{
public:
    explicit SceneCanvas(QWidget* parent)
        : QWidget(parent)
    {
        setObjectName(QStringLiteral("TimelineSceneCanvas"));
        setAttribute(Qt::WA_OpaquePaintEvent);
        hide();
    }
    TimelinePainter* painter = nullptr;
    const TimelinePaintInput* input = nullptr;

protected:
    void paintEvent(QPaintEvent*) override
    {
        if (!painter || !input)
            return;
        QPainter p(this);
        painter->paint(p, *input);
    }
};
} // namespace

void TimelineScene::setView(QWidget* view)
{
    m_canvas = new SceneCanvas(view);
}

void TimelineScene::render(
    TimelinePainter& painter, const TimelinePaintInput& in, const QRegion& region, int shift)
{
    auto* canvas = static_cast<SceneCanvas*>(m_canvas.data());
    if (!canvas)
        return;
    canvas->resize(in.layout->viewSize());
    canvas->painter = &painter;
    canvas->input = &in;
    // The top left corner of the region lands on the offset.
    canvas->QWidget::render(&m_image, region.boundingRect().topLeft() + QPoint(shift, 0), region,
        QWidget::RenderFlags());
    canvas->painter = nullptr;
    canvas->input = nullptr;
}

QRegion TimelineScene::staleAfterScroll(const TimelinePaintInput& in, int dx)
{
    const TimelineLayout& L = *in.layout;
    const QSize view = L.viewSize();
    const int left = L.headerWidth();
    const int right = view.width();
    const int top = rulerHeight();
    // The strips at both edges: the newly visible one, and the rims and picture frames that
    // stick to the left or right end of the visible part of a clip.
    const int strip = std::abs(dx) + 8;
    QRegion stale(0, 0, right, top);
    // On the left a whole picture tile more: a tile cut by the view's edge is sampled from the
    // cut (TimelinePainter::drawTileUncut).
    int tallest = 0;
    for (int row = 0; row < int(L.rows().size()); ++row) {
        if (in.data->track(L.rows()[size_t(row)].ref)
            && L.rows()[size_t(row)].ref.type == TrackType::Video)
            tallest = std::max(tallest, L.rowRect(row).height());
    }
    stale += QRect(left, top, strip + std::min(2 * tallest, 320), view.height() - top);
    stale += QRect(right - strip, top, strip, view.height() - top);
    for (int row = 0; row < int(L.rows().size()); ++row) {
        const QRect r = L.rowRect(row);
        if (r.bottom() < top || r.top() > view.height())
            continue;
        const TrackData* track = in.data->track(L.rows()[size_t(row)].ref);
        if (!track)
            continue;
        // The hatching of a locked track is drawn from the view's left edge.
        if (track->locked) {
            stale += QRect(left, r.top() - 1, right - left, r.height() + 2);
            continue;
        }
        // Clips whose visible part starts or ends at a view edge, now or before the scroll:
        // their name, duration and badges move against the clip.
        for (const int edge : {left, right}) {
            const auto [first, last] = TimelineLayout::clipRange(*track,
                L.xToFrame(edge - strip), L.xToFrame(edge + strip));
            for (size_t i = first; i < last; ++i) {
                const ClipData& clip = track->clips[i];
                const QRectF c = L.clipRect(row, clip);
                if (c.right() < left || c.left() > right)
                    continue;
                // Painted whole: text over the body, pieces measured from the visible start
                // (level curve, retime chunks) and a waveform whose columns start at the
                // view edge in one of the two pictures and at the clip in the other.
                const auto volume = clip.audio.values.constFind(keys::VolumeDb);
                const bool wholeClip = clip.kind == ClipKind::Title
                    || clip.kind == ClipKind::Subtitle || retime::isRetimed(clip)
                    || (in.retimeShown && in.retimeShown->contains(clip.id))
                    || (in.mediaPool && !clip.mediaId.isEmpty()
                        && in.mediaPool->isOffline(clip.mediaId))
                    || (volume != clip.audio.values.cend() && !volume->keys.isEmpty())
                    || (track->type == TrackType::Audio
                        && (c.left() < left) != (c.left() + dx < left));
                const int x0 = std::max(left, int(std::floor(c.left())) - 2);
                const int x1 = std::min(right, int(std::ceil(c.right())) + 2);
                const int from
                    = wholeClip ? r.top() - 1 : std::max(r.top(), int(c.bottom()) - 24);
                stale += QRect(x0, from, x1 - x0, r.bottom() - from + 2);
            }
        }
    }
    return stale;
}

void TimelineScene::paintInto(
    TimelinePainter& painter, TimelinePaintInput& in, const QRegion& dirty)
{
    const QSize view = in.layout->viewSize();
    const int left = in.layout->headerWidth();
    const int width = view.width() - left;
    const int seam = view.width() - m_offset; // the view column kept in the ring's first one
    // Header and ruler stay in place; the two sides of the seam are painted shifted.
    const std::pair<QRect, int> parts[] = {
        {QRect(0, 0, left, view.height()), 0},
        {QRect(left, 0, width, rulerHeight()), 0},
        {QRect(left, rulerHeight(), seam - left, view.height()), m_offset},
        {QRect(seam, rulerHeight(), m_offset, view.height()), m_offset - width},
    };
    for (const auto& [part, shift] : parts) {
        in.dirty = dirty & part & QRect(QPoint(0, 0), view);
        if (in.dirty.isEmpty())
            continue;
        render(painter, in, in.dirty, shift);
    }
}

void TimelineScene::paint(QPainter& widget, TimelinePainter& painter, TimelinePaintInput& in,
    double scrollX, int scrollY, double ratio)
{
    const QSize view = in.layout->viewSize();
    const QSize size = view * ratio;
    const int left = in.layout->headerWidth();
    const int width = view.width() - left;
    const int dx = int(std::lround(scrollX - m_scrollX));
    const bool reuse = m_valid && m_image.size() == size && m_scrollY == scrollY && width > 0
        && std::abs(scrollX - m_scrollX - dx) < 1e-6 && std::abs(dx) < width / 3;
    in.playheadLine = false;
    in.dirty = QRegion();
    if (m_image.size() != size) {
        m_image = QImage(size, QImage::Format_RGB32);
        m_image.setDevicePixelRatio(ratio);
    }
    if (reuse) {
        m_offset = ((m_offset + dx) % width + width) % width;
        QRegion dirty = staleAfterScroll(in, dx);
        // Header meters and the voice-over level change on their own.
        if (in.headerMeter || !in.voiceOver.armedTracks.empty())
            dirty += QRect(0, 0, left, view.height());
        paintInto(painter, in, dirty);
    } else {
        m_offset = 0;
        render(painter, in, QRect(QPoint(0, 0), view), 0);
    }
    // Copy out: header and ruler as they are, the ring in its two pieces.
    const int k = int(ratio);
    const auto copy = [&](int x, int y, int w, int h, int from) {
        if (w > 0 && h > 0)
            widget.drawImage(QRect(x, y, w, h), m_image, QRect(from * k, y * k, w * k, h * k));
    };
    const int below = view.height() - rulerHeight();
    copy(0, 0, left, view.height(), 0);
    copy(left, 0, width, rulerHeight(), left);
    copy(left, rulerHeight(), width - m_offset, below, left + m_offset);
    copy(view.width() - m_offset, rulerHeight(), m_offset, below, left);
    painter.paintPlayhead(widget, in);
    m_scrollX = scrollX;
    m_scrollY = scrollY;
    m_valid = true;
}

} // namespace kk
