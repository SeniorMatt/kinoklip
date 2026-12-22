// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/dialogs/SmartReframeDialog.h"

#include "core/Project.h"
#include "core/SelectionModel.h"
#include "core/Timeline.h"
#include "matting/ModelCatalog.h"
#include "playback/PlaybackEngine.h"
#include "render/TimelineEval.h"
#include "ui/common/AppContext.h"
#include "ui/common/DialogSizing.h"
#include "ui/dialogs/AiModelDialog.h"
#include "ui/timeline/TimelineEditUtil.h"
#include "ui/viewer/ViewerPanel.h"
#include "ui/viewer/ViewerSurface.h"

#include <QCheckBox>
#include <QComboBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPainter>
#include <QProgressBar>
#include <QPushButton>
#include <QSlider>
#include <QSpinBox>

#include <algorithm>
#include <cmath>

namespace kk {

ReframePickOverlay::ReframePickOverlay(ViewerSurface* surface)
    : QWidget(surface->widget())
    , m_surface(surface)
{
    setObjectName(QStringLiteral("ReframePickOverlay"));
    setAttribute(Qt::WA_TranslucentBackground);
    setAttribute(Qt::WA_NoSystemBackground);
    setCursor(Qt::CrossCursor);
    surface->widget()->installEventFilter(this);
    setGeometry(surface->widget()->rect());
    show();
    raise();
}

bool ReframePickOverlay::eventFilter(QObject* watched, QEvent* event)
{
    if (event->type() == QEvent::Resize)
        setGeometry(m_surface->widget()->rect());
    return QWidget::eventFilter(watched, event);
}

void ReframePickOverlay::paintEvent(QPaintEvent*)
{
    if (m_from == m_to)
        return;
    QPainter painter(this);
    painter.setPen(QPen(Qt::black, 3));
    painter.drawRect(QRect(m_from, m_to).normalized());
    painter.setPen(QPen(Qt::white, 1));
    painter.drawRect(QRect(m_from, m_to).normalized());
}

void ReframePickOverlay::mousePressEvent(QMouseEvent* event)
{
    if (event->button() != Qt::LeftButton)
        return;
    m_from = m_to = event->position().toPoint();
    m_dragging = true;
    update();
}

void ReframePickOverlay::mouseMoveEvent(QMouseEvent* event)
{
    if (!m_dragging)
        return;
    m_to = event->position().toPoint();
    update();
}

void ReframePickOverlay::mouseReleaseEvent(QMouseEvent* event)
{
    if (!m_dragging || event->button() != Qt::LeftButton)
        return;
    m_dragging = false;
    m_to = event->position().toPoint();
    const QRect picture = m_surface->pictureRect();
    const QRect box = QRect(m_from, m_to).normalized().intersected(picture);
    if (picture.isEmpty() || box.width() < 6 || box.height() < 6)
        return;
    emit picked(QRectF(double(box.x() - picture.x()) / picture.width(),
        double(box.y() - picture.y()) / picture.height(),
        double(box.width()) / picture.width(), double(box.height()) / picture.height()));
}

SmartReframeDialog::SmartReframeDialog(AppContext& ctx, Purpose purpose, QWidget* parent)
    : QDialog(parent)
    , m_ctx(ctx)
    , m_purpose(purpose)
    , m_runner(new reframe::ReframeRunner(this))
{
    const bool copy = purpose == Purpose::NewTimeline;
    setObjectName(QStringLiteral("SmartReframeDialog"));
    setWindowTitle(copy ? tr("New Reframed Timeline") : tr("Smart Reframe"));
    auto* layout = new QVBoxLayout(this);
    auto* form = new QFormLayout;
    layout->addLayout(form);
    if (copy) {
        m_shape = new QComboBox;
        m_shape->setObjectName(QStringLiteral("ReframeShape"));
        m_shape->addItem(tr("9:16 (vertical)"), QSize(9, 16));
        m_shape->addItem(tr("1:1 (square)"), QSize(1, 1));
        m_shape->addItem(tr("4:5 (portrait)"), QSize(4, 5));
        m_shape->addItem(tr("Custom size"), QSize());
        form->addRow(tr("Shape"), m_shape);
        m_customRow = new QWidget;
        auto* row = new QHBoxLayout(m_customRow);
        row->setContentsMargins(0, 0, 0, 0);
        m_width = new QSpinBox;
        m_height = new QSpinBox;
        for (QSpinBox* box : {m_width, m_height}) {
            box->setRange(16, 8192);
            box->setSingleStep(2);
            row->addWidget(box);
        }
        m_width->setValue(1080);
        m_height->setValue(1350);
        form->addRow(tr("Size"), m_customRow);
        connect(m_shape, &QComboBox::currentIndexChanged, this, [this] { updateRows(); });
    }
    m_interest = new QComboBox;
    m_interest->setObjectName(QStringLiteral("ReframeInterest"));
    m_interest->addItem(tr("Auto"));
    if (!copy)
        m_interest->addItem(tr("Reference Point"));
    form->addRow(tr("Object of Interest"), m_interest);
    m_hint = new QLabel(tr("Drag a box around the subject on the viewer."));
    m_hint->setWordWrap(true);
    layout->addWidget(m_hint);
    m_calm = new QSlider(Qt::Horizontal);
    m_calm->setObjectName(QStringLiteral("ReframeCalm"));
    m_calm->setRange(0, 100);
    m_calm->setValue(50);
    m_calm->setToolTip(tr("Higher values move the picture less and more slowly."));
    form->addRow(tr("Calm camera"), m_calm);
    m_ai = new QCheckBox(tr("Find people and animals with AI (optional download)"));
    m_ai->setObjectName(QStringLiteral("ReframeAi"));
    m_ai->setVisible(reframe::detectorAvailable());
    m_ai->setChecked(
        reframe::detectorAvailable() && matting::isInstalled(reframe::detectorModel()));
    layout->addWidget(m_ai);
    auto* note = new QLabel(tr("Without AI, Auto looks for movement, strong colours, skin "
                               "tones and the middle of the picture. It is simple and can "
                               "pick the wrong thing: check the result."));
    note->setWordWrap(true);
    layout->addWidget(note);
    m_progress = new QProgressBar;
    m_progress->setObjectName(QStringLiteral("ReframeProgress"));
    m_progress->hide();
    layout->addWidget(m_progress);
    m_status = new QLabel;
    m_status->setObjectName(QStringLiteral("ReframeStatus"));
    m_status->setWordWrap(true);
    layout->addWidget(m_status);
    auto* buttons = new QHBoxLayout;
    buttons->addStretch(1);
    m_start = new QPushButton(copy ? tr("Create") : tr("Reframe"));
    m_start->setObjectName(QStringLiteral("ReframeStart"));
    m_start->setDefault(true);
    auto* cancel = new QPushButton(tr("Cancel"));
    cancel->setObjectName(QStringLiteral("ReframeCancel"));
    buttons->addWidget(m_start);
    buttons->addWidget(cancel);
    layout->addLayout(buttons);
    connect(m_start, &QPushButton::clicked, this, &SmartReframeDialog::run);
    connect(cancel, &QPushButton::clicked, this, [this] {
        if (m_runner->isRunning())
            m_runner->cancel();
        else
            reject();
    });
    connect(this, &QDialog::finished, this, [this] {
        m_runner->cancel();
        delete m_overlay;
    });
    connect(m_interest, &QComboBox::currentIndexChanged, this, [this] { updateRows(); });
    connect(m_runner, &reframe::ReframeRunner::progress, this, [this](int done, int total) {
        m_progress->setRange(0, total);
        m_progress->setValue(done);
    });
    connect(m_runner, &reframe::ReframeRunner::finished, this, &SmartReframeDialog::onFinished);
    m_source = [this](const std::shared_ptr<const TimelineData>& tl, int64_t frame, QSize size) {
        if (m_ctx.playback)
            return m_ctx.playback->renderImageOf(tl, frame, size);
        std::promise<RenderedFramePtr> none;
        none.set_value(nullptr);
        return none.get_future();
    };
    m_confirm = [this] {
        return QMessageBox::question(this, windowTitle(),
                   tr("Position and zoom keyframes of the selected clips will be replaced. "
                      "Continue?"))
            == QMessageBox::Yes;
    };
    updateRows();
    dialogsizing::fit(this);
}

SmartReframeDialog::~SmartReframeDialog()
{
    delete m_overlay;
}

void SmartReframeDialog::updateRows()
{
    if (m_shape)
        m_customRow->setEnabled(!m_shape->currentData().toSize().isValid()
            || m_shape->currentData().toSize().isEmpty());
    const bool reference = m_interest->currentIndex() == 1;
    m_hint->setVisible(reference);
    delete m_overlay;
    m_box = {};
    if (!reference)
        return;
    const QWidget* window = parentWidget() ? parentWidget()->window() : nullptr;
    if (!window)
        return;
    for (ViewerPanel* viewer : window->findChildren<ViewerPanel*>()) {
        if (viewer->mode() == ViewerPanel::Mode::Timeline && viewer->surface()) {
            m_overlay = new ReframePickOverlay(viewer->surface());
            connect(m_overlay, &ReframePickOverlay::picked, this,
                &SmartReframeDialog::setReferenceBox);
            break;
        }
    }
}

void SmartReframeDialog::setReferenceBox(const QRectF& box)
{
    m_box = box;
    m_boxFrame = m_ctx.project->timeline()->playhead();
    m_status->setText(tr("Subject chosen."));
}

std::vector<quint64> SmartReframeDialog::targets() const
{
    std::vector<quint64> out;
    for (const TrackData& track : m_ctx.project->timeline()->data().videoTracks) {
        for (const ClipData& c : track.clips) {
            if (m_ctx.selection && m_ctx.selection->isSelected(c.id)
                && (c.kind == ClipKind::Media || c.kind == ClipKind::Nested) && !track.locked)
                out.push_back(c.id);
        }
    }
    return out;
}

QSize SmartReframeDialog::newSize() const
{
    const TimelineData& tl = m_ctx.project->timeline()->data();
    const QSize shape = m_shape->currentData().toSize();
    if (shape.isValid() && !shape.isEmpty())
        return reframe::shapedSize(QSize(tl.width, tl.height), shape.width(), shape.height());
    return QSize(m_width->value() / 2 * 2, m_height->value() / 2 * 2);
}

/// The box dragged on the viewer (frame fractions) as fractions of the picture of the clip
/// under the playhead.
bool SmartReframeDialog::applyReference(std::vector<reframe::ClipPlan>& plans)
{
    const TimelineData& tl = m_ctx.project->timeline()->data();
    const QSizeF frame(tl.width, tl.height);
    for (reframe::ClipPlan& plan : plans) {
        const int64_t local = m_boxFrame - plan.start;
        if (m_box.isEmpty() || local < 0 || local >= plan.count)
            continue;
        for (const TrackData& track : tl.videoTracks) {
            for (const ClipData& c : track.clips) {
                if (c.id != plan.clipId)
                    continue;
                const QTransform toContent
                    = render::clipTransform(c, local, frame, true, tl.fps).inverted();
                const QRectF px(m_box.x() * frame.width(), m_box.y() * frame.height(),
                    m_box.width() * frame.width(), m_box.height() * frame.height());
                const QRectF content = toContent.mapRect(px);
                const QSizeF size = plan.sizes.oldContent;
                const QRectF fractions(content.x() / size.width() + 0.5,
                    content.y() / size.height() + 0.5, content.width() / size.width(),
                    content.height() / size.height());
                const QRectF inside = fractions.intersected(QRectF(0, 0, 1, 1));
                if (inside.isEmpty())
                    return false;
                plan.referenceFrame = local;
                plan.reference = inside;
                return true;
            }
        }
    }
    return false;
}

void SmartReframeDialog::run()
{
    if (m_runner->isRunning())
        return;
    const auto snapshot = m_ctx.project->timeline()->snapshot(); // with the nested timelines
    const TimelineData& tl = *snapshot;
    m_timelineUid = m_ctx.project->activeTimelineUid();
    std::vector<reframe::ClipPlan> plans;
    if (m_purpose == Purpose::NewTimeline) {
        m_size = newSize();
        plans = reframe::planShape(*m_ctx.project, tl, m_size);
    } else {
        bool replace = false;
        QString why = tr("Select one or more video clips in the timeline.");
        for (const quint64 id : targets()) {
            for (const TrackData& track : tl.videoTracks) {
                for (const ClipData& c : track.clips) {
                    if (c.id != id)
                        continue;
                    auto plan = reframe::planClip(tl, id,
                        reframe::sourcePixels(*m_ctx.project, c), QSize(tl.width, tl.height), &why);
                    if (plan) {
                        replace = replace || reframe::hasUserAnimation(c);
                        plans.push_back(std::move(*plan));
                    }
                }
            }
        }
        if (plans.empty()) {
            m_status->setText(why);
            return;
        }
        if (m_interest->currentIndex() == 1 && !applyReference(plans)) {
            m_status->setText(tr("Put the playhead on a selected clip and drag a box around "
                                 "the subject on the viewer."));
            return;
        }
        if (replace && !m_confirm())
            return;
    }
    std::shared_ptr<reframe::SubjectDetector> detector;
    if (m_ai->isChecked() && reframe::detectorAvailable()) {
        if (!matting::isInstalled(reframe::detectorModel())
            && !ModelDownloadDialog::run(this, reframe::detectorModel())) {
            m_ai->setChecked(false);
            return;
        }
        QString why;
        detector = reframe::createDetector(matting::modelPath(reframe::detectorModel()), &why);
        if (!detector) {
            m_status->setText(why);
            return;
        }
    }
    m_start->setEnabled(false);
    m_status->setText(tr("Looking at the clips..."));
    m_progress->setValue(0);
    m_progress->show();
    delete m_overlay;
    if (plans.empty()) {
        onFinished(true, {}); // a timeline without footage: only the shape changes
        return;
    }
    if (!m_runner->start(std::move(plans), m_source, detector))
        onFinished(false, tr("The analysis could not start."));
}

void SmartReframeDialog::onFinished(bool ok, const QString& reason)
{
    m_start->setEnabled(true);
    m_progress->hide();
    if (!ok) {
        m_status->setText(reason.isEmpty() ? tr("Cancelled. Nothing was changed.") : reason);
        return;
    }
    const double calm = m_calm->value() / 100.0;
    Project* project = m_ctx.project;
    if (project->activeTimelineUid() != m_timelineUid) {
        m_status->setText(tr("The timeline was changed. Nothing was done."));
        return;
    }
    if (m_purpose == Purpose::NewTimeline) {
        const QString name = tr("%1 %2x%3")
                                 .arg(project->timeline()->data().name)
                                 .arg(m_size.width())
                                 .arg(m_size.height());
        const quint64 uid = project->duplicateTimeline(
            m_timelineUid, name, tr("New Reframed Timeline"), [&](TimelineData& data) {
                reframe::applyShape(
                    data, m_size, m_runner->plans(), m_runner->results(), calm);
            });
        if (uid)
            project->setActiveTimeline(uid);
    } else {
        const bool changed
            = timelineedit::runEdit(project, tr("Smart Reframe"), [&](TimelineData& data) {
                  return reframe::applyResults(
                             data, m_runner->plans(), m_runner->results(), calm)
                      > 0;
              });
        if (!changed) {
            m_status->setText(tr("The clips were changed. Nothing was done."));
            return;
        }
    }
    accept();
}

} // namespace kk
