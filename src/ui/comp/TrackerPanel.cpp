// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/comp/TrackerPanel.h"

#include "compositing/tracking/TrackStore.h"
#include "core/NodeRegistry.h"
#include "core/Project.h"
#include "core/Timeline.h"
#include "playback/PlaybackEngine.h"
#include "ui/common/AppContext.h"
#include "ui/common/Metrics.h"
#include "ui/comp/CompSession.h"

#include <QComboBox>
#include <QHBoxLayout>
#include <QPolygonF>
#include <QLabel>
#include <QProgressBar>
#include <QSignalBlocker>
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
    b->setAutoRaise(true);
    b->setToolButtonStyle(Qt::ToolButtonTextOnly);
    return b;
}

QTransform toTransform(const tracking::Homography& h)
{
    return QTransform(h.m[0], h.m[3], h.m[6], h.m[1], h.m[4], h.m[7], h.m[2], h.m[5], h.m[8]);
}

tracking::PlanarLayers layersOf(const CompNode& n)
{
    return tracking::decodeLayers(
        n.params.staticValue(nodekeys::PlanarLayerList, QString()).toString());
}

int activeLayerOf(const CompNode& n, const tracking::PlanarLayers& layers)
{
    return std::clamp(int(std::lround(n.params.value(nodekeys::PlanarActiveLayer, 0, 0))), 0,
        std::max(0, int(layers.size()) - 1));
}

} // namespace

TrackerPanel::TrackerPanel(AppContext& ctx, CompSession* session, QWidget* parent)
    : QWidget(parent)
    , m_ctx(ctx)
    , m_session(session)
{
    setObjectName(QStringLiteral("TrackerPanel"));
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(
        metrics::kSpaceM, metrics::kSpaceS, metrics::kSpaceM, metrics::kSpaceS);
    auto* row = new QHBoxLayout;
    m_backward = makeButton(QStringLiteral("TrackBackward"), QStringLiteral("◀ ") + tr("Track"),
        tr("Track backward from the playhead"));
    m_stop = makeButton(QStringLiteral("TrackStop"), QStringLiteral("■ ") + tr("Stop"),
        tr("Stop tracking (the frames tracked so far are kept)"));
    m_forward = makeButton(QStringLiteral("TrackForward"), tr("Track") + QStringLiteral(" ▶"),
        tr("Track forward from the playhead"));
    m_clear = makeButton(QStringLiteral("TrackClear"), tr("Clear"),
        tr("Remove the tracked positions (the point stays where it is now)"));
    for (QToolButton* b : {m_backward, m_stop, m_forward})
        row->addWidget(b);
    row->addStretch(1);
    row->addWidget(m_clear);
    layout->addLayout(row);
    m_planar = new QWidget;
    auto* planarLayout = new QVBoxLayout(m_planar);
    planarLayout->setContentsMargins(0, 0, 0, 0);
    auto* analysis = new QHBoxLayout;
    m_draw = makeButton(QStringLiteral("PlanarDrawShape"), tr("Draw Shape"),
        tr("Draw a spline around a flat area in the viewer: click its points, then the first "
           "point again (or press Enter)"));
    m_analyze = makeButton(QStringLiteral("PlanarAnalyze"), tr("Analyze Clip"),
        tr("Track the whole clip, forward and backward"));
    analysis->addWidget(m_draw);
    analysis->addWidget(m_analyze);
    analysis->addStretch(1);
    planarLayout->addLayout(analysis);
    auto* layerRow = new QHBoxLayout;
    m_layer = new QComboBox;
    m_layer->setObjectName(QStringLiteral("PlanarLayer"));
    m_layer->setToolTip(tr("The shape layers, the front one first. A layer is not tracked where "
                           "a layer above covers it"));
    m_up = makeButton(QStringLiteral("PlanarLayerUp"), QStringLiteral("▲"),
        tr("Move the layer in front"));
    m_down = makeButton(QStringLiteral("PlanarLayerDown"), QStringLiteral("▼"),
        tr("Move the layer behind"));
    m_remove = makeButton(QStringLiteral("PlanarLayerDelete"), tr("Delete"),
        tr("Remove the layer and its shape"));
    layerRow->addWidget(m_layer, 1);
    layerRow->addWidget(m_up);
    layerRow->addWidget(m_down);
    layerRow->addWidget(m_remove);
    planarLayout->addLayout(layerRow);
    layout->addWidget(m_planar);
    connect(m_draw, &QToolButton::clicked, this, [this] {
        if (m_session && m_node)
            m_session->requestDrawPolygon();
    });
    connect(m_analyze, &QToolButton::clicked, this, [this] { analyze(); });
    connect(m_up, &QToolButton::clicked, this, [this] { moveLayer(-1); });
    connect(m_down, &QToolButton::clicked, this, [this] { moveLayer(1); });
    connect(m_remove, &QToolButton::clicked, this, &TrackerPanel::removeLayer);
    connect(m_layer, &QComboBox::activated, this, [this](int index) {
        const quint64 id = m_node;
        if (m_session) {
            m_session->edit(tr("Select Layer"), [id, index](Composition& c) {
                CompNode* n = c.node(id);
                if (!n)
                    return false;
                n->params.setBase(nodekeys::PlanarActiveLayer, index);
                return true;
            });
        }
    });
    m_bar = new QProgressBar;
    m_bar->setObjectName(QStringLiteral("TrackProgress"));
    m_bar->setRange(0, 100);
    m_bar->setTextVisible(true);
    m_bar->hide();
    layout->addWidget(m_bar);
    m_status = new QLabel;
    m_status->setObjectName(QStringLiteral("TrackStatus"));
    m_status->setWordWrap(true);
    layout->addWidget(m_status);

    connect(m_backward, &QToolButton::clicked, this, [this] { track(false); });
    connect(m_forward, &QToolButton::clicked, this, [this] { track(true); });
    connect(m_stop, &QToolButton::clicked, this, &TrackerPanel::stop);
    connect(m_clear, &QToolButton::clicked, this, [this] {
        if (!m_session || !m_node)
            return;
        const quint64 id = m_node;
        const int64_t frame = m_session->compFrame();
        const CompNode* n = m_session->composition().node(id);
        // A Tracker with several patterns clears the active one.
        const int pattern = n ? std::clamp(int(int(std::lround(n->params.value(nodekeys::ActivePattern, 0, 1)))),
                                    1, nodekeys::kMaxPatterns)
                              : 1;
        m_session->edit(tr("Clear Track %1").arg(n ? n->name : QString()),
            [id, frame, pattern](Composition& c) {
                CompNode* node = c.node(id);
                if (!node || node->locked)
                    return false;
                tracking::clearTrack(*node, frame, pattern);
                return true;
            });
    });
    connect(&m_runner, &tracking::TrackerRunner::progress, this, [this](int done, int total) {
        m_bar->setRange(0, std::max(1, m_passes.isEmpty() ? total : int(m_allFrames)));
        m_bar->setValue(int(m_done) + done);
    });
    connect(&m_runner, &tracking::TrackerRunner::sampleReady, this,
        [this](const tracking::TrackSample& s) {
            if (m_session)
                m_session->seekCompFrame(s.frame);
        });
    connect(&m_runner, &tracking::TrackerRunner::finished, this, &TrackerPanel::onFinished);
    if (session) {
        connect(session, &CompSession::clipChanged, this, [this] {
            if (isRunning()) {
                m_discard = true;
                stop();
            }
        });
        connect(session, &CompSession::compositionChanged, this, &TrackerPanel::updateState);
        connect(session, &CompSession::selectionChanged, this, &TrackerPanel::updateState);
    }
    updateState();
}

void TrackerPanel::setNode(quint64 nodeId)
{
    m_node = nodeId;
    updateState();
}

QString TrackerPanel::statusText() const
{
    return m_status->text();
}

void TrackerPanel::setStatus(const QString& text)
{
    m_status->setText(text);
}

void TrackerPanel::updateState()
{
    const CompNode* n = m_session ? m_session->composition().node(m_node) : nullptr;
    const bool running = isRunning();
    const bool editable = n && !n->locked && m_ctx.playback;
    const bool planar = n && n->type == nodetypes::PlanarTracker;
    const tracking::PlanarLayers layers = planar ? layersOf(*n) : tracking::PlanarLayers();
    // With shape layers the surface is carried by Analyze Clip.
    m_backward->setEnabled(editable && !running && layers.isEmpty());
    m_forward->setEnabled(editable && !running && layers.isEmpty());
    m_planar->setVisible(planar);
    m_draw->setEnabled(editable && !running);
    m_analyze->setEnabled(editable && !running);
    const int active = planar ? activeLayerOf(*n, layers) : 0;
    {
        const QSignalBlocker block(m_layer);
        m_layer->clear();
        for (const tracking::PlanarLayer& layer : layers)
            m_layer->addItem(layer.name);
        m_layer->setCurrentIndex(layers.isEmpty() ? -1 : active);
    }
    m_layer->setEnabled(editable && !running && !layers.isEmpty());
    m_up->setEnabled(editable && !running && active > 0);
    m_down->setEnabled(editable && !running && active + 1 < layers.size());
    m_remove->setEnabled(editable && !running && !layers.isEmpty());
    m_stop->setEnabled(running);
    // The point tracker's track is its X key; the planar tracker's its first corner's.
    const QString trackKey = n && n->type == nodetypes::PlanarTracker
        ? nodekeys::planarCorner(0, false)
        : nodekeys::patternKey(
            n ? std::clamp(int(int(std::lround(n->params.value(nodekeys::ActivePattern, 0, 1)))), 1,
                    nodekeys::kMaxPatterns)
              : 1,
            false);
    m_clear->setEnabled(
        n && !n->locked && !running && n->params.values.value(trackKey).isAnimated());
    m_bar->setVisible(running && m_runNode == m_node);
}

bool TrackerPanel::prepareJob(tracking::TrackJob& job, int64_t first, int64_t last)
{
    const CompNode* n = m_session ? m_session->composition().node(m_node) : nullptr;
    const bool planar = n && n->type == nodetypes::PlanarTracker;
    if (!n || (n->type != nodetypes::Tracker && !planar) || n->locked)
        return false;
    if (!m_ctx.playback || !m_ctx.playback->compositor() || !m_session->isStored()) {
        setStatus(tr("Tracking needs the playback engine."));
        return false;
    }
    // The picture to follow: the tracking source if connected, else the node's own input.
    quint64 sourceNode = 0;
    for (const QString& port : {nodeports::Source, nodeports::Input}) {
        const NodeLink link = n->inputs.value(port);
        if (link.isConnected()) {
            sourceNode = link.nodeId;
            break;
        }
    }
    if (!sourceNode) {
        setStatus(tr("Connect a picture to the tracker's input first."));
        return false;
    }
    const QSize frame = m_session->frameSize();
    if (frame.isEmpty())
        return false;
    job.firstFrame = first;
    job.lastFrame = last;
    job.preprocess = tracking::preprocessFromParams(n->params);
    job.patternFraction = n->params.value(nodekeys::PatternSize, 0, 48.0) / frame.width();
    job.searchFraction = n->params.value(nodekeys::SearchSize, 0, 160.0) / frame.width();
    if (planar) {
        // Pattern Size is the side of a patch, Search Size the side of the box it may move in.
        job.planar = true;
        job.allowScale = n->params.staticValue(nodekeys::PlanarScale, true).toBool();
        job.allowRotation = n->params.staticValue(nodekeys::PlanarRotation, true).toBool();
        job.allowShear = n->params.staticValue(nodekeys::PlanarShear, true).toBool();
        job.allowPerspective = n->params.staticValue(nodekeys::PlanarPerspective, true).toBool();
    }
    // Analysis size: the timeline resolution, at most 960 wide (the engine may lower it further).
    const double scale = std::min(1.0, 960.0 / frame.width());
    const QSize outSize(
        std::max(16, int(frame.width() * scale)), std::max(16, int(frame.height() * scale)));
    const quint64 clipId = m_session->clipId();
    const quint64 renderId = sourceNode == m_session->composition().mediaOutId ? 0 : sourceNode;
    PlaybackEngine* engine = m_ctx.playback;
    const auto timeline = m_ctx.project->timeline()->snapshot();
    job.source = [engine, timeline, clipId, renderId, outSize](int64_t f) {
        return engine->renderCompositionNode(timeline, clipId, renderId, f, outSize, OutputImage);
    };
    // The Track Mask of a Planar Tracker: rendered like the picture, frame by frame.
    const NodeLink maskLink = n->inputs.value(nodeports::TrackMask);
    if (planar && maskLink.isConnected()) {
        const quint64 maskId = maskLink.nodeId;
        job.maskSource = [engine, timeline, clipId, maskId, outSize](int64_t f) {
            return engine->renderCompositionNode(
                timeline, clipId, maskId, f, outSize, OutputImage);
        };
    }
    return true;
}

bool TrackerPanel::track(bool forward)
{
    m_discard = false;
    const CompNode* n = m_session ? m_session->composition().node(m_node) : nullptr;
    const bool planar = n && n->type == nodetypes::PlanarTracker;
    if (!n || isRunning())
        return false;
    const int64_t start = m_session->compFrame();
    const int64_t last = forward ? m_session->compFrameCount() - 1 : 0;
    if (start == last) {
        setStatus(forward ? tr("The playhead is on the last frame.")
                          : tr("The playhead is on the first frame."));
        return false;
    }
    tracking::TrackJob job;
    if (!prepareJob(job, start, last))
        return false;
    // A Tracker with several patterns tracks the active one.
    m_runPattern = planar ? 1
                          : std::clamp(int(int(std::lround(n->params.value(nodekeys::ActivePattern, 0, 1)))),
                                1, nodekeys::kMaxPatterns);
    job.startU = n->params.value(nodekeys::patternKey(m_runPattern, false), start, 0.5);
    job.startV = n->params.value(nodekeys::patternKey(m_runPattern, true), start, 0.5);
    if (planar) {
        for (int i = 0; i < nodekeys::kPlanarCorners; ++i) {
            job.startCorners[size_t(2 * i)]
                = tracking::surfaceCorner(n->params, i, false, start, 0.5);
            job.startCorners[size_t(2 * i + 1)]
                = tracking::surfaceCorner(n->params, i, true, start, 0.5);
        }
    }
    m_runNode = m_node;
    m_runStart = start;
    setStatus(forward ? tr("Tracking forward...") : tr("Tracking backward..."));
    if (!m_runner.start(std::move(job)))
        return false;
    updateState();
    return true;
}

bool TrackerPanel::analyze()
{
    m_discard = false;
    const CompNode* n = m_session ? m_session->composition().node(m_node) : nullptr;
    if (!n || n->type != nodetypes::PlanarTracker || isRunning())
        return false;
    const int64_t end = m_session->compFrameCount() - 1;
    if (end < 1)
        return false;
    m_layers = layersOf(*n);
    m_surfaceSamples.clear();
    m_runPattern = 1;
    m_runNode = m_node;
    QVector<Pass> passes;
    const auto both = [&](int layer, int64_t from) {
        if (from < end)
            passes.append({layer, from, end});
        if (from > 0)
            passes.append({layer, from, 0});
    };
    if (m_layers.isEmpty()) {
        m_runStart = m_session->compFrame();
        both(-1, m_runStart);
    } else {
        // Front layers first: the ones behind are tracked around them.
        for (int i = 0; i < m_layers.size(); ++i) {
            tracking::PlanarLayer& layer = m_layers[i];
            layer.track.clear();
            layer.box = tracking::shapeBox(layer);
            both(i, std::clamp<int64_t>(layer.refFrame, 0, end));
        }
        m_runStart = m_layers[activeLayerOf(*n, m_layers)].refFrame;
    }
    m_analysisProblem.clear();
    m_done = 0;
    m_allFrames = 0;
    for (const Pass& pass : std::as_const(passes))
        m_allFrames += std::abs(pass.last - pass.first) + 1;
    m_passes = passes;
    setStatus(tr("Analyzing the clip..."));
    startPass();
    updateState();
    return isRunning();
}

void TrackerPanel::startPass()
{
    const CompNode* n = m_session ? m_session->composition().node(m_runNode) : nullptr;
    if (!n || m_passes.isEmpty()) {
        finishAnalysis(QString());
        return;
    }
    const Pass pass = m_passes.first();
    tracking::TrackJob job;
    if (!prepareJob(job, pass.first, pass.last)) {
        m_passes.clear();
        updateState();
        return;
    }
    if (pass.layer < 0) {
        for (int i = 0; i < nodekeys::kPlanarCorners; ++i) {
            job.startCorners[size_t(2 * i)]
                = tracking::surfaceCorner(n->params, i, false, pass.first, 0.5);
            job.startCorners[size_t(2 * i + 1)]
                = tracking::surfaceCorner(n->params, i, true, pass.first, 0.5);
        }
    } else {
        const std::array<double, 4>& b = m_layers[pass.layer].box; // left, bottom, right, top
        job.startCorners = {b[0], b[3], b[2], b[3], b[2], b[1], b[0], b[1]};
        const tracking::PlanarLayers layers = m_layers;
        const int index = pass.layer;
        job.shapeMask
            = [layers, index](int64_t f, const tracking::Homography& motion, QSize size) {
                  const QTransform moved = toTransform(motion);
                  return tracking::layerMatte(layers, index, f, size, &moved);
              };
    }
    if (!m_runner.start(std::move(job)))
        finishAnalysis(QString());
}

void TrackerPanel::finishAnalysis(const QString& status)
{
    m_passes.clear();
    const CompNode* n = m_session ? m_session->composition().node(m_runNode) : nullptr;
    if (!m_discard && n) {
        const quint64 id = m_runNode;
        const tracking::PlanarLayers layers = m_layers;
        std::vector<tracking::TrackSample> surface = m_surfaceSamples;
        const int64_t start = m_runStart;
        if (!layers.isEmpty()) {
            // The surface rides on the active layer.
            const tracking::PlanarLayer& layer = layers[activeLayerOf(*n, layers)];
            const QSizeF size = m_session->frameSize();
            QPolygonF here;
            for (int i = 0; i < nodekeys::kPlanarCorners; ++i) {
                here << QPointF(
                    tracking::surfaceCorner(n->params, i, false, layer.refFrame, 0.5)
                        * size.width(),
                    (1 - tracking::surfaceCorner(n->params, i, true, layer.refFrame, 0.5))
                        * size.height());
            }
            surface.clear();
            for (const auto& entry : layer.track) {
                const QPolygonF moved
                    = tracking::layerMotion(layer, entry.first, size).map(here);
                tracking::TrackSample s;
                s.frame = entry.first;
                s.planar = true;
                for (int i = 0; i < nodekeys::kPlanarCorners; ++i) {
                    s.corners[size_t(2 * i)] = moved[i].x() / size.width();
                    s.corners[size_t(2 * i + 1)] = 1 - moved[i].y() / size.height();
                }
                surface.push_back(s);
            }
        }
        m_session->edit(tr("Analyze %1").arg(n->name),
            [id, layers, surface, start](Composition& c) {
                CompNode* node = c.node(id);
                if (!node || node->locked)
                    return false;
                if (!layers.isEmpty())
                    node->params.setStatic(
                        nodekeys::PlanarLayerList, tracking::encodeLayers(layers));
                const bool stored = tracking::storeTrack(*node, surface, start);
                return stored || !layers.isEmpty();
            });
    }
    if (!status.isNull())
        setStatus(status);
    updateState();
}

void TrackerPanel::removeLayer()
{
    const quint64 id = m_node;
    if (!m_session || isRunning())
        return;
    m_session->edit(tr("Delete Layer"), [id](Composition& c) {
        CompNode* n = c.node(id);
        if (!n || n->locked)
            return false;
        tracking::PlanarLayers layers = layersOf(*n);
        if (layers.isEmpty())
            return false;
        layers.removeAt(activeLayerOf(*n, layers));
        n->params.setStatic(nodekeys::PlanarLayerList, tracking::encodeLayers(layers));
        n->params.setBase(nodekeys::PlanarActiveLayer, 0);
        return true;
    });
}

void TrackerPanel::moveLayer(int by)
{
    const quint64 id = m_node;
    if (!m_session || isRunning())
        return;
    m_session->edit(tr("Reorder Layers"), [id, by](Composition& c) {
        CompNode* n = c.node(id);
        if (!n || n->locked)
            return false;
        tracking::PlanarLayers layers = layersOf(*n);
        const int from = activeLayerOf(*n, layers), to = from + by;
        if (layers.isEmpty() || to < 0 || to >= layers.size())
            return false;
        layers.swapItemsAt(from, to);
        n->params.setStatic(nodekeys::PlanarLayerList, tracking::encodeLayers(layers));
        n->params.setBase(nodekeys::PlanarActiveLayer, to);
        return true;
    });
}

void TrackerPanel::stop()
{
    if (m_runner.isRunning())
        m_runner.stop();
    else if (!m_passes.isEmpty()) // between two passes
        finishAnalysis(m_discard ? QString() : tr("Analysis stopped."));
}

void TrackerPanel::onFinished(tracking::TrackOutcome outcome, const QString& reason)
{
    const auto& samples = m_runner.samples();
    const int64_t reached = samples.empty() ? m_runStart : samples.back().frame;
    if (!m_passes.isEmpty()) {
        const Pass pass = m_passes.takeFirst();
        for (const tracking::TrackSample& s : samples) {
            if (pass.layer < 0)
                m_surfaceSamples.push_back(s);
            else
                m_layers[pass.layer].track[s.frame] = s.corners;
        }
        m_done += std::abs(pass.last - pass.first) + 1;
        if (outcome == tracking::TrackOutcome::Stopped) {
            finishAnalysis(m_discard ? QString() : tr("Analysis stopped."));
            return;
        }
        if (outcome != tracking::TrackOutcome::Finished)
            m_analysisProblem = tr("%1 Tracked up to frame %2.").arg(reason).arg(reached);
        if (m_passes.isEmpty())
            finishAnalysis(
                m_analysisProblem.isEmpty() ? tr("Analyzed the clip.") : m_analysisProblem);
        else
            QMetaObject::invokeMethod(this, &TrackerPanel::startPass, Qt::QueuedConnection);
        return;
    }
    if (!m_discard && m_session && !samples.empty()) {
        const quint64 id = m_runNode;
        const std::vector<tracking::TrackSample> found = samples;
        const int64_t start = m_runStart;
        const int pattern = m_runPattern;
        const CompNode* n = m_session->composition().node(id);
        m_session->edit(tr("Track %1").arg(n ? n->name : QString()),
            [id, found, start, pattern](Composition& c) {
                CompNode* node = c.node(id);
                return node && !node->locked
                    && tracking::storeTrack(*node, found, start, pattern);
            });
    }
    switch (outcome) {
    case tracking::TrackOutcome::Finished:
        setStatus(tr("Tracked %1 frames.").arg(samples.size()));
        break;
    case tracking::TrackOutcome::Stopped:
        setStatus(m_discard ? QString() : tr("Stopped at frame %1.").arg(reached));
        break;
    case tracking::TrackOutcome::Lost:
    case tracking::TrackOutcome::Failed:
        setStatus(tr("%1 Tracked up to frame %2.").arg(reason).arg(reached));
        break;
    }
    updateState();
}

} // namespace kk
