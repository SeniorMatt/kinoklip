// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/color/ColorMagicMask.h"

#include "core/EditOps.h"
#include "core/Project.h"
#include "core/Timeline.h"
#include "matting/MatteService.h"
#include "magicmask/MagicMaskModels.h"
#include "magicmask/MagicMaskStore.h"
#include "magicmask/MaskPropagation.h"
#include "matting/MatteMath.h"
#include "matting/MatteBackend.h"
#include "playback/PlaybackEngine.h"
#include "ui/color/ColorSession.h"
#include "ui/common/VimRowOps.h"
#include "ui/dialogs/AiModelDialog.h"
#include "ui/inspector/ValueField.h"

#include <QButtonGroup>
#include <QCheckBox>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QMetaObject>
#include <QProgressBar>
#include <QScrollArea>
#include <QSettings>
#include <QStandardPaths>
#include <QThread>
#include <QToolButton>
#include <QVBoxLayout>

#include <algorithm>
#include <thread>

namespace kk {

namespace {

constexpr int kAnalysisWidth = 1024; ///< widest picture the model sees (its encoder takes 1024)

QToolButton* toolButton(const QString& text, QWidget* parent, bool checkable = false)
{
    auto* b = new QToolButton(parent);
    b->setText(text);
    b->setCheckable(checkable);
    b->setAutoRaise(true);
    b->setToolButtonStyle(Qt::ToolButtonTextOnly);
    return b;
}

} // namespace

/// One run on the worker thread. Owned by shared_ptr so a panel that is gone does not leave the
/// thread with dangling state; the thread is joined by the destructor.
struct ColorMagicMaskPanel::Run
{
    std::thread thread;
    ~Run()
    {
        if (thread.joinable())
            thread.join();
    }
};

ColorMagicMaskPanel::ColorMagicMaskPanel(
    ColorSession* session, PlaybackEngine* engine, Project* project, QWidget* parent)
    : QWidget(parent)
    , m_session(session)
    , m_engine(engine)
    , m_project(project)
{
    markVimForm(this);
    setObjectName(QStringLiteral("ColorMagicMaskPanel"));
    // The pictures of the masks stay on disk next to the other caches (tests set their own).
    if (magicmask::MagicMaskStore::instance().root().isEmpty())
        magicmask::MagicMaskStore::instance().setRoot(
            QStandardPaths::writableLocation(QStandardPaths::CacheLocation)
            + QStringLiteral("/MagicMask"));
    // The rows scroll when the palette area is lower than they are (small windows).
    auto* outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 0, 0, 0);
    auto* scroll = new QScrollArea(this);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidgetResizable(true);
    outer->addWidget(scroll);
    auto* content = new QWidget;
    scroll->setWidget(content);
    auto* layout = new QVBoxLayout(content);
    layout->setContentsMargins(6, 2, 6, 4);
    layout->setSpacing(3);

    m_ai = new QLabel(tr("Optional AI: outlines a person or object with a model that runs on this "
                         "computer. Nothing is sent anywhere."),
        this);
    m_ai->setObjectName(QStringLiteral("MagicMaskAiNote"));
    m_ai->setWordWrap(true);
    layout->addWidget(m_ai);

    // Viewer tools: exclusive, and all off is allowed (click the active one again).
    auto* tools = new QHBoxLayout;
    auto* group = new QButtonGroup(this);
    group->setExclusive(false);
    m_add = toolButton(tr("Add Point"), this, true);
    m_add->setObjectName(QStringLiteral("MagicMaskAdd"));
    m_add->setToolTip(tr("Click on the person or object in the viewer"));
    m_remove = toolButton(tr("Remove Point"), this, true);
    m_remove->setObjectName(QStringLiteral("MagicMaskRemove"));
    m_remove->setToolTip(tr("Click on what the outline wrongly includes"));
    m_box = toolButton(tr("Draw Box"), this, true);
    m_box->setObjectName(QStringLiteral("MagicMaskBox"));
    m_box->setToolTip(tr("Drag a box around the person or object in the viewer"));
    for (QToolButton* b : {m_add, m_remove, m_box}) {
        group->addButton(b);
        tools->addWidget(b);
        connect(b, &QToolButton::clicked, this, [this, b](bool on) {
            for (QToolButton* other : {m_add, m_remove, m_box})
                if (other != b)
                    other->setChecked(false);
            Q_UNUSED(on);
            emit toolChanged();
        });
    }
    tools->addStretch(1);
    layout->addLayout(tools);

    auto* track = new QHBoxLayout;
    m_reverse = toolButton(tr("Track Reverse"), this);
    m_reverse->setObjectName(QStringLiteral("MagicMaskReverse"));
    m_reverse->setToolTip(tr("Follow the subject back to the start of the clip"));
    m_forward = toolButton(tr("Track Forward"), this);
    m_forward->setObjectName(QStringLiteral("MagicMaskForward"));
    m_forward->setToolTip(tr("Follow the subject to the end of the clip"));
    m_stop = toolButton(tr("Stop"), this);
    m_stop->setObjectName(QStringLiteral("MagicMaskStop"));
    m_clear = toolButton(tr("Clear Mask"), this);
    m_clear->setObjectName(QStringLiteral("MagicMaskClear"));
    m_clear->setToolTip(tr("Remove the mask of the node"));
    for (QToolButton* b : {m_reverse, m_forward, m_stop, m_clear})
        track->addWidget(b);
    track->addStretch(1);
    layout->addLayout(track);

    auto* grid = new QGridLayout;
    grid->setHorizontalSpacing(8);
    m_invert = new QCheckBox(tr("Invert"), this);
    m_invert->setObjectName(QStringLiteral("MagicMaskInvert"));
    m_invert->setToolTip(tr("Limit the node to everything except the subject"));
    grid->addWidget(m_invert, 0, 0, 1, 2);
    grid->addWidget(new QLabel(tr("Edge Softness"), this), 1, 0);
    m_softness = new ValueField(this);
    m_softness->setObjectName(QStringLiteral("MagicMaskSoftness"));
    m_softness->setRange(0.0, 100.0);
    m_softness->setStep(1.0);
    m_softness->setDecimals(0);
    m_softness->setToolTip(tr("Softens the edge of the mask"));
    grid->addWidget(m_softness, 1, 1);
    grid->setColumnStretch(2, 1);
    layout->addLayout(grid);

    m_refine = new QCheckBox(tr("Refine Edges"), this);
    m_refine->setObjectName(QStringLiteral("MagicMaskRefine"));
    m_refine->setToolTip(tr("Softer edges for hair and fur, with the Background Removal model if "
                            "it is downloaded. Applies to the next frames outlined or followed."));
    m_refine->setChecked(QSettings().value(QStringLiteral("magicMask/refineEdges")).toBool());
    connect(m_refine, &QCheckBox::toggled, this, [](bool on) {
        QSettings().setValue(QStringLiteral("magicMask/refineEdges"), on);
    });
    layout->addWidget(m_refine);

    m_progress = new QProgressBar(this);
    m_progress->setObjectName(QStringLiteral("MagicMaskProgress"));
    m_progress->setTextVisible(false);
    m_progress->setMaximumHeight(6);
    layout->addWidget(m_progress);
    m_status = new QLabel(this);
    m_status->setObjectName(QStringLiteral("MagicMaskStatus"));
    m_status->setWordWrap(true);
    layout->addWidget(m_status);
    m_download = toolButton(tr("Download Models..."), this);
    m_download->setObjectName(QStringLiteral("MagicMaskDownload"));
    m_download->setToolTip(tr("Download the SAM 2.1 model (83 MB), which follows the subject "
                              "through the video. Nothing is downloaded until you ask."));
    layout->addWidget(m_download, 0, Qt::AlignLeft);
    buildDepthRows(layout);
    layout->addStretch(1);

    connect(m_forward, &QToolButton::clicked, this, [this] { trackFromPlayhead(true); });
    connect(m_reverse, &QToolButton::clicked, this, [this] { trackFromPlayhead(false); });
    connect(m_stop, &QToolButton::clicked, this, [this] { stop(); });
    connect(m_clear, &QToolButton::clicked, this, [this] { clearMask(); });
    connect(m_download, &QToolButton::clicked, this, [this] {
        ModelDownloadDialog::runSet(this, magicmask::sam2Summary(), magicmask::sam2Models());
        refresh();
    });
    connect(m_invert, &QCheckBox::clicked, this, [this](bool on) {
        setNodeMask(on ? tr("Magic Mask Invert") : tr("Magic Mask Invert Off"),
            [on](GradeMagicMask& m) { m.invert = on; });
    });
    connect(m_softness, &ValueField::valueCommitted, this, [this](double v) {
        setNodeMask(tr("Magic Mask Softness"), [v](GradeMagicMask& m) { m.softness = v; });
    });
    if (m_session) {
        connect(m_session, &ColorSession::gradeChanged, this, &ColorMagicMaskPanel::refresh);
        connect(m_session, &ColorSession::selectedNodeChanged, this, &ColorMagicMaskPanel::refresh);
        connect(m_session, &ColorSession::clipChanged, this, &ColorMagicMaskPanel::refresh);
    }
    refresh();
}

ColorMagicMaskPanel::~ColorMagicMaskPanel()
{
    if (m_cancel)
        m_cancel->store(true);
    m_run.reset(); // joins the worker
}

void ColorMagicMaskPanel::setSegmenterFactory(SegmenterFactory factory)
{
    m_factory = std::move(factory);
    refresh();
}

ColorMagicMaskPanel::Tool ColorMagicMaskPanel::tool() const
{
    if (m_add->isChecked())
        return Tool::AddPoint;
    if (m_remove->isChecked())
        return Tool::RemovePoint;
    if (m_box->isChecked())
        return Tool::Box;
    return Tool::None;
}

QString ColorMagicMaskPanel::statusText() const
{
    return m_status->text();
}

void ColorMagicMaskPanel::setStatus(const QString& text)
{
    m_status->setText(text);
}

int ColorMagicMaskPanel::promptCount() const
{
    const int64_t frame = m_session ? m_session->gradeFrame() : -1;
    if (frame != m_promptFrame)
        return 0;
    return int(m_points.size()) + (m_boxFraction.isNull() ? 0 : 1);
}

QVector<ColorMagicMaskPanel::PromptView> ColorMagicMaskPanel::promptsForViewer() const
{
    QVector<PromptView> out;
    const int64_t frame = m_session ? m_session->gradeFrame() : -1;
    if (frame != m_promptFrame)
        return out;
    for (const PromptFraction& p : m_points)
        out.push_back({p.pos, p.positive, QRectF()});
    if (!m_boxFraction.isNull())
        out.push_back({QPointF(), true, m_boxFraction});
    return out;
}

void ColorMagicMaskPanel::refresh()
{
    m_refreshing = true;
    const GradeMagicMask magic = m_session ? m_session->magicMask() : GradeMagicMask {};
    m_invert->setChecked(magic.invert);
    m_softness->setValue(magic.softness);
    const bool ready = magicmask::modelsInstalled() || bool(m_factory);
    const bool hasMask = magic.id != 0;
    m_download->setVisible(
        !magicmask::sam2Installed() && !m_factory && magicmask::runtimeCompiledIn());
    m_clear->setEnabled(hasMask && !m_running);
    m_invert->setEnabled(hasMask);
    m_softness->setEnabled(hasMask);
    m_stop->setEnabled(m_running);
    for (QToolButton* b : {m_add, m_remove, m_box, m_forward, m_reverse})
        b->setEnabled(ready && !m_running);
    if (!m_running && m_status->text().isEmpty()) {
        QString why;
        setStatus(ready
                ? tr("Click on the person or object in the viewer, or drag a box around it.")
                : (!magicmask::runtimeCompiledIn()
                          ? tr("This build of Kinoklip has no AI runtime (ONNX Runtime).")
                          : tr("The Magic Mask models are not installed.")));
    }
    refreshDepth();
    m_refreshing = false;
}

void ColorMagicMaskPanel::buildDepthRows(QVBoxLayout* layout)
{
    auto* top = new QHBoxLayout;
    m_depthOn = new QCheckBox(tr("Depth Range"), this);
    m_depthOn->setObjectName(QStringLiteral("DepthRangeOn"));
    m_depthOn->setToolTip(tr("Optional AI: limit the node to what lies between two distances"));
    m_depthInvert = new QCheckBox(tr("Invert Depth"), this);
    m_depthInvert->setObjectName(QStringLiteral("DepthRangeInvert"));
    m_depthInvert->setToolTip(tr("Limit the node to everything outside the range"));
    m_depthDownload = toolButton(tr("Download Depth Model..."), this);
    m_depthDownload->setObjectName(QStringLiteral("DepthRangeDownload"));
    m_depthDownload->setToolTip(tr("Shows what is downloaded, from where and under which "
                                   "licence. Nothing is downloaded until you ask."));
    top->addWidget(m_depthOn);
    top->addWidget(m_depthInvert);
    top->addWidget(m_depthDownload);
    top->addStretch(1);
    layout->addLayout(top);

    auto* row = new QHBoxLayout;
    auto field = [this, row](const QString& label, const QString& name, const QString& tip,
                     double GradeDepthRange::*member) {
        row->addWidget(new QLabel(label, this));
        auto* f = new ValueField(this);
        f->setObjectName(name);
        f->setRange(0.0, 100.0);
        f->setStep(1.0);
        f->setDecimals(0);
        f->setToolTip(tip);
        row->addWidget(f);
        connect(f, &ValueField::valueCommitted, this, [this, label, member](double v) {
            setNodeDepth(label, [v, member](GradeDepthRange& d) { d.*member = v; });
        });
        return f;
    };
    m_depthNear = field(tr("Near Limit"), QStringLiteral("DepthRangeNear"),
        tr("0 is the nearest point of the picture, 100 the farthest"), &GradeDepthRange::nearLimit);
    m_depthFar = field(tr("Far Limit"), QStringLiteral("DepthRangeFar"),
        tr("0 is the nearest point of the picture, 100 the farthest"), &GradeDepthRange::farLimit);
    m_depthSoft = field(tr("Softness"), QStringLiteral("DepthRangeSoftness"),
        tr("Softens the two limits"), &GradeDepthRange::softness);
    row->addStretch(1);
    layout->addLayout(row);
    m_depthStatus = new QLabel(this);
    m_depthStatus->setObjectName(QStringLiteral("DepthRangeStatus"));
    m_depthStatus->setWordWrap(true);
    layout->addWidget(m_depthStatus);

    connect(m_depthOn, &QCheckBox::clicked, this, [this](bool on) {
        setNodeDepth(on ? tr("Depth Range On") : tr("Depth Range Off"),
            [on](GradeDepthRange& d) { d.enabled = on; });
    });
    connect(m_depthInvert, &QCheckBox::clicked, this, [this](bool on) {
        setNodeDepth(tr("Invert Depth"), [on](GradeDepthRange& d) { d.invert = on; });
    });
    connect(m_depthDownload, &QToolButton::clicked, this, [this] {
        ModelDownloadDialog::run(this, matting::depthModel());
        refresh();
    });
}

void ColorMagicMaskPanel::refreshDepth()
{
    const GradeDepthRange depth = m_session ? m_session->depthRange() : GradeDepthRange {};
    const auto status = matting::MatteService::instance().status(matting::MatteModel::Depth);
    m_depthOn->setChecked(depth.enabled);
    m_depthInvert->setChecked(depth.invert);
    m_depthNear->setValue(depth.nearLimit);
    m_depthFar->setValue(depth.farLimit);
    m_depthSoft->setValue(depth.softness);
    for (QWidget* w : std::initializer_list<QWidget*> {
             m_depthInvert, m_depthNear, m_depthFar, m_depthSoft})
        w->setEnabled(depth.enabled);
    m_depthDownload->setVisible(!status.modelInstalled && status.runtimeCompiled);
    m_depthStatus->setVisible(depth.enabled && !status.ready);
    m_depthStatus->setText(status.ready
            ? QString()
            : tr("Not available: %1 The node changes nothing.").arg(status.reason));
}

void ColorMagicMaskPanel::setNodeDepth(
    const QString& label, const std::function<void(GradeDepthRange&)>& edit)
{
    if (m_refreshing || !m_session)
        return;
    GradeDepthRange d = m_session->depthRange();
    edit(d);
    if (m_session->setDepthRange(d, label))
        emit maskChanged();
}

void ColorMagicMaskPanel::setNodeMask(
    const QString& label, const std::function<void(GradeMagicMask&)>& edit)
{
    if (m_refreshing || !m_session)
        return;
    GradeMagicMask m = m_session->magicMask();
    edit(m);
    if (m_session->setMagicMask(0, m, label))
        emit maskChanged();
}

bool ColorMagicMaskPanel::modelsReady(QString* why) const
{
    if (m_factory)
        return true;
    if (!magicmask::runtimeCompiledIn()) {
        *why = tr("This build of Kinoklip has no AI runtime (ONNX Runtime).");
        return false;
    }
    if (!magicmask::modelsInstalled()) {
        *why = tr("The Magic Mask models are not installed. Use Download Models.");
        return false;
    }
    return true;
}

void ColorMagicMaskPanel::clearPrompts()
{
    m_points.clear();
    m_boxFraction = QRectF();
    m_promptFrame = -1;
    emit maskChanged();
}

void ColorMagicMaskPanel::clearMask()
{
    if (m_running)
        stop();
    const GradeMagicMask magic = m_session ? m_session->magicMask() : GradeMagicMask {};
    clearPrompts();
    if (magic.id == 0)
        return;
    // The pictures go with the mask. Undo brings the node's link back but not the pictures, so
    // the pictures are removed only when the node does not keep them: nothing else shares an id.
    magicmask::MagicMaskStore::instance().remove(magic.id);
    if (m_session->setMagicMask(0, GradeMagicMask {}, tr("Clear Magic Mask")))
        emit maskChanged();
    setStatus(tr("Mask cleared."));
}

bool ColorMagicMaskPanel::addPrompt(const QRectF& frameRect)
{
    if (!m_session || m_running)
        return false;
    const int64_t frame = m_session->gradeFrame();
    if (frame != m_promptFrame)
        clearPrompts();
    m_promptFrame = frame;
    emit maskChanged(); // the viewer draws the new mark at once
    switch (tool()) {
    case Tool::AddPoint:
        m_points.push_back({frameRect.center(), true});
        break;
    case Tool::RemovePoint:
        m_points.push_back({frameRect.center(), false});
        break;
    case Tool::Box:
        if (frameRect.width() < 0.01 || frameRect.height() < 0.01) {
            setStatus(tr("Drag a box around the subject."));
            return false;
        }
        m_boxFraction = frameRect.normalized();
        break;
    case Tool::None:
        return false;
    }
    return outlineHere();
}

namespace {

/// The prompts of a panel in pixels of a picture of @p size.
magicmask::PromptSet promptsInPixels(
    const QVector<QPointF>& points, const QVector<bool>& positive, const QRectF& box, QSize size)
{
    magicmask::PromptSet out;
    for (int i = 0; i < points.size(); ++i)
        out.points.push_back(
            {QPoint(std::clamp(int(points[i].x() * size.width()), 0, size.width() - 1),
                 std::clamp(int(points[i].y() * size.height()), 0, size.height() - 1)),
                positive[i]});
    if (!box.isNull())
        out.box = QRect(QPoint(int(box.left() * size.width()), int(box.top() * size.height())),
            QPoint(int(box.right() * size.width()), int(box.bottom() * size.height())))
                      .intersected(QRect(QPoint(0, 0), size));
    return out;
}

} // namespace

bool ColorMagicMaskPanel::outlineHere()
{
    if (!m_session)
        return false;
    const int64_t frame = m_session->gradeFrame();
    const QSize size = [&] {
        const TimelineData& data = m_project->timeline()->data();
        const double scale = std::min(1.0, double(kAnalysisWidth) / std::max(1, data.width));
        return QSize(std::max(16, int(data.width * scale)), std::max(16, int(data.height * scale)));
    }();
    QVector<QPointF> pts;
    QVector<bool> pos;
    for (const PromptFraction& p : m_points) {
        pts.push_back(p.pos);
        pos.push_back(p.positive);
    }
    const magicmask::PromptSet prompts = promptsInPixels(pts, pos, m_boxFraction, size);
    if (prompts.isEmpty()) {
        setStatus(tr("Click on the subject or drag a box around it first."));
        return false;
    }
    return start(magicmask::Direction::Forward, int(frame), int(frame), prompts, true);
}

bool ColorMagicMaskPanel::trackFromPlayhead(bool forward)
{
    if (!m_session || m_running)
        return false;
    int64_t first = 0, last = 0, offset = 0;
    if (!m_session->trackRange(&first, &last, &offset)) {
        setStatus(tr("There is no clip to follow the subject in."));
        return false;
    }
    const int64_t frame = m_session->gradeFrame();
    if (frame < first || frame > last) {
        setStatus(tr("Move the playhead onto the clip."));
        return false;
    }
    if ((forward && frame == last) || (!forward && frame == first)) {
        setStatus(forward ? tr("The playhead is on the last frame; there is nothing to follow.")
                          : tr("The playhead is on the first frame; there is nothing to follow."));
        return false;
    }
    const TimelineData& data = m_project->timeline()->data();
    const double scale = std::min(1.0, double(kAnalysisWidth) / std::max(1, data.width));
    const QSize size(std::max(16, int(data.width * scale)), std::max(16, int(data.height * scale)));
    // Prompts given on this frame, else the mask the node already has here.
    magicmask::PromptSet prompts;
    if (promptCount() > 0) {
        QVector<QPointF> pts;
        QVector<bool> pos;
        for (const PromptFraction& p : m_points) {
            pts.push_back(p.pos);
            pos.push_back(p.positive);
        }
        prompts = promptsInPixels(pts, pos, m_boxFraction, size);
    } else if (const GradeMagicMask magic = m_session->magicMask(); magic.id != 0) {
        if (const auto mask = magicmask::MagicMaskStore::instance().get(magic.id, frame)) {
            const QImage scaled = mask->size() == size
                ? *mask
                : mask->scaled(size, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
            prompts = magicmask::promptsFromMask(scaled);
        }
    }
    if (prompts.isEmpty()) {
        setStatus(tr("Outline the subject on this frame first (Add Point or Draw Box)."));
        return false;
    }
    return start(forward ? magicmask::Direction::Forward : magicmask::Direction::Backward,
        int(frame), int(forward ? last : first), prompts, false);
}

void ColorMagicMaskPanel::stop()
{
    if (m_cancel)
        m_cancel->store(true);
}

bool ColorMagicMaskPanel::start(magicmask::Direction direction, int firstFrameOrStart, int endFrame,
    const magicmask::PromptSet& prompts, bool single)
{
    QString why;
    if (!modelsReady(&why)) {
        setStatus(why);
        return false;
    }
    if (!m_override && !m_engine) {
        setStatus(tr("Cannot follow: there is no playback engine."));
        return false;
    }
    int64_t first = 0, last = 0, offset = 0;
    if (!m_session->trackRange(&first, &last, &offset))
        return false;
    // The node gets a mask id now (one undo step) so the pictures made on the way show at once.
    GradeMagicMask magic = m_session->magicMask();
    if (magic.id == 0) {
        magic.id = magicmask::MagicMaskStore::newId();
        magic.enabled = true;
        if (!m_session->setMagicMask(0, magic, tr("Magic Mask"))) {
            setStatus(tr("Cannot add a mask to this node."));
            return false;
        }
    }
    const quint64 id = magic.id;
    const TimelineData& data = m_project->timeline()->data();
    const double scale = std::min(1.0, double(kAnalysisWidth) / std::max(1, data.width));
    const QSize size(std::max(16, int(data.width * scale)), std::max(16, int(data.height * scale)));
    const auto grades = m_session->target() == ColorSession::Target::Timeline
        ? PlaybackEngine::ImageGrades::ClipsOnly
        : PlaybackEngine::ImageGrades::None;
    PlaybackEngine* engine = m_engine;
    const ColorTrackerPanel::FrameSource override = m_override;
    const SegmenterFactory factory = m_factory;
    const bool refine = m_refine->isChecked();
    QStringList sam2Paths;
    if (magicmask::sam2Installed())
        for (const matting::ModelInfo& m : magicmask::sam2Models())
            sam2Paths << matting::modelPath(m);
    // Refine Edges uses whichever Background Removal model is downloaded.
    const auto matteModel = matting::isInstalled(matting::defaultModel())
        ? matting::MatteModel::Video
        : matting::MatteModel::Image;
    const QString mattePath = matting::isInstalled(matting::modelInfo(matteModel))
        ? matting::modelPath(matting::modelInfo(matteModel))
        : QString();
    const int startFrame = firstFrameOrStart;
    const int rangeFirst = direction == magicmask::Direction::Forward ? startFrame : endFrame;
    const int rangeLast = direction == magicmask::Direction::Forward ? endFrame : startFrame;
    const QString stopped = tr("Stopped.");

    m_cancel = std::make_shared<std::atomic<bool>>(false);
    auto cancel = m_cancel;
    QPointer<ColorMagicMaskPanel> self(this);
    m_run = std::make_shared<Run>();
    m_running = true;
    m_progress->setMaximum(std::max(1, std::abs(endFrame - startFrame) + 1));
    m_progress->setValue(0);
    setStatus(single
            ? tr("Outlining the subject...")
            : (direction == magicmask::Direction::Forward ? tr("Following forward...")
                                                          : tr("Following in reverse...")));
    refresh();
    m_run->thread = std::thread([=] {
        QString reason;
        std::unique_ptr<magicmask::MaskSegmenter> segmenter;
        if (factory)
            segmenter = factory(&reason);
        else if (!sam2Paths.isEmpty())
            segmenter = magicmask::createSam2Segmenter(sam2Paths, &reason);
        else
            segmenter = magicmask::createSamSegmenter(matting::modelPath(magicmask::encoderModel()),
                matting::modelPath(magicmask::decoderModel()), &reason);
        int made = 0;
        if (segmenter) {
            magicmask::PropagateOptions o;
            o.startFrame = startFrame;
            o.firstFrame = rangeFirst;
            o.lastFrame = rangeLast;
            // The guided filter snaps the model's outline to the edges of the picture (#80).
            o.refineRadius = magicmask::kRefineRadiusFor(std::max(size.width(), size.height()));
            o.refineEps = magicmask::kRefineEps;
            std::unique_ptr<matting::MatteBackend> matte;
            bool matteStarted = false;
            if (refine) {
                QString matteWhy;
                if (!mattePath.isEmpty())
                    matte = matting::createBackend(matteModel, mattePath, &matteWhy);
                const int radius = 2 * o.refineRadius;
                o.refineEdges = [&matte, &matteStarted, radius](
                                    const QImage& picture, const QImage& mask) {
                    if (matte) {
                        // The matting models want sides that are multiples of four.
                        const QSize fit(picture.width() / 4 * 4, picture.height() / 4 * 4);
                        QImage alpha = matte->process(
                            picture.copy(QRect(QPoint(), fit)), matting::MatteQuality::Full,
                            !matteStarted);
                        matteStarted = true;
                        if (!alpha.isNull()) {
                            const QImage out = magicmask::matteEdges(
                                mask, alpha.copy(QRect(QPoint(), picture.size())), radius);
                            if (!out.isNull())
                                return out;
                        }
                    }
                    // No matting model, or it saw something else: a wider, softer guided filter.
                    return magicmask::keepWithinBand(
                        matting::refineMatte(mask, picture, radius, 0.00002f), mask, radius);
                };
            }
            o.onMask = [&](int frame, const QImage& mask) {
                magicmask::MagicMaskStore::instance().put(id, frame, mask);
                ++made;
            };
            const auto source = [&](int frame) -> QImage {
                std::future<RenderedFramePtr> f = override
                    ? override(int64_t(frame) + offset, size)
                    : engine->renderImage(int64_t(frame) + offset, size, grades);
                const RenderedFramePtr r = f.get();
                if (!r || !r->ok || r->image.isNull())
                    return {};
                return r->image.convertToFormat(QImage::Format_RGB888);
            };
            (void)magicmask::propagate(
                *segmenter, source, prompts, direction, o, [&](int done, int total) {
                    QMetaObject::invokeMethod(
                        self.data(),
                        [self, done, total] {
                            if (self)
                                self->onProgress(done, total);
                        },
                        Qt::QueuedConnection);
                    return !cancel->load();
                });
            reason = cancel->load() ? stopped : QString();
        }
        QMetaObject::invokeMethod(
            self.data(),
            [self, made, reason] {
                if (self)
                    self->onFinished(made, reason);
            },
            Qt::QueuedConnection);
    });
    return true;
}

void ColorMagicMaskPanel::onProgress(int done, int total)
{
    m_progress->setMaximum(std::max(1, total));
    m_progress->setValue(done);
    if (m_engine && done % 4 == 0)
        m_engine->redrawStill(); // the paused frame shows the mask as it grows
    emit maskChanged();
}

void ColorMagicMaskPanel::onFinished(int made, const QString& reason)
{
    m_running = false;
    if (m_run && m_run->thread.joinable())
        m_run->thread.join();
    m_progress->setValue(m_progress->maximum());
    if (made == 0 && reason.isEmpty())
        setStatus(tr("The model found no subject there. Try another point or a box."));
    else if (made == 0)
        setStatus(reason);
    else
        setStatus(reason.isEmpty() ? tr("Mask made on %n frame(s).", nullptr, made)
                                   : tr("%1 Mask made on %n frame(s).", nullptr, made).arg(reason));
    refresh();
    if (m_engine)
        m_engine->redrawStill();
    emit maskChanged();
}

} // namespace kk
