// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/comp/CameraTrackerPanel.h"

#include "compositing/tracking/camera/CameraExport.h"
#include "core/NodeRegistry.h"
#include "core/Project.h"
#include "core/Timeline.h"
#include "playback/PlaybackEngine.h"
#include "ui/common/AppContext.h"
#include "ui/common/Metrics.h"
#include "ui/comp/CompSession.h"

#include <QDoubleSpinBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QProgressBar>
#include <QToolButton>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

namespace kk {

namespace {

QToolButton* makeButton(const QString& name, const QString& text, const QString& tip)
{
    auto* b = new QToolButton;
    b->setObjectName(name);
    b->setText(text);
    b->setToolTip(tip);
    b->setToolButtonStyle(Qt::ToolButtonTextOnly);
    return b;
}

} // namespace

CameraTrackerPanel::CameraTrackerPanel(AppContext& ctx, CompSession* session, QWidget* parent)
    : QWidget(parent)
    , m_ctx(ctx)
    , m_session(session)
{
    setObjectName(QStringLiteral("CameraTrackerPanel"));
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(metrics::kSpaceM, metrics::kSpaceS, metrics::kSpaceM, metrics::kSpaceS);
    const auto row = [layout] {
        auto* r = new QHBoxLayout;
        layout->addLayout(r);
        return r;
    };
    m_track = makeButton(QStringLiteral("CameraTrack"), tr("Auto Track"),
        tr("Find points all over the picture and follow them through the clip"));
    m_solve = makeButton(QStringLiteral("CameraSolve"), tr("Solve"),
        tr("Work out the camera's motion from the tracked points"));
    m_stop = makeButton(QStringLiteral("CameraCancel"), tr("Cancel"), tr("Stop; nothing is changed"));
    auto* top = row();
    top->addWidget(m_track);
    top->addWidget(m_solve);
    top->addStretch(1);
    top->addWidget(m_stop);
    m_bar = new QProgressBar;
    m_bar->setObjectName(QStringLiteral("CameraProgress"));
    m_bar->setRange(0, 100);
    m_bar->hide();
    layout->addWidget(m_bar);
    m_status = new QLabel;
    m_status->setObjectName(QStringLiteral("CameraStatus"));
    m_status->setWordWrap(true);
    layout->addWidget(m_status);

    m_selected = new QLabel;
    m_selected->setWordWrap(true);
    layout->addWidget(m_selected);
    m_delete = makeButton(QStringLiteral("CameraDelete"), tr("Delete Points"),
        tr("Remove the selected points (then solve again)"));
    m_ground = makeButton(QStringLiteral("CameraGround"), tr("Ground Plane"),
        tr("Make the selected points the floor of the scene (three or more)"));
    m_origin = makeButton(QStringLiteral("CameraOrigin"), tr("Set Origin"),
        tr("Put the centre of the scene in the middle of the selected points"));
    auto* points = row();
    points->addWidget(m_delete);
    points->addWidget(m_ground);
    points->addWidget(m_origin);
    points->addStretch(1);
    m_distance = new QDoubleSpinBox;
    m_distance->setObjectName(QStringLiteral("CameraDistance"));
    m_distance->setRange(0.001, 1000);
    m_distance->setDecimals(3);
    m_distance->setValue(1);
    m_distance->setToolTip(tr("The distance the two selected points are apart, in scene units"));
    m_setScale = makeButton(QStringLiteral("CameraScale"), tr("Set Scale"),
        tr("Scale the scene so that the two selected points are this far apart"));
    auto* sizes = row();
    sizes->addWidget(m_distance);
    sizes->addWidget(m_setScale);
    sizes->addStretch(1);
    m_export = makeButton(QStringLiteral("CameraExport"), tr("Export"),
        tr("Make an animated Camera3D, a point cloud and a Renderer3D over the footage"));
    auto* bottom = row();
    bottom->addWidget(m_export);
    bottom->addStretch(1);

    connect(m_track, &QToolButton::clicked, this, [this] { track(); });
    connect(m_solve, &QToolButton::clicked, this, [this] { solve(); });
    connect(m_stop, &QToolButton::clicked, this, &CameraTrackerPanel::cancel);
    connect(m_export, &QToolButton::clicked, this, [this] { exportScene(); });
    connect(m_ground, &QToolButton::clicked, this, [this] { groundPlane(); });
    connect(m_origin, &QToolButton::clicked, this, [this] { origin(); });
    connect(m_setScale, &QToolButton::clicked, this, [this] { setScaleDistance(m_distance->value()); });
    connect(m_delete, &QToolButton::clicked, this, [this] {
        if (!m_session || !m_node)
            return;
        const quint64 id = m_node;
        const QSet<int> gone = m_session->trackSelection();
        m_session->edit(tr("Delete Track Points"),
            [id, gone](Composition& c) { return camtrack::deleteTracks(c, id, gone); });
        m_session->setTrackSelection({});
    });
    connect(&m_runner, &camtrack::CameraTrackRunner::progress, m_bar, &QProgressBar::setValue);
    connect(&m_runner, &camtrack::CameraTrackRunner::tracked, this, &CameraTrackerPanel::onTracked);
    connect(&m_runner, &camtrack::CameraTrackRunner::solved, this, &CameraTrackerPanel::onSolved);
    if (session) {
        connect(session, &CompSession::clipChanged, this, [this] {
            m_notice.clear();
            if (m_session)
                m_session->setTrackSelection({});
            if (m_runner.isRunning()) {
                m_discard = true;
                m_runner.cancel();
            }
        });
        connect(session, &CompSession::compositionChanged, this, &CameraTrackerPanel::updateState);
        connect(session, &CompSession::selectionChanged, this, &CameraTrackerPanel::updateState);
        connect(session, &CompSession::trackSelectionChanged, this, &CameraTrackerPanel::updateState);
    }
    updateState();
}

void CameraTrackerPanel::setNode(quint64 nodeId)
{
    if (nodeId != m_node) {
        m_node = nodeId;
        m_notice.clear();
        if (m_session)
            m_session->setTrackSelection({});
    }
    updateState();
}

QString CameraTrackerPanel::statusText() const
{
    return m_status->text();
}

std::optional<camtrack::CameraData> CameraTrackerPanel::data() const
{
    const CompNode* n = m_session ? m_session->composition().node(m_node) : nullptr;
    return n ? camtrack::nodeData(*n) : std::nullopt;
}

QString CameraTrackerPanel::describe() const
{
    using camtrack::SolveStatus;
    if (!m_cached)
        return tr("Press Auto Track, then Solve.");
    const camtrack::CameraData& d = *m_cached;
    switch (d.solve.status) {
    case SolveStatus::None:
        return tr("%1 points tracked over %2 frames. Press Solve.")
            .arg(d.tracks.tracks.size())
            .arg(d.tracks.frames);
    case SolveStatus::TooFewPoints:
        return tr("Not enough points could be followed. Use a shot with more detail and less blur, "
                  "raise Features or lower Minimum Track Length.");
    case SolveStatus::TooLittleParallax:
        return tr("The camera moves too little for depth to be worked out. Film while walking "
                  "sideways past near and far things.");
    case SolveStatus::Failed:
    case SolveStatus::Cancelled:
        return tr("The camera could not be solved. Check the focal length and film gate, leave "
                  "moving things out with an Exclude Mask, and avoid zooming and motion blur.");
    case SolveStatus::RotationOnly:
        return tr("Tripod pan: only the turning of the camera was solved (average error %1 px). "
                  "Objects stay in place, but there is no depth, so no ground plane or scale.")
            .arg(d.solve.averageError, 0, 'f', 2);
    case SolveStatus::Ok:
        break;
    }
    const int quality = camtrack::solveQuality(d.solve.averageError, d.tracks.width);
    QString text = quality == 0 ? tr("Good solve: average error %1 px.")
        : quality == 1          ? tr("Usable solve: average error %1 px.")
                                : tr("Poor solve: average error %1 px. Delete the red points and "
                                     "solve again, or turn on Refine Lens Distortion.");
    text = text.arg(d.solve.averageError, 0, 'f', 2);
    const CompNode* n = m_session ? m_session->composition().node(m_node) : nullptr;
    const double gate = n ? n->params.staticValue(nodekeys::CamFilmGate, QStringLiteral("36")).toString().toDouble() : 36;
    text += QLatin1Char(' ')
        + tr("Focal length %1 mm, lens distortion %2.")
              .arg(d.solve.focalPx * gate / std::max(1, d.tracks.width), 0, 'f', 1)
              .arg(d.solve.k1, 0, 'f', 3);
    if (d.solve.focalUncertain)
        text += QLatin1Char(' ')
            + tr("This motion does not show the focal length, so the value you gave was used.");
    return text;
}

void CameraTrackerPanel::updateState()
{
    const CompNode* n = m_session ? m_session->composition().node(m_node) : nullptr;
    const QString text = n ? n->params.staticValue(nodekeys::CamData).toString() : QString();
    if (text != m_cachedText) {
        m_cachedText = text;
        m_cached = camtrack::CameraData::decode(text);
        m_notice.clear();
    }
    const bool running = m_runner.isRunning();
    const bool editable = n && !n->locked;
    const bool tracked = m_cached && !m_cached->tracks.tracks.empty();
    const bool solved = m_cached && m_cached->solve.ok();
    const bool depth = solved && m_cached->solve.status == camtrack::SolveStatus::Ok;
    const int selected = m_session ? int(m_session->trackSelection().size()) : 0;
    m_track->setEnabled(editable && !running && m_ctx.playback);
    m_solve->setEnabled(editable && !running && tracked);
    m_stop->setEnabled(running);
    m_delete->setEnabled(editable && !running && selected > 0);
    m_ground->setEnabled(editable && !running && depth && selected >= 3);
    m_origin->setEnabled(editable && !running && solved && selected >= 1);
    m_setScale->setEnabled(editable && !running && depth && selected == 2);
    m_distance->setEnabled(m_setScale->isEnabled());
    m_export->setEnabled(editable && !running && solved);
    m_bar->setVisible(running);
    m_selected->setText(selected ? tr("%n point(s) selected", nullptr, selected)
                                 : tr("Click or drag over points in the viewer to select them."));
    m_selected->setVisible(tracked);
    if (!running)
        m_status->setText(m_notice.isEmpty() ? describe() : m_notice);
}

bool CameraTrackerPanel::track()
{
    const CompNode* n = m_session ? m_session->composition().node(m_node) : nullptr;
    if (!n || n->type != nodetypes::CameraTracker || n->locked || m_runner.isRunning())
        return false;
    const auto fail = [this](const QString& why) {
        m_notice = why;
        updateState();
        return false;
    };
    if (!m_ctx.playback || !m_ctx.playback->compositor() || !m_session->isStored())
        return fail(tr("Tracking needs the playback engine."));
    const NodeLink link = n->inputs.value(nodeports::Input);
    if (!link.isConnected())
        return fail(tr("Connect a picture to the Camera Tracker's input first."));
    const QSize frame = m_session->frameSize();
    if (frame.isEmpty() || m_session->compFrameCount() < 2)
        return fail(tr("The clip is too short to track."));
    camtrack::FeatureJob job;
    job.frames = m_session->compFrameCount();
    job.features = int(std::lround(n->params.value(nodekeys::CamFeatures, 0, 300.0)));
    job.minLength = int(std::lround(n->params.value(nodekeys::CamMinLength, 0, 8.0)));
    const double scale = std::min(1.0, 1280.0 / frame.width());
    const QSize outSize(std::max(16, int(frame.width() * scale)), std::max(16, int(frame.height() * scale)));
    const quint64 clipId = m_session->clipId();
    PlaybackEngine* engine = m_ctx.playback;
    const auto timeline = m_ctx.project->timeline()->snapshot();
    const auto render = [&](quint64 node) {
        const quint64 id = node == m_session->composition().mediaOutId ? 0 : node;
        return [engine, timeline, clipId, id, outSize](int64_t f) {
            return engine->renderCompositionNode(timeline, clipId, id, f, outSize, OutputImage);
        };
    };
    job.source = render(link.nodeId);
    const NodeLink mask = n->inputs.value(nodeports::TrackMask);
    if (mask.isConnected())
        job.exclude = render(mask.nodeId);
    m_runNode = m_node;
    m_discard = false;
    m_notice.clear();
    if (!m_runner.track(std::move(job)))
        return false;
    updateState();
    m_status->setText(tr("Tracking..."));
    return true;
}

void CameraTrackerPanel::onTracked(bool ok)
{
    if (!ok || m_discard || !m_session) {
        m_notice = m_discard ? QString() : tr("Tracking was stopped; nothing was changed.");
        updateState();
        return;
    }
    camtrack::CameraData result;
    result.tracks = m_runner.trackResult();
    const quint64 id = m_runNode;
    m_session->setTrackSelection({});
    m_session->edit(tr("Auto Track"), [id, result](Composition& c) {
        CompNode* node = c.node(id);
        if (!node || node->locked)
            return false;
        camtrack::storeData(*node, result, true);
        return true;
    });
    updateState();
}

bool CameraTrackerPanel::solve()
{
    const CompNode* n = m_session ? m_session->composition().node(m_node) : nullptr;
    const std::optional<camtrack::CameraData> d = data();
    if (!n || n->locked || m_runner.isRunning() || !d || d->tracks.tracks.empty())
        return false;
    camtrack::SolveOptions options;
    const double gate = n->params.staticValue(nodekeys::CamFilmGate, QStringLiteral("36")).toString().toDouble();
    options.focalPx = n->params.value(nodekeys::FocalLength, 0, 30.0) / std::max(1.0, gate) * d->tracks.width;
    options.refineFocal = n->params.staticValue(nodekeys::CamRefineFocal, true).toBool();
    options.refineK1 = n->params.staticValue(nodekeys::CamRefineLens, false).toBool();
    options.k1 = n->params.value(nodekeys::LensK1, 0, 0.0);
    m_runNode = m_node;
    m_discard = false;
    m_notice.clear();
    if (!m_runner.solve(d->tracks, options))
        return false;
    m_bar->setValue(0);
    updateState();
    m_status->setText(tr("Solving..."));
    return true;
}

void CameraTrackerPanel::onSolved()
{
    const camtrack::SolveResult result = m_runner.solveResult();
    if (m_discard || !m_session || result.status == camtrack::SolveStatus::Cancelled) {
        m_notice = m_discard ? QString() : tr("Solving was stopped; nothing was changed.");
        updateState();
        return;
    }
    const quint64 id = m_runNode;
    m_session->edit(tr("Solve Camera"), [id, result](Composition& c) {
        CompNode* node = c.node(id);
        if (!node || node->locked)
            return false;
        std::optional<camtrack::CameraData> d = camtrack::nodeData(*node);
        if (!d || int(result.cameras.size()) != d->tracks.frames)
            return false;
        // A new solve starts from its own ground again.
        d->solve = result;
        d->scale = 1;
        d->turn = {};
        d->shift = {};
        camtrack::storeData(*node, *d, false);
        return true;
    });
    updateState();
}

void CameraTrackerPanel::cancel()
{
    m_runner.cancel();
}

bool CameraTrackerPanel::changeData(
    const QString& label, const std::function<bool(camtrack::CameraData&)>& change)
{
    if (!m_session || m_runner.isRunning())
        return false;
    const quint64 id = m_node;
    return m_session->edit(label, [id, &change](Composition& c) {
        CompNode* node = c.node(id);
        if (!node || node->locked)
            return false;
        std::optional<camtrack::CameraData> d = camtrack::nodeData(*node);
        if (!d || !change(*d))
            return false;
        camtrack::storeData(*node, *d, false);
        // An export that is there follows the change.
        if (!node->params.staticValue(nodekeys::CamExport).toString().isEmpty())
            camtrack::exportCamera(c, id);
        return true;
    });
}

bool CameraTrackerPanel::groundPlane()
{
    if (!m_session)
        return false;
    const QSet<int> ids = m_session->trackSelection();
    return changeData(tr("Set Ground Plane"),
        [&ids](camtrack::CameraData& d) { return camtrack::setGroundPlane(d, ids); });
}

bool CameraTrackerPanel::origin()
{
    if (!m_session)
        return false;
    const QSet<int> ids = m_session->trackSelection();
    return changeData(tr("Set Origin"),
        [&ids](camtrack::CameraData& d) { return camtrack::setOrigin(d, ids); });
}

bool CameraTrackerPanel::setScaleDistance(double distance)
{
    if (!m_session)
        return false;
    const QSet<int> ids = m_session->trackSelection();
    return changeData(tr("Set Scale"), [&ids, distance](camtrack::CameraData& d) {
        return camtrack::setScale(d, ids, distance);
    });
}

bool CameraTrackerPanel::exportScene()
{
    if (!m_session || m_runner.isRunning())
        return false;
    const quint64 id = m_node;
    return m_session->edit(tr("Export Camera"),
        [id](Composition& c) { return camtrack::exportCamera(c, id); });
}

} // namespace kk
