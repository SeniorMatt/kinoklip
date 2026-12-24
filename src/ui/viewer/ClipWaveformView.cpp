// SPDX-License-Identifier: GPL-3.0-or-later
// ClipWaveformView painting (spec 255).
#include "ui/viewer/ClipWaveformView.h"

#include "media/MediaCache.h"
#include "media/WaveformData.h"
#include "ui/common/SchemeColors.h"
#include "ui/timeline/TimelineMedia.h"

#include <QPainter>

#include <algorithm>
#include <cmath>

namespace kk {

namespace {
constexpr int kRangeAlpha = 70; ///< In / Out band
constexpr int kMaxBlocksPerColumn = 48; ///< blocks read per column at most (long clips, zoomed out)
constexpr int kLaneGap = 2; ///< between lanes (px)

/// Peak and RMS of channel @p channel over the blocks of [t0Us, t1Us).
struct Column
{
    float peak = 0.0f;
    float rms = 0.0f;
};

Column columnOf(const media::WaveformData& w, int channel, double t0Us, double t1Us)
{
    const int n = w.size();
    const double blockUs = 1e6 / w.peaksPerSecond;
    int b0 = int(std::floor(t0Us / blockUs));
    int b1 = int(std::ceil(t1Us / blockUs)); // exclusive
    b1 = std::max(b1, b0 + 1);
    if (b1 <= 0 || b0 >= n) {
        return {};
    }
    b0 = std::max(b0, 0);
    b1 = std::min(b1, n);
    const int step = std::max(1, (b1 - b0) / kMaxBlocksPerColumn);
    const QVector<qint16>& mn = channel == 0 ? w.minL : w.minR;
    const QVector<qint16>& mx = channel == 0 ? w.maxL : w.maxR;
    const QVector<qint16>& rm = channel == 0 ? w.rmsL : w.rmsR;
    int peak = 0;
    double sumSquares = 0.0;
    int count = 0;
    for (int b = b0; b < b1; b += step) {
        peak = std::max({peak, std::abs(int(mn[b])), std::abs(int(mx[b]))});
        sumSquares += double(rm[b]) * double(rm[b]);
        ++count;
    }
    Column c;
    c.peak = float(peak) / float(media::kWaveformScale);
    c.rms = count > 0 ? float(std::sqrt(sumSquares / count)) / float(media::kWaveformScale) : 0.0f;
    return c;
}
} // namespace

ClipWaveformView::ClipWaveformView(QWidget* parent)
    : QWidget(parent)
{
    setObjectName(QStringLiteral("ClipWaveformView"));
    setAttribute(Qt::WA_TransparentForMouseEvents); // the picture below keeps the mouse
    setAttribute(Qt::WA_NoSystemBackground);
    connectMediaCache(this, [this] {
        if (isVisible() && !m_lanes.isEmpty())
            update();
    });
}

void ClipWaveformView::setSource(const QString& path, const QVector<int>& streamChannels)
{
    m_path = path;
    m_lanes.clear();
    if (!path.isEmpty()) {
        const int streams = std::max<int>(1, int(streamChannels.size()));
        for (int s = 0; s < streams; ++s) {
            const int channels = s < streamChannels.size() ? streamChannels[s] : 0;
            // The primary stream of a single-stream file keeps the plain path (the timeline's key).
            const QString key = streams > 1 ? media::waveformPath(path, s) : path;
            m_lanes.append({key, 0});
            if (channels >= 2)
                m_lanes.append({key, 1});
        }
    }
    update();
}

void ClipWaveformView::setTimeline(int64_t durationFrames, Rational fps)
{
    m_duration = std::max<int64_t>(0, durationFrames);
    if (fps.num > 0 && fps.den > 0)
        m_fps = fps;
    update();
}

void ClipWaveformView::setMarks(int64_t in, int64_t out)
{
    if (in != m_in || out != m_out) {
        m_in = in;
        m_out = out;
        update();
    }
}

void ClipWaveformView::setPosition(int64_t frame)
{
    if (frame != m_position) {
        m_position = frame;
        update();
    }
}

void ClipWaveformView::setViewRange(int64_t first, int64_t frames)
{
    if (frames <= 0 || frames >= m_duration) {
        first = 0;
        frames = 0;
    }
    if (first != m_viewFirst || frames != m_viewFrames) {
        m_viewFirst = first;
        m_viewFrames = frames;
        update();
    }
}

void ClipWaveformView::setOverlay(bool overlay)
{
    if (overlay != m_overlay) {
        m_overlay = overlay;
        update();
    }
}

int ClipWaveformView::laneCount() const
{
    return int(m_lanes.size());
}

bool ClipWaveformView::hasWaveform() const
{
    if (m_lanes.isEmpty())
        return false;
    const auto w = media::MediaCache::instance().waveform(m_lanes.front().path);
    return w && w->size() > 0;
}

double ClipWaveformView::xOf(int64_t frame) const
{
    const double shown = double(m_viewFrames > 0 ? m_viewFrames : std::max<int64_t>(1, m_duration));
    return kSideMargin + double(frame - m_viewFirst) * std::max(1, width() - 2 * kSideMargin) / shown;
}

void ClipWaveformView::paintEvent(QPaintEvent*)
{
    if (m_lanes.isEmpty() || m_duration <= 0)
        return;
    QPainter p(this);
    const SchemeColors& sc = schemeColors();
    if (!m_overlay)
        p.fillRect(rect(), sc.viewerSurround);
    const int left = kSideMargin;
    const int columns = std::max(1, width() - 2 * kSideMargin);
    const int lanes = int(m_lanes.size());
    const double laneHeight = (double(height()) - (lanes - 1) * kLaneGap) / lanes;
    const double usPerFrame = 1e6 * double(m_fps.den) / double(m_fps.num);
    const double shown = double(m_viewFrames > 0 ? m_viewFrames : m_duration);
    const double usPerColumn = shown * usPerFrame / columns;
    const double startUs = double(m_startUs) + double(m_viewFirst) * usPerFrame;
    const QColor wave = m_overlay ? withAlpha(sc.audioClip.lighter(130), 150) : sc.audioClip.lighter(120);
    const QColor body = m_overlay ? withAlpha(sc.audioClip.lighter(170), 190) : sc.audioClip.lighter(160);

    // In / Out band first, so the waveform stays readable over it.
    if (m_in >= 0 || m_out > 0) {
        const double x0 = xOf(m_in >= 0 ? m_in : 0);
        const double x1 = xOf(m_out > 0 ? m_out : m_duration);
        p.fillRect(QRectF(x0, 0, std::max(1.0, x1 - x0), height()), withAlpha(sc.focus, kRangeAlpha));
    }
    p.setClipRect(QRect(left, 0, columns, height()));
    for (int l = 0; l < lanes; ++l) {
        const double top = l * (laneHeight + kLaneGap);
        const double mid = top + laneHeight / 2.0;
        const double half = laneHeight / 2.0 - 1.0;
        p.fillRect(QRectF(left, mid, columns, 1), withAlpha(wave.darker(140), m_overlay ? 120 : 255));
        const auto data = media::MediaCache::instance().waveform(m_lanes[l].path);
        if (!data || data->size() == 0)
            continue; // still being computed: a flat line
        for (int c = 0; c < columns; ++c) {
            const double t0 = startUs + c * usPerColumn;
            const Column v = columnOf(*data, m_lanes[l].channel, t0, t0 + usPerColumn);
            const double a = std::clamp(double(v.peak), 0.0, 1.0) * half;
            const double r = std::clamp(double(v.rms), 0.0, 1.0) * half;
            if (a >= 0.5) {
                p.setPen(wave);
                p.drawLine(QPointF(left + c + 0.5, mid - a), QPointF(left + c + 0.5, mid + a));
            }
            if (r >= 0.5) {
                p.setPen(body);
                p.drawLine(QPointF(left + c + 0.5, mid - r), QPointF(left + c + 0.5, mid + r));
            }
        }
    }
    p.setClipping(false);
    // Marks and playhead.
    p.setPen(QPen(sc.focus.lighter(130), 2));
    if (m_in >= 0) {
        const double x = xOf(m_in) + 1;
        p.drawLine(QPointF(x, 0), QPointF(x, height()));
        p.drawLine(QPointF(x, 1), QPointF(x + 6, 1));
        p.drawLine(QPointF(x, height() - 1), QPointF(x + 6, height() - 1));
    }
    if (m_out > 0) {
        const double x = xOf(m_out) - 1;
        p.drawLine(QPointF(x, 0), QPointF(x, height()));
        p.drawLine(QPointF(x, 1), QPointF(x - 6, 1));
        p.drawLine(QPointF(x, height() - 1), QPointF(x - 6, height() - 1));
    }
    const double frameWidth = double(columns) / shown;
    const double px = xOf(m_position) + std::min(frameWidth, 4.0) / 2.0;
    if (px >= left && px <= left + columns) {
        p.setPen(QPen(sc.playhead, 1.5));
        p.drawLine(QPointF(px, 0), QPointF(px, height()));
    }
}

} // namespace kk
