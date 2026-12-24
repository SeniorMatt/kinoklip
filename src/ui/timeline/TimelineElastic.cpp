// SPDX-License-Identifier: GPL-3.0-or-later
// TimelineWidget, Elastic Wave (spec 386): warp points on audio clips. Double-click the waveform
// to add one, drag it to stretch the sound, right-click it to remove it. New points snap to the
// attacks in the sound.
#include "core/EditOps.h"
#include "core/ElasticWave.h"
#include "core/MediaPool.h"
#include "core/Project.h"
#include "core/Retime.h"
#include "core/Timeline.h"
#include "ui/common/AppContext.h"
#include "ui/timeline/TimelineController.h"
#include "ui/timeline/TimelinePainter.h"
#include "ui/timeline/TimelineWidget.h"

#include <QMenu>

#include <algorithm>
#include <cmath>

namespace kk {

namespace {
constexpr double kGrabPx = 5.0; ///< how close a press must be to a warp line
constexpr double kSnapPx = 8.0; ///< how close a new point snaps to an attack
constexpr double kHopUs = 5000.0; ///< envelope step of the attack detection
constexpr int kMaxHops = 120000; ///< ten minutes of one clip
} // namespace

std::vector<double> TimelineWidget::warpTransients(const ClipData& clip)
{
    const TimelineData& data = m_ctx.project->timeline()->data();
    std::vector<double> out;
    const MediaItem* item = m_ctx.project->mediaPool()->item(clip.mediaId);
    if (!m_painter.waveforms() || !item || !data.fps.isValid())
        return out;
    const retime::SourceRange range = retime::shownSourceRange(clip, 0, clip.duration, data.fps);
    const QString path = TimelinePainter::clipPreviewPath(clip, item);
    const int hops = int(std::min<int64_t>((range.maxUs - range.minUs) / int64_t(kHopUs), kMaxHops));
    if (hops <= 0)
        return out;
    TransientCache& cache = m_transients[clip.id];
    if (cache.path != path || cache.fromUs != range.minUs || cache.hops != hops) {
        std::vector<float> peaks(size_t(hops), 0.0f), rms(size_t(hops), 0.0f);
        if (!m_painter.waveforms()(path, double(range.minUs), kHopUs, hops, peaks.data(), rms.data()))
            return out; // still being read: try again at the next paint
        cache.path = path;
        cache.fromUs = range.minUs;
        cache.hops = hops;
        cache.sourceUs.clear();
        for (int i : elastic::findTransients(peaks.data(), hops))
            cache.sourceUs.push_back(double(range.minUs) + i * kHopUs);
    }
    for (double us : cache.sourceUs) {
        const double local = elastic::localFrameOfSource(clip, us, data.fps);
        if (local >= 0)
            out.push_back(local);
    }
    return out;
}

const ClipData* TimelineWidget::warpClipAt(QPointF pos) const
{
    const TimelineData& data = m_ctx.project->timeline()->data();
    const TimelineHit hit = m_layout.hitTest(data, pos);
    if (hit.area != TimelineHit::Area::Clip || !m_controller->elasticShown(hit.clipId)
        || !elastic::canWarp(data, hit.clipId))
        return nullptr;
    return editops::clipById(data, hit.clipId);
}

std::optional<int64_t> TimelineWidget::warpPointAt(QPointF pos, quint64* clipId) const
{
    const ClipData* clip = warpClipAt(pos);
    if (!clip)
        return std::nullopt;
    std::optional<int64_t> best;
    double distance = kGrabPx;
    for (int64_t local : retime::speedPoints(*clip)) {
        const double d = std::abs(m_layout.frameToX(double(clip->start + local)) - pos.x());
        if (d <= distance) {
            distance = d;
            best = local;
        }
    }
    if (best)
        *clipId = clip->id;
    return best;
}

bool TimelineWidget::pressWarp(QPointF pos)
{
    quint64 clipId = 0;
    const auto point = warpPointAt(pos, &clipId);
    if (!point)
        return false;
    m_drag = Drag {};
    m_drag.pressPos = pos;
    m_drag.lastPos = pos;
    m_drag.warpClip = clipId;
    m_drag.warpPoint = *point;
    m_drag.pending = DragMode::WarpPoint;
    m_drag.mode = DragMode::Pending;
    return true;
}

void TimelineWidget::updateWarpDrag(QPointF pos)
{
    restoreOrigin();
    TimelineData& data = m_ctx.project->timeline()->mutableData();
    int64_t delta
        = m_layout.nearestFrameAtX(pos.x()) - m_layout.nearestFrameAtX(m_drag.pressPos.x());
    m_overlay.snapFrame.reset();
    if (const ClipData* clip = editops::clipById(data, m_drag.warpClip)) {
        const int64_t at = clip->start + m_drag.warpPoint;
        if (const auto snapped = snapFrame(at + delta)) {
            delta = *snapped - at;
            m_overlay.snapFrame = *snapped;
        }
    }
    (void)elastic::moveWarpPoint(data, m_drag.warpClip, m_drag.warpPoint, delta);
    m_ctx.project->timeline()->notifyChanged();
}

bool TimelineWidget::addWarpAt(QPointF pos)
{
    const ClipData* clip = warpClipAt(pos);
    if (!clip)
        return false;
    quint64 existing = 0;
    if (warpPointAt(pos, &existing))
        return true; // a double-click on a point does nothing
    // The nearest attack within reach, else the frame under the pointer.
    int64_t frame = m_layout.nearestFrameAtX(pos.x());
    double distance = kSnapPx;
    for (double local : warpTransients(*clip)) {
        const double at = double(clip->start) + local;
        const double d = std::abs(m_layout.frameToX(at) - pos.x());
        if (d <= distance) {
            distance = d;
            frame = int64_t(std::llround(at));
        }
    }
    const quint64 id = clip->id;
    m_ctx.project->beginEdit(tr("Add Warp Point"));
    if (elastic::addWarpPoint(m_ctx.project->timeline()->mutableData(), id, frame))
        m_ctx.project->endEdit();
    else
        m_ctx.project->cancelEdit();
    return true;
}

bool TimelineWidget::warpMenu(QPoint pos, QPoint globalPos)
{
    quint64 clipId = 0;
    const auto point = warpPointAt(pos, &clipId);
    if (!point)
        return false;
    QMenu menu(this);
    menu.setObjectName(QStringLiteral("WarpPointMenu"));
    QAction* remove = menu.addAction(tr("Remove Warp Point"));
    QAction* all = menu.addAction(tr("Remove All Warp Points"));
    QAction* hide = menu.addAction(tr("Hide Elastic Wave"));
    const QAction* chosen = menu.exec(globalPos);
    if (chosen == hide) {
        m_controller->setElasticShown(clipId, false);
    } else if (chosen == remove || chosen == all) {
        m_ctx.project->beginEdit(chosen->text());
        TimelineData& data = m_ctx.project->timeline()->mutableData();
        const bool done = chosen == remove ? elastic::removeWarpPoint(data, clipId, *point)
                                           : elastic::clearWarpPoints(data, clipId);
        if (done)
            m_ctx.project->endEdit();
        else
            m_ctx.project->cancelEdit();
    }
    return true;
}

} // namespace kk
