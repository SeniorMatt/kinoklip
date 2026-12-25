// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/comp/CompMaskTrack.h"

#include "playback/PlaybackEngine.h"
#include "core/Project.h"
#include "core/Timeline.h"
#include "ui/common/AppContext.h"
#include "ui/common/Metrics.h"
#include "ui/comp/CompSession.h"

#include <QCheckBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QToolButton>
#include <QVBoxLayout>

namespace kk {

CompMaskTrackPanel::CompMaskTrackPanel(AppContext& ctx, CompSession* session, QWidget* parent)
    : QWidget(parent)
    , m_ctx(ctx)
    , m_session(session)
{
    setObjectName(QStringLiteral("CompMaskTrack"));
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(
        metrics::kSpaceM, metrics::kSpaceS, metrics::kSpaceM, metrics::kSpaceS);
    auto* row = new QHBoxLayout;
    row->addWidget(new QLabel(tr("Follow Subject")));
    m_track = new QToolButton;
    m_track->setObjectName(QStringLiteral("CompMaskTrackRun"));
    m_track->setText(tr("Track"));
    m_track->setToolTip(tr("Make this mask follow the subject under it: tracks from the playhead "
                           "to the end of the clip and back to its start, then keys the mask"));
    row->addWidget(m_track);
    m_stop = new QToolButton;
    m_stop->setObjectName(QStringLiteral("CompMaskTrackStop"));
    m_stop->setText(tr("Cancel"));
    row->addWidget(m_stop);
    row->addStretch(1);
    layout->addLayout(row);
    auto* how = new QHBoxLayout;
    m_perspective = new QCheckBox(tr("3D"));
    m_perspective->setObjectName(QStringLiteral("CompMaskTrack3d"));
    m_perspective->setToolTip(tr("Follow in perspective: every point of the shape moves with "
                                 "the tracked surface (a rectangle or ellipse becomes a Bezier "
                                 "shape)"));
    how->addWidget(m_perspective);
    m_keep = new QCheckBox(tr("Keep Keys"));
    m_keep->setObjectName(QStringLiteral("CompMaskTrackKeep"));
    m_keep->setToolTip(
        tr("Add the track to the keyframes the mask already has instead of replacing them"));
    how->addWidget(m_keep);
    how->addStretch(1);
    layout->addLayout(how);
    m_status = new QLabel;
    m_status->setObjectName(QStringLiteral("CompMaskTrackStatus"));
    m_status->setWordWrap(true);
    layout->addWidget(m_status);
    connect(m_track, &QToolButton::clicked, this, [this] { track(); });
    connect(m_stop, &QToolButton::clicked, this, [this] { stop(); });
    connect(&m_runner, &tracking::TrackerRunner::finished, this, &CompMaskTrackPanel::onFinished);
    connect(&m_runner, &tracking::TrackerRunner::progress, this, [this] { updateState(); });
    if (session) {
        connect(session, &CompSession::compositionChanged, this, &CompMaskTrackPanel::updateState);
        connect(session, &CompSession::clipChanged, this, [this] {
            m_message.clear();
            if (isRunning()) {
                m_discard = true;
                stop();
            }
        });
    }
    updateState();
}

void CompMaskTrackPanel::setNode(quint64 nodeId)
{
    m_node = nodeId;
    updateState();
}

QString CompMaskTrackPanel::statusText() const
{
    return m_status->text();
}

void CompMaskTrackPanel::updateState()
{
    const bool mine = isRunning() && m_runNode == m_node;
    const CompNode* n = m_session ? m_session->composition().node(m_node) : nullptr;
    m_track->setEnabled(n && !n->locked && !isRunning());
    m_stop->setVisible(mine);
    QString text;
    if (mine)
        text = tr("Tracking... %1 frames").arg(m_samples.size() + m_runner.samples().size());
    else if (m_messageNode == m_node)
        text = m_message;
    m_status->setText(text);
    m_status->setVisible(!text.isEmpty());
}

bool CompMaskTrackPanel::startRun(bool forward, QString* why)
{
    if (!m_session)
        return false;
    const QSize frame = m_session->frameSize();
    auto plan = tracking::planCompMaskTrack(m_session->composition(), m_runNode, m_start,
        m_session->compFrameCount(), frame, forward, why);
    if (!plan)
        return false;
    m_forward = forward;
    tracking::TrackJob job = std::move(plan->job);
    const double scale = std::min(1.0, 640.0 / frame.width());
    const QSize size(
        std::max(16, int(frame.width() * scale)), std::max(16, int(frame.height() * scale)));
    const quint64 source = plan->sourceNode;
    if (m_override) {
        job.source = [from = m_override, source, size](int64_t f) { return from(source, f, size); };
    } else {
        PlaybackEngine* engine = m_ctx.playback;
        const auto timeline = m_ctx.project->timeline()->snapshot();
        const quint64 clipId = m_session->clipId();
        const quint64 renderId = source == m_session->composition().mediaOutId ? 0 : source;
        job.source = [engine, timeline, clipId, renderId, size](int64_t f) {
            return engine->renderCompositionNode(
                timeline, clipId, renderId, f, size, OutputImage);
        };
    }
    return m_runner.start(std::move(job));
}

bool CompMaskTrackPanel::track()
{
    if (isRunning() || !m_session || !m_session->composition().node(m_node))
        return false;
    m_messageNode = m_node;
    m_message.clear();
    if (!m_override
        && (!m_ctx.playback || !m_ctx.playback->compositor() || !m_session->isStored())) {
        m_message = tr("Tracking needs the playback engine.");
        updateState();
        return false;
    }
    m_runNode = m_node;
    m_start = m_session->compFrame();
    m_samples.clear();
    m_discard = false;
    // Forward first (to the end of the clip), then back (to its start): the keys cover the clip.
    QString why;
    if (!startRun(true, &why) && !startRun(false, &why)) {
        m_runNode = 0;
        m_message = tr("Cannot track: %1.").arg(why.isEmpty() ? tr("nothing to track") : why);
        updateState();
        return false;
    }
    updateState();
    return true;
}

void CompMaskTrackPanel::stop()
{
    if (m_runner.isRunning())
        m_runner.stop();
}

void CompMaskTrackPanel::onFinished(tracking::TrackOutcome outcome, const QString& reason)
{
    if (!m_runNode)
        return;
    const auto& found = m_runner.samples();
    m_samples.insert(m_samples.end(), found.begin(), found.end());
    QString why;
    // The forward run is done: go back from the same frame, unless the user stopped it.
    if (m_forward && !m_discard && outcome != tracking::TrackOutcome::Stopped
        && startRun(false, &why)) {
        updateState();
        return;
    }
    const quint64 id = m_runNode;
    m_runNode = 0;
    if (m_discard || !m_session) {
        updateState();
        return;
    }
    if (m_samples.size() < 2) {
        m_message = outcome == tracking::TrackOutcome::Stopped
            ? tr("Tracking cancelled. The mask is unchanged.")
            : tr("Tracking failed: %1").arg(reason.isEmpty() ? tr("nothing was found.") : reason);
        updateState();
        return;
    }
    tracking::FollowOptions o;
    o.perspective = m_perspective->isChecked();
    o.keepKeys = m_keep->isChecked();
    const auto samples = m_samples;
    const int64_t start = m_start;
    const QSize frame = m_session->frameSize();
    const bool stored = m_session->edit(tr("Follow Subject"), [&](Composition& c) {
        CompNode* n = c.node(id);
        return n && tracking::storeCompMaskTrack(*n, samples, start, frame, o);
    });
    m_message = !stored ? tr("The mask could not be keyed.")
        : outcome == tracking::TrackOutcome::Stopped
        ? tr("Tracking stopped. Keys up to there: %1 frames.").arg(samples.size())
        : tr("The mask follows its subject (%1 frames tracked).").arg(samples.size());
    updateState();
}

} // namespace kk
