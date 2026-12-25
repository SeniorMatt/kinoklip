// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/comp/CompAiPanels.h"

#include "core/NodeRegistry.h"
#include "core/Project.h"
#include "core/Timeline.h"
#include "core/VideoEffectKeys.h"
#include "magicmask/MagicMaskModels.h"
#include "magicmask/MagicMaskStore.h"
#include "magicmask/MaskPropagation.h"
#include "matting/MatteService.h"
#include "playback/PlaybackEngine.h"
#include "removal/FillHoles.h"
#include "removal/FillModel.h"
#include "removal/FillService.h"
#include "removal/FillStore.h"
#include "render/CompMath.h"
#include "compositing/tracking/CompMaskTrack.h"
#include "ui/common/AppContext.h"
#include "ui/common/Metrics.h"
#include "ui/comp/CompSession.h"
#include "ui/dialogs/AiModelDialog.h"

#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QRandomGenerator>
#include <QStandardPaths>
#include <QVBoxLayout>

#include <algorithm>
#include <chrono>

namespace kk {

namespace {

/// The frames of node @p source of the open composition, at most @p edge px wide.
CompFrames engineFrames(QObject* context, AppContext& ctx, const CompSession& session,
    quint64 source, int edge)
{
    PlaybackEngine* engine = ctx.playback;
    const auto timeline = ctx.project->timeline()->snapshot();
    const quint64 clipId = session.clipId();
    const quint64 renderId = source == session.composition().mediaOutId ? 0 : source;
    const QSize frame = session.frameSize();
    const double scale = std::min(1.0, double(edge) / std::max(1, frame.width()));
    const QSize size(
        std::max(16, int(frame.width() * scale)), std::max(16, int(frame.height() * scale)));
    QPointer<QObject> alive(context);
    return [=](int at, const std::atomic<bool>& cancel) -> QImage {
        auto asked = std::make_shared<std::promise<std::future<RenderedFramePtr>>>();
        std::future<std::future<RenderedFramePtr>> answer = asked->get_future();
        if (!alive)
            return {};
        QMetaObject::invokeMethod(
            alive.data(),
            [=] {
                asked->set_value(engine->renderCompositionNode(
                    timeline, clipId, renderId, at, size, OutputImage));
            },
            Qt::QueuedConnection);
        // Never block for good: the GUI thread may be waiting for this thread to stop.
        while (answer.wait_for(std::chrono::milliseconds(50)) != std::future_status::ready) {
            if (cancel.load())
                return {};
        }
        const RenderedFramePtr r = answer.get().get();
        if (!r || !r->ok || r->image.isNull())
            return {};
        return r->image.convertToFormat(QImage::Format_RGB888);
    };
}

QPushButton* button(const QString& name, const QString& text, const QString& tip)
{
    auto* b = new QPushButton(text);
    b->setObjectName(name);
    b->setToolTip(tip);
    return b;
}

QLabel* note(const QString& name, const QString& text)
{
    auto* l = new QLabel(text);
    l->setObjectName(name);
    l->setWordWrap(true);
    return l;
}

} // namespace

// ---- Magic Mask ----

CompMagicMaskPanel::CompMagicMaskPanel(AppContext& ctx, CompSession* session, QWidget* parent)
    : QWidget(parent)
    , m_ctx(ctx)
    , m_session(session)
{
    setObjectName(QStringLiteral("CompMagicMask"));
    // The same folder as the Color page's masks.
    if (magicmask::MagicMaskStore::instance().root().isEmpty())
        magicmask::MagicMaskStore::instance().setRoot(
            QStandardPaths::writableLocation(QStandardPaths::CacheLocation)
            + QStringLiteral("/MagicMask"));
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(
        metrics::kSpaceM, metrics::kSpaceS, metrics::kSpaceM, metrics::kSpaceS);
    layout->addWidget(note(QStringLiteral("AiLabel"),
        tr("Optional AI: outlines a person or object with a model that runs on this computer. "
           "Nothing is sent anywhere. Put the box over the subject, then press Track.")));
    auto* row = new QHBoxLayout;
    m_track = button(QStringLiteral("CompMagicTrack"), tr("Track"),
        tr("Outline the subject in the box at the playhead and follow it to the end and the "
           "start of the clip"));
    m_stop = button(QStringLiteral("CompMagicStop"), tr("Cancel"), tr("Stop following"));
    m_clear = button(QStringLiteral("CompMagicClear"), tr("Clear Mask"),
        tr("Remove the mask from this node"));
    row->addWidget(m_track);
    row->addWidget(m_stop);
    row->addWidget(m_clear);
    row->addStretch(1);
    layout->addLayout(row);
    m_download = button(QStringLiteral("CompMagicDownload"), tr("Download Models..."),
        tr("Shows what is downloaded, from where and under which licence, and only downloads it "
           "when you press Download there."));
    layout->addWidget(m_download, 0, Qt::AlignLeft);
    m_status = note(QStringLiteral("CompMagicStatus"), QString());
    layout->addWidget(m_status);
    connect(m_track, &QPushButton::clicked, this, [this] { track(); });
    connect(m_stop, &QPushButton::clicked, this, [this] { stop(); });
    connect(m_clear, &QPushButton::clicked, this, [this] { clearMask(); });
    connect(m_download, &QPushButton::clicked, this, [this] {
        ModelDownloadDialog::runSet(this, magicmask::sam2Summary(), magicmask::sam2Models());
        refresh();
    });
    if (session) {
        connect(session, &CompSession::compositionChanged, this, &CompMagicMaskPanel::refresh);
        connect(session, &CompSession::clipChanged, this, [this] {
            m_message.clear();
            stop();
        });
    }
    refresh();
}

CompMagicMaskPanel::~CompMagicMaskPanel()
{
    stop();
    if (m_thread.joinable())
        m_thread.join();
}

void CompMagicMaskPanel::setNode(quint64 nodeId)
{
    m_node = nodeId;
    refresh();
}

QString CompMagicMaskPanel::statusText() const
{
    return m_status->text();
}

void CompMagicMaskPanel::refresh()
{
    const CompNode* n = m_session ? m_session->composition().node(m_node) : nullptr;
    const bool usable = n && !n->locked;
    const bool ready = bool(m_factory)
        || (magicmask::runtimeCompiledIn() && magicmask::modelsInstalled());
    const bool mine = m_running && m_runNode == m_node;
    m_track->setEnabled(usable && ready && !m_running);
    m_stop->setVisible(mine);
    m_clear->setEnabled(usable && !m_running && render::compmath::magicMaskId(*n) != 0);
    m_download->setVisible(
        !m_factory && magicmask::runtimeCompiledIn() && !magicmask::sam2Installed());
    QString text = m_message;
    if (mine && text.isEmpty())
        text = tr("Following...");
    else if (!ready && !magicmask::runtimeCompiledIn())
        text = tr("This build of Kinoklip has no AI runtime (ONNX Runtime).");
    else if (!ready)
        text = tr("The Magic Mask models are not installed. Use Download Models.");
    m_status->setText(text);
    m_status->setVisible(!text.isEmpty());
}

void CompMagicMaskPanel::stop()
{
    if (m_cancel)
        m_cancel->store(true);
}

void CompMagicMaskPanel::clearMask()
{
    const quint64 id = m_node;
    if (!m_session || m_running)
        return;
    m_message.clear();
    // The pictures stay in the cache: Undo brings the mask back.
    m_session->edit(tr("Clear Magic Mask"), [id](Composition& c) {
        CompNode* n = c.node(id);
        if (!n || n->locked || render::compmath::magicMaskId(*n) == 0)
            return false;
        n->params.setStatic(nodekeys::MagicMaskId, QString());
        return true;
    });
}

bool CompMagicMaskPanel::track()
{
    const CompNode* n = m_session ? m_session->composition().node(m_node) : nullptr;
    if (!n || n->locked || m_running)
        return false;
    const auto fail = [this](const QString& text) {
        m_message = text;
        refresh();
        return false;
    };
    if (!m_factory && (!magicmask::runtimeCompiledIn() || !magicmask::modelsInstalled()))
        return fail(tr("The Magic Mask models are not installed. Use Download Models."));
    if (!m_override
        && (!m_ctx.playback || !m_ctx.playback->compositor() || !m_session->isStored()))
        return fail(tr("Cannot follow: there is no playback engine."));
    const quint64 source = tracking::maskSubjectSource(m_session->composition(), m_node);
    if (!source)
        return fail(tr("There is no picture to follow."));
    const int start = int(m_session->compFrame());
    const int last = int(std::max<int64_t>(start, m_session->compFrameCount() - 1));
    const QSize frame = m_session->frameSize();
    const int width = std::min(960, std::max(16, frame.width()));
    // The box of the node is the prompt, and its middle a point of the subject.
    const double cx = n->params.value(nodekeys::CenterX, start, 0.5);
    const double cy = 1.0 - n->params.value(nodekeys::CenterY, start, 0.5);
    const double bw = n->params.value(nodekeys::Width, start, 0.4);
    const double bh = n->params.value(nodekeys::Height, start, 0.6);
    const double aspect = double(frame.width()) / std::max(1, frame.height());
    const QRectF box(cx - bw / 2, cy - bh * aspect / 2, bw, bh * aspect);

    if (m_thread.joinable())
        m_thread.join();
    const quint64 id = magicmask::MagicMaskStore::newId();
    const quint64 node = m_node;
    // A new id per run (one undo step): Undo goes back to the mask made before.
    if (!m_session->edit(tr("Magic Mask"), [node, id](Composition& c) {
            CompNode* t = c.node(node);
            if (!t)
                return false;
            t->params.setStatic(nodekeys::MagicMaskId, QString::number(id));
            return true;
        }))
        return fail(tr("Cannot add a mask to this node."));
    CompFrames frames
        = m_override ? m_override : engineFrames(this, m_ctx, *m_session, source, width);
    SegmenterFactory factory = m_factory;
    if (!factory) {
        QStringList sam2Paths;
        if (magicmask::sam2Installed()) {
            for (const matting::ModelInfo& m : magicmask::sam2Models())
                sam2Paths << matting::modelPath(m);
        }
        const QString encoder = matting::modelPath(magicmask::encoderModel());
        const QString decoder = matting::modelPath(magicmask::decoderModel());
        factory = [sam2Paths, encoder, decoder](QString* why) {
            return sam2Paths.isEmpty() ? magicmask::createSamSegmenter(encoder, decoder, why)
                                       : magicmask::createSam2Segmenter(sam2Paths, why);
        };
    }
    m_cancel = std::make_shared<std::atomic<bool>>(false);
    auto cancel = m_cancel;
    m_running = true;
    m_runNode = node;
    m_message.clear();
    refresh();
    const QString stopped = tr("Stopped.");
    m_thread = std::thread([this, frames, factory, cancel, box, start, last, id, stopped] {
        QString reason;
        int made = 0;
        std::unique_ptr<magicmask::MaskSegmenter> segmenter = factory(&reason);
        if (segmenter) {
            const auto picture = [&](int at) { return frames(at, *cancel); };
            const QImage first = picture(start);
            magicmask::PromptSet prompts;
            if (!first.isNull()) {
                prompts.box = QRect(int(box.x() * first.width()), int(box.y() * first.height()),
                    int(box.width() * first.width()), int(box.height() * first.height()))
                                  .intersected(first.rect());
                prompts.points = {{prompts.box.center(), true}};
            }
            for (const auto direction :
                {magicmask::Direction::Forward, magicmask::Direction::Backward}) {
                if (first.isNull() || cancel->load()
                    || (direction == magicmask::Direction::Backward && start == 0))
                    break;
                magicmask::PropagateOptions o;
                o.startFrame = start;
                o.firstFrame = direction == magicmask::Direction::Forward ? start : 0;
                o.lastFrame = direction == magicmask::Direction::Forward ? last : start;
                o.refineRadius = magicmask::kRefineRadiusFor(
                    std::max(first.width(), first.height()));
                o.refineEps = magicmask::kRefineEps;
                o.onMask = [&](int at, const QImage& mask) {
                    magicmask::MagicMaskStore::instance().put(id, at, mask);
                    ++made;
                };
                (void)magicmask::propagate(*segmenter, picture, prompts, direction, o,
                    [&](int, int) { return !cancel->load(); });
            }
            reason = cancel->load() ? stopped : QString();
        }
        QMetaObject::invokeMethod(
            this, [this, made, reason] { finish(made, reason); }, Qt::QueuedConnection);
    });
    return true;
}

void CompMagicMaskPanel::finish(int made, const QString& reason)
{
    m_running = false;
    if (m_thread.joinable())
        m_thread.join();
    if (made == 0)
        m_message = reason.isEmpty()
            ? tr("The model found no subject there. Move or resize the box.")
            : reason;
    else
        m_message = reason.isEmpty() ? tr("Mask made on %n frame(s).", nullptr, made)
                                     : tr("%1 Mask made on %n frame(s).", nullptr, made).arg(reason);
    if (m_ctx.playback)
        m_ctx.playback->redrawStill();
    refresh();
}

// ---- Object Removal ----

CompRemovalPanel::CompRemovalPanel(AppContext& ctx, CompSession* session, QWidget* parent)
    : QWidget(parent)
    , m_ctx(ctx)
    , m_session(session)
{
    setObjectName(QStringLiteral("CompRemoval"));
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(
        metrics::kSpaceM, metrics::kSpaceS, metrics::kSpaceM, metrics::kSpaceS);
    layout->addWidget(note(QStringLiteral("CompRemovalNote"),
        tr("For The Magic Mask Subject, connect a Magic Mask node to the mask input. AI Fill is "
           "an AI tool: the model runs on this computer; nothing is uploaded.")));
    auto* row = new QHBoxLayout;
    m_generate = button(QStringLiteral("CompFillGenerate"), tr("Generate Fill"),
        tr("Fill the removed object on every frame of the clip. Generate again after changing "
           "the region, the mask or the input."));
    m_cancel = button(QStringLiteral("CompFillCancel"), tr("Cancel"), tr("Stop filling"));
    row->addWidget(m_generate);
    row->addWidget(m_cancel);
    row->addStretch(1);
    layout->addLayout(row);
    m_download = button(QStringLiteral("CompFillDownload"), tr("Download Model..."),
        tr("Shows what is downloaded, from where and under which licence, and only downloads it "
           "when you press Download there."));
    m_plate = button(QStringLiteral("CompFillPlate"), tr("Use Frame at Playhead as Plate"),
        tr("The clean plate is a frame of the clip that shows the background without the "
           "object. If the camera moves, turn on Plate Follows Camera and press Generate "
           "Fill."));
    layout->addWidget(m_download, 0, Qt::AlignLeft);
    layout->addWidget(m_plate, 0, Qt::AlignLeft);
    m_status = note(QStringLiteral("CompFillStatus"), QString());
    layout->addWidget(m_status);
    connect(m_generate, &QPushButton::clicked, this, [this] { generate(); });
    connect(m_cancel, &QPushButton::clicked, this,
        [] { removal::FillService::instance().cancel(); });
    connect(m_download, &QPushButton::clicked, this, [this] {
        ModelDownloadDialog::run(this, removal::fillModel());
        refresh();
    });
    connect(m_plate, &QPushButton::clicked, this, [this] {
        if (!m_session)
            return;
        const quint64 id = m_node;
        const double frame = double(m_session->compFrame());
        m_session->edit(tr("Clean Plate Frame"), [id, frame](Composition& c) {
            CompNode* n = c.node(id);
            if (!n || n->locked)
                return false;
            n->params.setBase(fxkeys::PlateFrame, frame);
            return true;
        });
    });
    connect(&removal::FillService::instance(), &removal::FillService::changed, this, [this] {
        refresh();
        if (!removal::FillService::instance().isRunning() && m_ctx.playback)
            m_ctx.playback->redrawStill();
    });
    if (session)
        connect(session, &CompSession::compositionChanged, this, &CompRemovalPanel::refresh);
    refresh();
}

void CompRemovalPanel::setNode(quint64 nodeId)
{
    m_node = nodeId;
    m_message.clear();
    refresh();
}

QString CompRemovalPanel::statusText() const
{
    return m_status->text();
}

void CompRemovalPanel::refresh()
{
    const CompNode* n = m_session ? m_session->composition().node(m_node) : nullptr;
    auto& service = removal::FillService::instance();
    const QString mode = n
        ? n->params.staticValue(fxkeys::FillMode, fxkeys::FillFrames).toString()
        : QString();
    const bool ai = mode == fxkeys::FillAi;
    // Made from real pictures only, so no model: Moving Camera, and a plate that follows it.
    const bool camera = mode == fxkeys::FillCamera
        || (n && removal::followingPlate(n->params) >= 0);
    const quint64 fill = n ? n->params.staticValue(fxkeys::FillId).toString().toULongLong() : 0;
    const bool runtime = matting::runtimeCompiledIn() || service.hasStandInModel();
    const bool installed
        = matting::isInstalled(removal::fillModel()) || service.hasStandInModel();
    const bool noMask = n
        && n->params.staticValue(fxkeys::RemovalMask, fxkeys::RemovalMaskShape).toString()
            == fxkeys::RemovalMaskMagic
        && render::compmath::magicMaskInput(m_session->composition(), *n) == 0;
    const bool mine = fill != 0 && service.runningId() == fill;
    m_generate->setVisible(ai || camera);
    m_generate->setText(ai ? tr("Generate AI Fill") : tr("Generate Fill"));
    m_generate->setEnabled(n && !n->locked && !noMask && !service.isRunning()
        && (camera || (runtime && installed)));
    m_cancel->setVisible(mine);
    m_download->setVisible(ai && runtime && !installed);
    m_plate->setVisible(mode == fxkeys::FillPlate);
    QString text = m_message;
    if (noMask)
        text = tr("Connect a Magic Mask node with a mask to the mask input.");
    else if (mine)
        text = tr("Filling the clip... %1 of %2").arg(service.done()).arg(service.total());
    else if (ai && !runtime)
        text = tr("AI Fill is not part of this build.");
    else if (ai && !installed)
        text = tr("AI Fill needs its model.");
    else if ((ai || camera) && !service.message(fill).isEmpty())
        text = service.message(fill);
    else if ((ai || camera) && fill != 0 && removal::FillStore::instance().count(fill) > 0)
        text = tr("The fill is ready.");
    m_status->setText(text);
    m_status->setVisible(!text.isEmpty());
}

bool CompRemovalPanel::generate()
{
    const CompNode* n = m_session ? m_session->composition().node(m_node) : nullptr;
    auto& service = removal::FillService::instance();
    if (!n || n->locked || service.isRunning())
        return false;
    const auto fail = [this](const QString& text) {
        m_message = text;
        refresh();
        return false;
    };
    const quint64 source = n->inputs.value(nodeports::Input).nodeId;
    if (!source)
        return fail(tr("Connect a picture to the node's input first."));
    if (!m_override
        && (!m_ctx.playback || !m_ctx.playback->compositor() || !m_session->isStored()))
        return fail(tr("The fill needs the playback engine."));
    const QString mode
        = n->params.staticValue(fxkeys::FillMode, fxkeys::FillFrames).toString();
    removal::FillRequest request;
    // A new id per run (one undo step): Undo goes back to the fill made before.
    request.fillId = QRandomGenerator::global()->generate64() | 1;
    request.plate = removal::followingPlate(n->params);
    request.useModel = mode != fxkeys::FillCamera && request.plate < 0;
    const Composition& comp = m_session->composition();
    request.hole = removal::removalHoles(
        n->params, render::compmath::magicMaskInput(comp, *n), m_session->frameSize());
    const double fps = m_ctx.project->timeline()->data().fps.toDouble();
    for (int64_t f = 0; f < m_session->compFrameCount(); ++f)
        request.ms.push_back(matting::matteKeyMs(double(f) / fps));
    const CompFrames frames
        = m_override ? m_override : engineFrames(this, m_ctx, *m_session, source, 1280);
    request.frame = frames;
    const quint64 node = m_node;
    const QString id = QString::number(request.fillId);
    m_message.clear();
    m_session->edit(tr("Generate Fill"), [node, id](Composition& c) {
        CompNode* t = c.node(node);
        if (!t)
            return false;
        t->params.setStatic(fxkeys::FillId, id);
        return true;
    });
    const bool started = service.start(std::move(request));
    refresh();
    return started;
}

} // namespace kk
