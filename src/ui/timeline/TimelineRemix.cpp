// SPDX-License-Identifier: GPL-3.0-or-later
// Music Remixer (spec 386): the Remix Music command (the song is read on a worker thread), the
// remix mode, in which the end of a remixed song is dragged to a new length, and its menu.
#include "core/EditOps.h"
#include "core/MediaPool.h"
#include "core/Project.h"
#include "core/RemixOps.h"
#include "core/Retime.h"
#include "core/Timeline.h"
#include "media/AudioDecoder.h"
#include "ui/common/AppContext.h"
#include "ui/timeline/TimelineController.h"
#include "ui/timeline/TimelineEditUtil.h"
#include "ui/timeline/TimelineWidget.h"

#include <QFutureWatcher>
#include <QMenu>
#include <QtConcurrent/QtConcurrentRun>

#include <algorithm>
#include <cmath>
#include <vector>

namespace kk {

using timelineedit::runEdit;

namespace {
constexpr double kEdgePx = 7.0; ///< how close to the end a press grabs it
constexpr int64_t kMaxSongSamples = int64_t(48000) * 60 * 20; ///< twenty minutes
} // namespace

void TimelineController::remixMusic()
{
    const TimelineData& data = timeline()->data();
    QVector<quint64> ids = withLinks(effectiveSelection());
    if (ids.isEmpty()) {
        for (const TrackData& t : data.audioTracks) {
            if (const ClipData* c = t.clipAt(timeline()->playhead()); c && t.autoSelect)
                ids.append(c->id);
        }
    }
    for (quint64 id : std::as_const(ids)) {
        const ClipData* clip = editops::clipById(data, id);
        if (!clip)
            continue;
        if (clip->remix) { // already remixed: the command switches the mode
            const quint64 group = clip->remix->group;
            setRemixMode(group, !m_remixMode.contains(group));
            return;
        }
        if (remix::canRemix(data, id)) {
            analyzeForRemix(id);
            return;
        }
    }
    emit editRefused(tr("Remix Music needs a music clip on an audio track that is not linked "
                        "to a picture and plays at normal speed."));
}

void TimelineController::analyzeForRemix(quint64 clipId)
{
    if (m_remixBusy)
        return;
    const TimelineData& data = timeline()->data();
    const ClipData clip = *editops::clipById(data, clipId);
    const MediaItem* item = project()->mediaPool()->item(clip.mediaId);
    if (!item) {
        emit editRefused(tr("The clip's sound file was not found."));
        return;
    }
    const QString path = item->path;
    const int64_t first = std::llround(double(clip.sourceInUs) * 48000.0 / 1e6);
    const int64_t count = std::min<int64_t>(kMaxSongSamples,
        std::llround(double(clip.duration) * retime::frameUs(data.fps) * 48000.0 / 1e6));
    const quint64 uid = project()->activeTimelineUid();
    m_remixBusy = true;
    emit editRefused(tr("Listening to the music to find its bars…"));
    auto* watcher = new QFutureWatcher<remix::Analysis>(this);
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher, clip, uid] {
        watcher->deleteLater();
        m_remixBusy = false;
        const remix::Analysis analysis = watcher->result();
        // The clip as it was when the listening began, else the bars would not fit.
        const ClipData* now = project()->activeTimelineUid() == uid
            ? editops::clipById(timeline()->data(), clip.id)
            : nullptr;
        if (!now || now->sourceInUs != clip.sourceInUs || now->duration != clip.duration)
            return;
        if (!analysis.valid()) {
            emit editRefused(tr("No steady beat was found in this clip, so it cannot be "
                                "remixed."));
            return;
        }
        const bool done = runEdit(project(), tr("Remix Music"), [&](TimelineData& d) {
            return remix::startRemix(d, clip.id, analysis);
        });
        if (done) {
            setRemixMode(editops::clipById(timeline()->data(), clip.id)->remix->group, true);
            const QString found = tr("%1 bars of %2/4 at %3 beats per minute.")
                                      .arg(analysis.bars())
                                      .arg(analysis.beatsPerBar)
                                      .arg(std::lround(analysis.bpm));
            emit editRefused(found + QLatin1Char(' ')
                + (analysis.unsure()
                        ? tr("The beat is not steady here, so listen to every cut.")
                        : tr("Drag the end of the clip to change its length.")));
        }
    });
    watcher->setFuture(QtConcurrent::run([path, clip, first, count] {
        media::AudioDecoder decoder;
        if (count <= 0 || !decoder.open(path, nullptr, clip.audioStream))
            return remix::Analysis {};
        decoder.setChannelMapping(clip.attributes);
        std::vector<float> samples(size_t(count) * 2);
        constexpr int kBlock = 1 << 16;
        for (int64_t at = 0; at < count; at += kBlock) {
            decoder.read(first + at, samples.data() + at * 2,
                int(std::min<int64_t>(kBlock, count - at)));
        }
        return remix::analyze(samples.data(), count);
    }));
}

void TimelineController::setRemixMode(quint64 group, bool on)
{
    if (on == m_remixMode.contains(group))
        return;
    if (on)
        m_remixMode.insert(group);
    else
        m_remixMode.remove(group);
    emit retimeControlsChanged();
}

bool TimelineWidget::pressRemixEnd(QPointF pos)
{
    if (m_controller->remixModes().isEmpty())
        return false;
    const TimelineData& data = m_ctx.project->timeline()->data();
    const TimelineHit hit = m_layout.hitTest(data, pos - QPointF(kEdgePx, 0));
    if (hit.area != TimelineHit::Area::Clip)
        return false;
    const ClipData* clip = editops::clipById(data, hit.clipId);
    if (!clip || !clip->remix || !m_controller->remixModes().contains(clip->remix->group))
        return false;
    const QVector<quint64> ids = remix::remixClips(data, hit.clipId);
    if (ids.isEmpty())
        return false;
    const ClipData* last = editops::clipById(data, ids.back());
    const int64_t end = last->start + last->duration;
    if (std::abs(m_layout.frameToX(double(end)) - pos.x()) > kEdgePx)
        return false;
    const int64_t start = editops::clipById(data, ids.front())->start;
    m_drag = Drag {};
    m_drag.pressPos = pos;
    m_drag.lastPos = pos;
    m_drag.remixClip = ids.front();
    m_drag.remixLength = end - start;
    m_drag.remixVariant = 0;
    for (quint64 id : ids) {
        const ClipData* c = editops::clipById(data, id);
        if (!c->remix->barsUs.isEmpty()) {
            m_drag.remixVariant = c->remix->variant;
            m_drag.remixClip = id; // the piece that keeps its id through rearranging
        }
    }
    m_drag.pending = DragMode::RemixEnd;
    m_drag.mode = DragMode::Pending;
    return true;
}

void TimelineWidget::updateRemixDrag(QPointF pos)
{
    restoreOrigin();
    TimelineData& data = m_ctx.project->timeline()->mutableData();
    const int64_t delta
        = m_layout.nearestFrameAtX(pos.x()) - m_layout.nearestFrameAtX(m_drag.pressPos.x());
    (void)remix::arrangeRemix(data, m_drag.remixClip,
        std::max<int64_t>(1, m_drag.remixLength + delta), m_drag.remixVariant);
    m_ctx.project->timeline()->notifyChanged();
}

void TimelineWidget::addRemixMenu(QMenu& menu, quint64 clipId)
{
    const TimelineData& data = m_ctx.project->timeline()->data();
    const ClipData* clip = editops::clipById(data, clipId);
    if (!clip)
        return;
    if (!clip->remix) {
        if (remix::canRemix(data, clipId)) {
            menu.addAction(
                tr("Remix Music"), m_controller, [this] { m_controller->remixMusic(); });
        }
        return;
    }
    const quint64 group = clip->remix->group;
    QMenu* sub = menu.addMenu(tr("Remix"));
    sub->setObjectName(QStringLiteral("RemixMenu"));
    QAction* mode = sub->addAction(tr("Remix Mode"));
    mode->setCheckable(true);
    mode->setChecked(m_controller->remixModes().contains(group));
    mode->setToolTip(tr("While on, dragging the end of the song rearranges its bars"));
    connect(mode, &QAction::toggled, this,
        [this, group](bool on) { m_controller->setRemixMode(group, on); });
    sub->addAction(tr("Another Version"), this, [this, clipId] {
        const bool done = runEdit(m_ctx.project, tr("Another Remix Version"),
            [clipId](TimelineData& d) { return remix::nextVersion(d, clipId); });
        if (!done)
            emit m_controller->editRefused(tr("There is no other version at this length."));
    });
    sub->addAction(tr("Restore Original Song"), this, [this, clipId] {
        runEdit(m_ctx.project, tr("Restore Original Song"),
            [clipId](TimelineData& d) { return remix::restoreRemix(d, clipId); });
    });
}

} // namespace kk
