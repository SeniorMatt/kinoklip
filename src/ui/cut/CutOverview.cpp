// SPDX-License-Identifier: GPL-3.0-or-later
// CutOverview implementation: fitted whole-timeline painting and scrubbing.
#include "ui/cut/CutOverview.h"

#include "core/MediaPool.h"
#include "core/Project.h"
#include "core/Timeline.h"
#include "playback/PlaybackEngine.h"
#include "ui/common/AppContext.h"
#include "ui/common/SchemeColors.h"
#include "ui/common/StyleTokens.h"
#include "ui/common/TimecodeFormat.h"
#include "ui/common/UiAnimation.h"
#include "ui/common/UiFonts.h"
#include "ui/timeline/BoringDetector.h"
#include "ui/timeline/TimelinePainter.h"

#include "ui/common/ActionRegistry.h"
#include "ui/common/Icons.h"

#include <QMouseEvent>
#include <QToolButton>
#include <QPainter>

#include <algorithm>
#include <cmath>

namespace kk {

namespace {

// Resolve 21 (1920 px): ruler 20 px, a 233 px left column (tool area 203 + track names 30),
// the playhead at 01:00:00:00 14 px right of it, lanes 22 px apart.
// Without the Resolve look the overview is the older one: a 14 px ruler, 6 px side padding, no
// left column, video rows over compact audio rows.
constexpr int kNameColumn = 30; ///< the track names, at the right end of the left column
constexpr int kMaxLane = 22; ///< px pitch of the rows at most
constexpr double kAudioShare = 0.35; ///< of the track area for audio (classic look)
constexpr int kRowGap = 1;
int rulerHeight() { return style::resolveLook() ? 20 : 14; } ///< tick strip at the top
int gutter() { return style::resolveLook() ? 233 : 0; } ///< left column with the track names
int sidePadding() { return style::resolveLook() ? 14 : 6; } ///< px left of the first and right of the last frame
constexpr double kEndMargin = 0.03; ///< extra width after the last frame (share of the length)
constexpr int kMinSeconds = 10; ///< an empty or short timeline still spans this much
constexpr int kTargetTicks = 12; ///< about this many ruler ticks across the width
constexpr int kGlideFrameMs = 16; ///< repaint interval while the playhead glides

/// Tick spacing in seconds: the first "nice" step giving at most kTargetTicks ticks.
int tickSeconds(double totalSeconds)
{
    static constexpr int kSteps[] = {1, 2, 5, 10, 15, 30, 60, 120, 300, 600, 900, 1800, 3600};
    for (int s : kSteps) {
        if (totalSeconds / s <= kTargetTicks)
            return s;
    }
    return 7200;
}

} // namespace

CutOverview::CutOverview(AppContext& ctx, QWidget* parent)
    : QWidget(parent)
    , m_ctx(ctx)
{
    setObjectName(QStringLiteral("CutOverview"));
    setAttribute(Qt::WA_OpaquePaintEvent);
    setMouseTracking(false);
    Timeline* timeline = ctx.project->timeline();
    connect(timeline, &Timeline::changed, this, qOverload<>(&QWidget::update));
    connect(timeline, &Timeline::playheadChanged, this, &CutOverview::onPlayheadChanged);
    m_lastPlayhead = timeline->playhead();
    // Playhead glide (v2.2, spec 36.10): repaints while the line glides to a clicked frame.
    m_glideTimer.setTimerType(Qt::PreciseTimer);
    m_glideTimer.setInterval(kGlideFrameMs);
    connect(&m_glideTimer, &QTimer::timeout, this, [this] {
        if (!m_glide.running(uianim::nowMs()))
            m_glideTimer.stop();
        update();
    });
    // The left column's tool icons (Resolve 21 puts three of them over the track names).
    for (const char* id : {"timeline.snapping", "timeline.linked_selection", "tool.trim"}) {
        if (!style::resolveLook() || !ctx.actions || !ctx.actions->contains(QLatin1String(id)))
            continue;
        auto* b = new QToolButton(this);
        b->setObjectName(QStringLiteral("CutOverviewButton_") + QLatin1String(id));
        b->setDefaultAction(ctx.actions->action(QLatin1String(id)));
        b->setAutoRaise(true);
        b->setFocusPolicy(Qt::NoFocus);
        b->setToolButtonStyle(Qt::ToolButtonIconOnly);
        b->setIconSize(QSize(22, 22));
        m_tools.append(b);
    }
    connect(ctx.project, &Project::activeTimelineChanged, this, qOverload<>(&QWidget::update));
    connect(SchemeColorsNotifier::instance(), &SchemeColorsNotifier::changed, this,
        qOverload<>(&QWidget::update));
}

QSize CutOverview::sizeHint() const
{
    return {800, 90};
}

QSize CutOverview::minimumSizeHint() const
{
    return {200, 48};
}

void CutOverview::setDetailRange(double first, double last)
{
    if (first == m_detailFirst && last == m_detailLast)
        return;
    m_detailFirst = first;
    m_detailLast = last;
    update();
}

int64_t CutOverview::visibleFrames() const
{
    const TimelineData& d = m_ctx.project->timeline()->data();
    const int64_t minimum = int64_t(kMinSeconds) * d.fps.num / std::max(1, d.fps.den);
    const int64_t length = d.duration();
    return std::max<int64_t>(minimum, length + int64_t(std::ceil(length * kEndMargin)));
}

double CutOverview::frameToX(double frame) const
{
    const double width = std::max(1, this->width() - gutter() - 2 * sidePadding());
    return gutter() + sidePadding() + frame * width / double(visibleFrames());
}

int64_t CutOverview::xToFrame(double x) const
{
    const double width = std::max(1, this->width() - gutter() - 2 * sidePadding());
    const double frame = (x - gutter() - sidePadding()) * double(visibleFrames()) / width;
    return std::max<int64_t>(0, int64_t(std::floor(frame)));
}

void CutOverview::resizeEvent(QResizeEvent* event)
{
    QWidget::resizeEvent(event);
    // Three buttons spread over the 203 px tool area, centred on the lanes.
    const int n = int(m_tools.size());
    for (int i = 0; i < n; ++i) {
        const QSize size(36, 36);
        const int x = (gutter() - kNameColumn) * (2 * i + 1) / (2 * n) - size.width() / 2;
        m_tools[i]->setGeometry(QRect(QPoint(x, (height() + rulerHeight() - size.height()) / 2), size));
    }
}

void CutOverview::paintEvent(QPaintEvent*)
{
    const SchemeColors& sc = schemeColors();
    const TimelineData& d = m_ctx.project->timeline()->data();
    const MediaPool* pool = m_ctx.project->mediaPool();
    QPainter p(this);
    p.fillRect(rect(), sc.lane);

    // Ruler with second ticks.
    const QRect ruler(gutter(), 0, width() - gutter(), rulerHeight());
    p.fillRect(ruler, sc.ruler);
    const bool r21 = style::resolveLook();
    if (r21) {
        p.fillRect(QRect(0, 0, gutter(), height()), sc.window);
        p.fillRect(QRect(gutter() - 1, 0, 1, height()), sc.shadow);
    }
    const double fps = d.fps.toDouble() > 0 ? d.fps.toDouble() : 25.0;
    const double seconds = double(visibleFrames()) / fps;
    const int step = tickSeconds(seconds);
    p.setPen(sc.grid);
    for (int s = 0; s <= int(seconds); s += step) {
        const int x = int(std::lround(frameToX(s * fps)));
        p.drawLine(x, rulerHeight() - (r21 ? 7 : 5), x, rulerHeight() - 1);
    }
    p.setFont(uifonts::font(uifonts::Role::Ruler));
    p.setPen(sc.textDim);
    const QFontMetrics fm(p.font());
    int lastLabelEnd = gutter();
    for (int s = 0; r21 && s <= int(seconds); s += step) { // tick labels: the Resolve look
        const int x = int(std::lround(frameToX(s * fps))) + 4;
        const QString label = timecode::format(int64_t(std::llround(s * fps)), d.fps);
        if (x < lastLabelEnd + 8)
            continue;
        p.drawText(x, rulerHeight() - 7, label);
        lastLabelEnd = x + fm.horizontalAdvance(label);
    }

    // Tracks: the video rows, V(n) at the top, 22 px apart like Resolve's overview; the audio
    // rows are left out (the detail timeline shows them).
    if (!r21) {
        paintClassicTracks(p);
    } else {
    const int top = rulerHeight() + 13;
    const int area = std::max(1, height() - top - 12);
    const int videoCount = int(d.videoTracks.size());
    const double videoRow = videoCount > 0 ? std::min<double>(kMaxLane, double(area) / videoCount) : 0.0;
    p.setRenderHint(QPainter::Antialiasing, true);
    for (int i = videoCount - 1; i >= 0; --i) {
        const TrackData& track = d.videoTracks[size_t(i)];
        const double y = top + (videoCount - 1 - i) * videoRow;
        // Track name in the left column.
        p.setFont(uifonts::font(uifonts::Role::Tiny));
        p.setPen(track.enabled ? sc.textDim : sc.textDisabled);
        p.drawText(QRectF(gutter() - kNameColumn, y, kNameColumn, videoRow),
            Qt::AlignCenter, QStringLiteral("V%1").arg(i + 1));
        for (const ClipData& c : track.clips) {
            const MediaItem* item = c.mediaId.isEmpty() ? nullptr : pool->item(c.mediaId);
            QColor fill = TimelinePainter::clipColor(c, TrackType::Video, item);
            if (!c.enabled)
                fill = mixColors(fill, sc.lane, 0.6);
            const double x0 = frameToX(double(c.start)) + 0.5;
            const double x1 = std::max(x0 + 2.0, frameToX(double(c.end())) - 0.5);
            const QRectF r(x0, y + 2, x1 - x0, videoRow - 5);
            p.setPen(QPen(fill.darker(125), 1));
            p.setBrush(fill);
            p.drawRoundedRect(r, 3, 3);
            if (const boring::Mark mark = boring::markOf(c.duration, d.fps, boring::limits());
                mark != boring::Mark::None)
                p.fillRect(r, boring::markColor(mark));
        }
    }
    p.setRenderHint(QPainter::Antialiasing, false);
    }

    // The lower timeline's range.
    if (m_detailLast > m_detailFirst) {
        const double x0 = frameToX(m_detailFirst);
        const double x1 = frameToX(m_detailLast);
        const QRectF band(x0, 1, std::max(2.0, x1 - x0), height() - 2);
        p.setClipRect(QRect(gutter(), 0, width() - gutter(), height()));
        p.fillRect(band, withAlpha(sc.focus, r21 ? 16 : 40));
        p.setPen(QPen(r21 ? withAlpha(sc.focus, 110) : sc.focus, 1));
        p.setBrush(Qt::NoBrush);
        p.drawRect(band);
    }

    // In / out marks and the playhead.
    p.setPen(QPen(sc.playhead, 1, Qt::DashLine));
    for (const int64_t mark : {d.markIn, d.markOut}) {
        if (mark >= 0) {
            const int x = int(std::lround(frameToX(double(mark))));
            p.drawLine(x, 0, x, height());
        }
    }
    const double px
        = frameToX(m_glide.frame(m_ctx.project->timeline()->playhead(), uianim::nowMs()));
    p.setPen(QPen(sc.playhead, 2));
    p.drawLine(QPointF(px, 0), QPointF(px, height()));
    // Head in the ruler: the part to grab for an audible scrub (spec 1.28).
    const QPointF head[3] = {{px - 5, 0}, {px + 5, 0}, {px, rulerHeight() - 3.0}};
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setPen(sc.playhead.darker(140));
    p.setBrush(sc.playhead);
    p.drawConvexPolygon(head, 3);
}

/// Tracks of the overview without the Resolve look: video rows (V(n) at the top) share most of
/// the height, audio rows the rest.
void CutOverview::paintClassicTracks(QPainter& p) const
{
    const SchemeColors& sc = schemeColors();
    const TimelineData& d = m_ctx.project->timeline()->data();
    const MediaPool* pool = m_ctx.project->mediaPool();
    const int top = rulerHeight() + 2;
    const int area = std::max(0, height() - top - 2);
    const int videoCount = int(d.videoTracks.size());
    const int audioCount = int(d.audioTracks.size());
    const int audioArea = audioCount > 0 ? int(area * kAudioShare) : 0;
    const int videoArea = area - audioArea;
    const double videoRow = videoCount > 0 ? double(videoArea) / videoCount : 0.0;
    const double audioRow = audioCount > 0 ? double(audioArea) / audioCount : 0.0;
    auto paintTrack = [&](const TrackData& track, TrackType type, double y, double h) {
        const QRectF band(0, y, width(), h - kRowGap);
        p.fillRect(band, track.enabled ? sc.laneAlt : sc.lane);
        for (const ClipData& c : track.clips) {
            const MediaItem* item = c.mediaId.isEmpty() ? nullptr : pool->item(c.mediaId);
            QColor fill = TimelinePainter::clipColor(c, type, item);
            if (!c.enabled)
                fill = mixColors(fill, sc.lane, 0.6);
            const double x0 = frameToX(double(c.start));
            const double x1 = std::max(x0 + 1.0, frameToX(double(c.end())));
            const QRectF r(x0, y + 1, x1 - x0, h - kRowGap - 2);
            p.fillRect(r, fill);
            if (const boring::Mark mark = type == TrackType::Video
                    ? boring::markOf(c.duration, d.fps, boring::limits())
                    : boring::Mark::None;
                mark != boring::Mark::None)
                p.fillRect(r, boring::markColor(mark));
            // A thin edge so neighbouring clips stay apart at any zoom.
            p.fillRect(QRectF(x0, r.top(), 1, r.height()), mixColors(fill, sc.shadow, 0.5));
        }
    };
    for (int i = videoCount - 1; i >= 0; --i) {
        const double y = top + (videoCount - 1 - i) * videoRow;
        paintTrack(d.videoTracks[size_t(i)], TrackType::Video, y, videoRow);
    }
    for (int i = 0; i < audioCount; ++i) {
        const double y = top + videoArea + i * audioRow;
        paintTrack(d.audioTracks[size_t(i)], TrackType::Audio, y, audioRow);
    }
}

void CutOverview::onPlayheadChanged(int64_t frame)
{
    // A click glides the line (isolated jump); dragging and playback stay 1:1.
    const bool playing = m_ctx.playback && m_ctx.playback->isPlaying();
    const double pxPerFrame
        = (width() - gutter() - 2.0 * sidePadding()) / double(std::max<int64_t>(1, visibleFrames()));
    if (m_glide.moved(m_lastPlayhead, frame, uianim::enabled() && !playing, pxPerFrame)
        && !m_glideTimer.isActive())
        m_glideTimer.start();
    m_lastPlayhead = frame;
    update();
}

void CutOverview::scrubTo(double x)
{
    if (m_audibleScrub) {
        m_ctx.project->timeline()->setPlayhead(xToFrame(x));
        return;
    }
    // Below the ruler the press grabbed the playhead line: it moves, without scrub audio.
    const PlaybackEngine::SilentPlayheadMove silent;
    m_ctx.project->timeline()->setPlayhead(xToFrame(x));
}

void CutOverview::mousePressEvent(QMouseEvent* event)
{
    if (event->button() != Qt::LeftButton)
        return QWidget::mousePressEvent(event);
    m_scrubbing = true;
    m_audibleScrub = event->position().y() < rulerHeight();
    scrubTo(event->position().x());
}

bool CutOverview::isRulerY(double y)
{
    return y >= 0 && y < rulerHeight();
}

void CutOverview::mouseMoveEvent(QMouseEvent* event)
{
    if (m_scrubbing)
        scrubTo(event->position().x());
}

void CutOverview::mouseReleaseEvent(QMouseEvent* event)
{
    if (event->button() == Qt::LeftButton)
        m_scrubbing = false;
}

} // namespace kk
