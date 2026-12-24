// SPDX-License-Identifier: GPL-3.0-or-later
// RenderQueuePanel — job cards and queue controls.
#include "ui/deliver/RenderQueuePanel.h"

#include "core/Plural.h"
#include "export/RenderQueue.h"
#include "platform/OpenUrl.h"
#include "ui/common/Icons.h"
#include "ui/common/SchemeColors.h"
#include "ui/common/StyleTokens.h"
#include "ui/common/PanelInfo.h"
#include "ui/common/TextFit.h"
#include "ui/common/ThinProgressBar.h"
#include "ui/common/VimRowOps.h"
#include "ui/deliver/DeliverWidgets.h"
#include "ui/dialogs/RemoteComputersDialog.h"
#include "ui/common/UiFonts.h"

#include <QApplication>
#include <QComboBox>
#include <QContextMenuEvent>
#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QLabel>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QPushButton>
#include <QScrollArea>
#include <QToolButton>
#include <QUrl>
#include <QVBoxLayout>

#include <functional>

namespace kk {

/// One job of the queue.
class RenderJobCard : public QFrame
{
    Q_DECLARE_TR_FUNCTIONS(kk::RenderJobCard)

public:
    RenderJobCard(RenderQueue* queue, quint64 id, std::function<void(quint64)> onEdit,
        QWidget* parent = nullptr)
        : QFrame(parent)
        , m_queue(queue)
        , m_id(id)
        , m_r21(style::resolveLook())
    {
        setObjectName(QStringLiteral("RenderJobCard"));
        if (m_r21) {
            setFrameShape(QFrame::NoFrame);
            auto* layout = new QVBoxLayout(this);
            layout->setContentsMargins(1, 1, 1, 1);
            layout->setSpacing(0);

            // Header: grip, job number and the job's buttons.
            auto* header = new QWidget;
            header->setFixedHeight(kHeaderHeight - 1);
            auto* top = new QHBoxLayout(header);
            top->setContentsMargins(kGripWidth, 0, 8, 0);
            top->setSpacing(4);
            auto* number = new QLabel(tr("Job %1").arg(id));
            number->setObjectName(QStringLiteral("RenderJobNumber"));
            top->addWidget(number);
            top->addStretch(1);
            m_edit = toolButton(QStringLiteral("edit"), tr("Edit this job"));
            m_edit->setObjectName(QStringLiteral("RenderJobEdit"));
            m_cancel = toolButton(QStringLiteral("stop"), tr("Cancel this render"));
            m_reveal = toolButton(QStringLiteral("folder"), tr("Show the output folder"));
            m_remove = toolButton(QStringLiteral("remove"), tr("Remove from the queue"));
            // A plain cross, drawn in the text colour.
            m_remove->setIcon(paletteIcon(QStringLiteral("deliver-job-remove"),
                [](QPainter& p, const QSizeF& size, const QColor& color) {
                    p.setRenderHint(QPainter::Antialiasing);
                    p.setPen(QPen(color, 1.75, Qt::SolidLine, Qt::RoundCap));
                    const double m = size.width() * 0.3;
                    p.drawLine(QPointF(m, m), QPointF(size.width() - m, size.height() - m));
                    p.drawLine(QPointF(size.width() - m, m), QPointF(m, size.height() - m));
                }));
            top->addWidget(m_edit);
            top->addWidget(m_cancel);
            top->addWidget(m_reveal);
            top->addWidget(m_remove);
            layout->addWidget(header);

            // Body: the film icon, the name and the file; progress and status below.
            auto* body = new QHBoxLayout;
            body->setContentsMargins(15, 10, 12, 10);
            body->setSpacing(18);
            auto* film = new QLabel;
            film->setPixmap(icon(QStringLiteral("film")).pixmap(QSize(34, 34)));
            film->setAlignment(Qt::AlignCenter);
            film->setFixedSize(34, 34);
            body->addWidget(film, 0, Qt::AlignTop);
            auto* column = new QVBoxLayout;
            column->setSpacing(6);
            m_name = new QLabel;
            const QFont bold = uifonts::font(uifonts::Role::Emphasis, m_name->font());
            m_name->setFont(bold);
            m_name->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred); // elided, not wide
            column->addWidget(m_name);
            m_details = new QLabel;
            m_details->setEnabled(false); // dimmed secondary text
            m_details->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
            column->addWidget(m_details);
            m_progress = new ThinProgressBar;
            m_progress->setObjectName(QStringLiteral("RenderJobProgress"));
            m_progress->setRange(0, 1000);
            column->addWidget(m_progress);
            m_status = new QLabel;
            m_status->setWordWrap(true);
            column->addWidget(m_status);
            body->addLayout(column, 1);
            layout->addLayout(body);
        } else {
        setFrameShape(QFrame::StyledPanel);
        auto* layout = new QVBoxLayout(this);
        layout->setContentsMargins(8, 6, 8, 6);
        layout->setSpacing(3);
        auto* top = new QHBoxLayout;
        m_name = new QLabel;
        const QFont bold = uifonts::font(uifonts::Role::Emphasis, m_name->font());
        m_name->setFont(bold);
        m_name->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred); // elided, not wide
        top->addWidget(m_name, 1);
        m_edit = toolButton(QStringLiteral("edit"), tr("Edit this job"));
        m_edit->setObjectName(QStringLiteral("RenderJobEdit"));
        m_cancel = toolButton(QStringLiteral("stop"), tr("Cancel this render"));
        m_reveal = toolButton(QStringLiteral("folder"), tr("Show the output folder"));
        m_remove = toolButton(QStringLiteral("remove"), tr("Remove from the queue"));
        top->addWidget(m_edit);
        top->addWidget(m_cancel);
        top->addWidget(m_reveal);
        top->addWidget(m_remove);
        layout->addLayout(top);
        m_details = new QLabel;
        m_details->setEnabled(false); // dimmed secondary text
        m_details->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        layout->addWidget(m_details);
        m_progress = new ThinProgressBar;
        m_progress->setObjectName(QStringLiteral("RenderJobProgress"));
        m_progress->setRange(0, 1000);
        layout->addWidget(m_progress);
        m_status = new QLabel;
        m_status->setWordWrap(true);
        layout->addWidget(m_status);
        }

        // Pause / Continue / Go Back (spec 338), under the status line in both looks.
        auto* controls = new QWidget;
        controls->setObjectName(QStringLiteral("RenderJobControls"));
        auto* rows = new QVBoxLayout(controls);
        rows->setContentsMargins(m_r21 ? 67 : 0, 0, m_r21 ? 12 : 0, m_r21 ? 10 : 0);
        rows->setSpacing(4);
        auto* row = new QHBoxLayout;
        row->setSpacing(6);
        m_pause = button(tr("Pause"), "RenderJobPause");
        m_back = button(tr("Go Back…"), "RenderJobGoBack");
        row->addWidget(m_pause);
        row->addWidget(m_back);
        row->addStretch(1);
        rows->addLayout(row);
        m_change = button(QString(), "RenderJobFromChange");
        rows->addWidget(m_change);
        static_cast<QVBoxLayout*>(this->layout())->addWidget(controls);
        m_controls = controls;

        connect(m_pause, &QAbstractButton::clicked, this, [this] {
            const RenderQueue::Job* job = m_queue->job(m_id);
            if (!job)
                return;
            if (job->status == RenderQueue::Status::Rendering && !job->paused)
                m_queue->pause(m_id);
            else
                m_queue->continueJob(m_id);
        });
        connect(m_back, &QAbstractButton::clicked, this, [this] {
            QMenu menu(this);
            addGoBack(menu);
            menu.exec(m_back->mapToGlobal(QPoint(0, m_back->height())));
        });
        connect(m_change, &QAbstractButton::clicked, this, [this] {
            if (onGoBack)
                onGoBack(m_id,
                    m_soundOnly ? RenderQueuePanel::GoBack::NewSound
                                : RenderQueuePanel::GoBack::FirstChange);
        });

        connect(m_edit, &QToolButton::clicked, this,
            [this, onEdit = std::move(onEdit)] { onEdit(m_id); });
        connect(m_cancel, &QToolButton::clicked, this, [this] { m_queue->cancel(m_id); });
        connect(m_remove, &QToolButton::clicked, this, [this] { m_queue->removeJob(m_id); });
        connect(m_reveal, &QToolButton::clicked, this, [this] {
            if (const RenderQueue::Job* job = m_queue->job(m_id)) {
                const QString path = job->result.outputPath.isEmpty() ? job->settings.outputPath
                                                                      : job->result.outputPath;
                // platform::openUrl: the file manager gets the user's environment
                platform::openUrl(QUrl::fromLocalFile(QFileInfo(path).absolutePath()));
            }
        });
        refresh();
    }

    void refresh()
    {
        const RenderQueue::Job* job = m_queue->job(m_id);
        if (!job) {
            return;
        }
        // Long names are elided (full text in the tip) so a card never widens the queue.
        textfit::setElidedText(m_name, job->name);
        const ExportSettings& s = job->settings;
        const QSize size = s.outputSize(*job->timeline);
        const auto [first, end] = s.frameRange(*job->timeline);
        QString details = QFileInfo(s.outputPath).fileName();
        if (s.hasVideo()) {
            details += QStringLiteral(" · %1x%2").arg(size.width()).arg(size.height());
        }
        details += plural(end - first, tr(" · %n frame"), tr(" · %n frames"));
        textfit::setElidedText(m_details, details, QDir::toNativeSeparators(s.outputPath));
        m_status->setText(RenderQueue::statusText(*job));
        if (m_r21)
            m_status->setVisible(job->status != RenderQueue::Status::Queued); // a waiting job: no line
        m_status->setToolTip(job->status == RenderQueue::Status::Failed ? job->result.error
                : job->status == RenderQueue::Status::Done
                ? QStringList {job->result.audioNotice, job->result.fallbackNote}
                      .join(QLatin1Char('\n'))
                      .trimmed()
                : QString());
        int value = int(job->progress.fraction() * 1000);
        if (job->status == RenderQueue::Status::Done) {
            value = 1000;
        }
        m_progress->setValue(value);
        m_progress->setVisible(job->status != RenderQueue::Status::Queued);
        const bool finished = job->status != RenderQueue::Status::Queued
            && job->status != RenderQueue::Status::Rendering;
        m_cancel->setVisible(m_r21 ? job->status == RenderQueue::Status::Rendering : !finished);
        m_reveal->setVisible(job->status == RenderQueue::Status::Done);
        m_remove->setEnabled(job->status != RenderQueue::Status::Rendering);
        m_edit->setEnabled(job->status != RenderQueue::Status::Rendering);
        const bool rendering = job->status == RenderQueue::Status::Rendering;
        const bool stopped = RenderQueue::canContinue(*job);
        const bool waiting = stopped || (rendering && job->paused);
        const bool canBack = RenderQueue::canRewind(*job);
        m_pause->setText(waiting ? tr("Continue") : tr("Pause"));
        m_back->setVisible(canBack);
        m_change->setVisible(canBack && (m_soundOnly || !m_firstChange.isEmpty()));
        m_change->setText(m_soundOnly ? tr("Continue with the new sound")
                                      : tr("Continue from the first change (%1)").arg(m_firstChange));
        m_controls->setVisible(rendering || stopped);
        m_pause->setVisible(rendering || stopped);
    }

    void setChange(const QString& firstChange, bool soundOnly)
    {
        if (m_firstChange == firstChange && m_soundOnly == soundOnly)
            return;
        m_firstChange = firstChange;
        m_soundOnly = soundOnly;
        refresh();
    }

    std::function<void(quint64, RenderQueuePanel::GoBack)> onGoBack;

    /// Highlights the card while its settings are being edited on the left.
    void setEditing(bool editing)
    {
        setProperty("editing", editing);
        if (!m_r21)
            setFrameShadow(editing ? QFrame::Sunken : QFrame::Plain);
        m_edit->setDown(editing);
        update();
    }

    /// The card with the white frame (the last one added or clicked).
    void setSelected(bool selected)
    {
        m_selected = selected;
        update();
    }

    std::function<void(quint64)> onSelect;

protected:
    void paintEvent(QPaintEvent* event) override
    {
        if (!m_r21) {
            QFrame::paintEvent(event);
            return;
        }
        const SchemeColors& sc = schemeColors();
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        const QRectF r = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
        p.setPen(Qt::NoPen);
        p.setBrush(mixColors(sc.window, sc.text, 0.06));
        p.drawRoundedRect(r, 4, 4);
        p.setRenderHint(QPainter::Antialiasing, false);
        p.fillRect(QRect(1, kHeaderHeight - 1, width() - 2, 1), sc.shadow);
        // The grip: three short bars.
        p.setPen(deliver::labelColor());
        for (int i = 0; i < 3; ++i)
            p.drawLine(15, 11 + i * 3, 19, 11 + i * 3);
        p.setRenderHint(QPainter::Antialiasing);
        p.setBrush(Qt::NoBrush);
        const bool lit = m_selected || property("editing").toBool();
        p.setPen(QPen(lit ? sc.text.lighter(160) : sc.chromeSeparator, 1));
        p.drawRoundedRect(r, 4, 4);
    }

    void mousePressEvent(QMouseEvent* event) override
    {
        if (event->button() == Qt::LeftButton && onSelect)
            onSelect(m_id);
        QFrame::mousePressEvent(event);
    }

    /// A double-click on a job loads its settings for editing, like the Edit button (Resolve:
    /// double-click a job in the Render Queue).
    void mouseDoubleClickEvent(QMouseEvent* event) override
    {
        if (event->button() == Qt::LeftButton && m_edit->isEnabled())
            m_edit->click();
        else
            QFrame::mouseDoubleClickEvent(event);
    }

    /// Right-click: the commands of the card's buttons.
    void contextMenuEvent(QContextMenuEvent* event) override
    {
        QMenu menu(this);
        const auto add = [&menu](const QString& text, QToolButton* button) {
            QAction* a = menu.addAction(text, button, &QToolButton::click);
            a->setEnabled(button->isEnabled());
            a->setVisible(!button->isHidden());
        };
        add(tr("Edit Job"), m_edit);
        add(tr("Cancel Render"), m_cancel);
        add(tr("Show Output Folder"), m_reveal);
        if (!m_controls->isHidden()) {
            menu.addSeparator();
            menu.addAction(m_pause->text(), m_pause, &QAbstractButton::click);
            if (!m_back->isHidden())
                addGoBack(*menu.addMenu(tr("Go Back")));
        }
        menu.addSeparator();
        add(tr("Remove from Queue"), m_remove);
        menu.exec(event->globalPos());
    }

private:
    void addGoBack(QMenu& menu)
    {
        const auto add = [this, &menu](const QString& text, RenderQueuePanel::GoBack where) {
            menu.addAction(text, this, [this, where] {
                if (onGoBack)
                    onGoBack(m_id, where);
            });
        };
        if (!m_firstChange.isEmpty())
            add(tr("To the First Change (%1)").arg(m_firstChange),
                RenderQueuePanel::GoBack::FirstChange);
        add(tr("To the Playhead"), RenderQueuePanel::GoBack::Playhead);
        add(tr("To a Timecode…"), RenderQueuePanel::GoBack::Timecode);
    }

    QAbstractButton* button(const QString& text, const char* name)
    {
        QAbstractButton* b = m_r21
            ? static_cast<QAbstractButton*>(new deliver::PillButton(text))
            : static_cast<QAbstractButton*>(new QPushButton(text));
        b->setObjectName(QLatin1String(name));
        return b;
    }

    QToolButton* toolButton(const QString& iconName, const QString& tip)
    {
        auto* b = new QToolButton;
        b->setIcon(icon(iconName));
        b->setToolTip(tip);
        b->setAutoRaise(true);
        return b;
    }

    static constexpr int kHeaderHeight = 31; ///< the strip with the number and buttons, and its line
    static constexpr int kGripWidth = 28;
    RenderQueue* m_queue;
    quint64 m_id;
    bool m_selected = false;
    bool m_r21 = false; ///< the Resolve look (card with a header, film icon, rounded frame)
    QLabel* m_name = nullptr;
    QLabel* m_details = nullptr;
    QLabel* m_status = nullptr;
    ThinProgressBar* m_progress = nullptr;
    QToolButton* m_edit = nullptr;
    QToolButton* m_cancel = nullptr;
    QToolButton* m_reveal = nullptr;
    QToolButton* m_remove = nullptr;
    QWidget* m_controls = nullptr;
    QAbstractButton* m_pause = nullptr;
    QAbstractButton* m_back = nullptr;
    QAbstractButton* m_change = nullptr;
    QString m_firstChange;
    bool m_soundOnly = false;
};

std::optional<remote::Computer> RenderQueuePanel::computer() const
{
    for (const remote::Computer& c : remote::computers())
        if (c.name == m_chosenComputer)
            return c;
    return std::nullopt;
}

void RenderQueuePanel::reloadComputers()
{
    m_renderOn->clear();
    m_renderOn->addItem(tr("This Computer"), QString());
    for (const remote::Computer& c : remote::computers())
        m_renderOn->addItem(c.name, c.name);
    m_renderOn->insertSeparator(m_renderOn->count());
    // A name can never hold a line break: the mark of the entry that opens the dialog.
    m_renderOn->addItem(tr("Set Up Computers..."), QStringLiteral("\n"));
    const int found = m_renderOn->findData(m_chosenComputer);
    if (found < 0)
        m_chosenComputer.clear();
    m_renderOn->setCurrentIndex(std::max(found, 0));
}

RenderQueuePanel::RenderQueuePanel(RenderQueue* queue, QWidget* parent)
    : PanelFrame(tr("Render Queue"), parent)
    , m_queue(queue)
{
    markVimForm(this); // Vim mode: the buttons of the cards and of the panel are rows
    setPanelInfo(this, tr("Render Queue"),
        tr("One card for each render job with its progress; Render on chooses the computer; "
           "Render All, Stop and Clear Finished."));
    setPanelKey(QStringLiteral("render_queue")); // in-app help: panel:render_queue
    m_r21 = style::resolveLook();
    if (m_r21)
        setTitleHeightOverride(24);
    auto* body = new QWidget;
    auto* layout = new QVBoxLayout(body);
    if (m_r21) {
        layout->setContentsMargins(0, 0, 0, 0);
        layout->setSpacing(0);
    } else {
        layout->setContentsMargins(6, 6, 6, 6);
    }

    auto* scroll = new QScrollArea;
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    auto* listHost = new QWidget;
    if (m_r21) {
        listHost->setObjectName(QStringLiteral("RenderQueueList"));
        m_list = new QVBoxLayout(listHost);
        m_list->setContentsMargins(10, 10, 10, 10);
        m_list->setSpacing(10);
        m_empty = new QLabel(tr("No jobs in queue"));
        m_empty->setObjectName(QStringLiteral("RenderQueueEmpty"));
        m_empty->setWordWrap(true);
        m_empty->setAlignment(Qt::AlignCenter);
        uifonts::bindLabel(m_empty, uifonts::Role::Title);
        {
            // A large, faint line in the middle of the empty list.
            QPalette pal = m_empty->palette();
            pal.setColor(QPalette::WindowText,
                mixColors(schemeColors().window, schemeColors().text, 0.26));
            m_empty->setPalette(pal);
        }
        m_list->addStretch(1);
        m_list->addWidget(m_empty);
        m_list->addStretch(1);
    } else {
        m_list = new QVBoxLayout(listHost);
        m_list->setContentsMargins(0, 0, 0, 0);
        m_list->setSpacing(6);
        m_empty = new QLabel(tr("No jobs. Choose render settings and press \"Add to Render Queue\"."));
        m_empty->setWordWrap(true);
        m_empty->setAlignment(Qt::AlignCenter);
        m_empty->setEnabled(false);
        m_list->addWidget(m_empty);
        m_list->addStretch(1);
    }
    scroll->setWidget(listHost);
    layout->addWidget(scroll, 1);

    // What the last run did (Resolve's "render complete" moment), shown when the queue stops.
    m_summary = new QLabel;
    m_summary->setObjectName(QStringLiteral("RenderSummary"));
    m_summary->setWordWrap(true);
    if (m_r21)
        m_summary->setContentsMargins(10, 0, 10, 6);
    m_summary->hide();
    layout->addWidget(m_summary);

    // Where new jobs render: here, or on a computer the user set up (export/RemoteRender).
    auto* where = new QHBoxLayout;
    where->setContentsMargins(m_r21 ? 10 : 0, m_r21 ? 4 : 0, m_r21 ? 10 : 0, m_r21 ? 4 : 0);
    auto* whereLabel = new QLabel(tr("Render on"));
    m_renderOn = new QComboBox;
    m_renderOn->setObjectName(QStringLiteral("renderOn"));
    m_renderOn->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    m_renderOn->setMinimumContentsLength(10);
    where->addWidget(whereLabel);
    where->addWidget(m_renderOn, 1);
    layout->addLayout(where);
    reloadComputers();
    connect(m_renderOn, &QComboBox::activated, this, [this](int i) {
        if (m_renderOn->itemData(i).toString() != QLatin1String("\n")) {
            m_chosenComputer = m_renderOn->itemData(i).toString();
            return;
        }
        RemoteComputersDialog dialog(this);
        dialog.exec();
        reloadComputers();
    });

    if (m_r21) {
        auto* footer = new deliver::Band(deliver::Band::Fill::Panel);
        footer->setObjectName(QStringLiteral("RenderQueueFooter"));
        footer->setLines(true, false);
        footer->setFixedHeight(kFooterHeight);
        auto* buttons = new QHBoxLayout(footer);
        buttons->setContentsMargins(20, 15, 20, 12);
        buttons->setSpacing(8);
        m_clear = new deliver::PillButton(tr("Clear Finished"));
        m_stop = new deliver::PillButton(tr("Stop"));
        m_renderAll = new deliver::PillButton(tr("Render All"));
        m_renderAll->setFixedWidth(112);
        buttons->addStretch(1);
        buttons->addWidget(m_clear);
        buttons->addWidget(m_stop);
        buttons->addWidget(m_renderAll);
        layout->addWidget(footer);
    } else {
        auto* buttons = new QHBoxLayout;
        m_renderAll = new QPushButton(icon(QStringLiteral("play")), tr("Render All"));
        m_stop = new QPushButton(icon(QStringLiteral("stop")), tr("Stop"));
        m_clear = new QPushButton(tr("Clear Finished"));
        buttons->addWidget(m_renderAll, 1);
        buttons->addWidget(m_stop);
        buttons->addWidget(m_clear);
        layout->addLayout(buttons);
    }
    setContentWidget(body);

    connect(m_renderAll, &QPushButton::clicked, m_queue, &RenderQueue::startAll);
    connect(m_stop, &QPushButton::clicked, m_queue, &RenderQueue::stop);
    connect(m_clear, &QPushButton::clicked, m_queue, &RenderQueue::clearFinished);
    connect(m_queue, &RenderQueue::jobAdded, this, &RenderQueuePanel::addCard);
    connect(m_queue, &RenderQueue::jobRemoved, this, &RenderQueuePanel::removeCard);
    connect(m_queue, &RenderQueue::jobChanged, this, &RenderQueuePanel::updateCard);
    connect(m_queue, &RenderQueue::runningChanged, this, &RenderQueuePanel::updateButtons);
    connect(m_queue, &RenderQueue::runningChanged, this, &RenderQueuePanel::onRunningChanged);
    for (const RenderQueue::Job& job : m_queue->jobs()) {
        addCard(job.id);
    }
    updateButtons();
}

QString RenderQueuePanel::summaryText() const
{
    return m_summary->isVisible() || !m_summary->text().isEmpty() ? m_summary->text() : QString();
}

void RenderQueuePanel::onRunningChanged(bool running)
{
    // The queue may pause between jobs: a run lasts until nothing is queued or rendering.
    bool pending = false;
    for (const RenderQueue::Job& job : m_queue->jobs()) {
        const bool open = job.status == RenderQueue::Status::Queued
            || job.status == RenderQueue::Status::Rendering;
        if (open && !m_runStarted.contains(job.id) && (running || m_queue->isRunning()))
            m_runStarted.append(job.id);
        pending |= open;
    }
    if (running) {
        m_summary->hide();
        return;
    }
    if (pending || m_runStarted.isEmpty())
        return;
    int done = 0;
    int failed = 0;
    int cancelled = 0;
    for (const RenderQueue::Job& job : m_queue->jobs()) {
        if (!m_runStarted.contains(job.id))
            continue;
        done += job.status == RenderQueue::Status::Done;
        failed += job.status == RenderQueue::Status::Failed;
        cancelled += job.status == RenderQueue::Status::Cancelled;
    }
    m_runStarted.clear();
    QStringList parts;
    if (done > 0)
        parts << (done == 1 ? tr("1 job rendered") : tr("%1 jobs rendered").arg(done));
    if (failed > 0)
        parts << tr("%1 failed").arg(failed);
    if (cancelled > 0)
        parts << tr("%1 stopped").arg(cancelled);
    if (parts.isEmpty())
        return;
    const QString text
        = (failed > 0 ? tr("Render finished with errors: %1") : tr("Render complete: %1"))
              .arg(parts.join(QStringLiteral(", ")));
    m_summary->setText(text);
    m_summary->show();
    // Long renders run in the background: flash the task bar entry when the window is not
    // active (KDE / Windows "needs attention"), as Resolve signals a finished render.
    QApplication::alert(window());
    emit runFinished(text);
}

void RenderQueuePanel::addCard(quint64 id)
{
    auto* card = new RenderJobCard(m_queue, id, [this](quint64 job) { emit editRequested(job); });
    card->onGoBack
        = [this](quint64 job, GoBack where) { emit goBackRequested(job, where); };
    m_cards.insert(id, card);
    if (m_r21) {
        card->onSelect = [this](quint64 job) { selectCard(job); };
        m_list->insertWidget(m_list->count() - 3, card); // before the empty label and the stretches
        selectCard(id);
    } else {
        m_list->insertWidget(m_list->count() - 1, card); // before the stretch
    }
    updateButtons();
}

void RenderQueuePanel::selectCard(quint64 id)
{
    for (auto it = m_cards.cbegin(); it != m_cards.cend(); ++it)
        it.value()->setSelected(it.key() == id);
}

void RenderQueuePanel::setChange(quint64 id, const QString& firstChange, bool soundOnly)
{
    if (RenderJobCard* card = m_cards.value(id))
        card->setChange(firstChange, soundOnly);
}

void RenderQueuePanel::setEditingJob(quint64 id)
{
    for (auto it = m_cards.cbegin(); it != m_cards.cend(); ++it)
        it.value()->setEditing(it.key() == id);
}

void RenderQueuePanel::removeCard(quint64 id)
{
    if (RenderJobCard* card = m_cards.take(id)) {
        card->deleteLater();
    }
    updateButtons();
}

void RenderQueuePanel::updateCard(quint64 id)
{
    if (RenderJobCard* card = m_cards.value(id)) {
        card->refresh();
    }
    updateButtons();
}

void RenderQueuePanel::updateButtons()
{
    bool queued = false;
    bool finished = false;
    for (const RenderQueue::Job& job : m_queue->jobs()) {
        queued |= job.status == RenderQueue::Status::Queued;
        finished |= job.status == RenderQueue::Status::Done
            || job.status == RenderQueue::Status::Failed
            || job.status == RenderQueue::Status::Cancelled;
    }
    m_empty->setVisible(m_cards.isEmpty());
    m_renderAll->setEnabled(queued && !m_queue->isRunning());
    m_stop->setEnabled(m_queue->isRunning());
    m_clear->setEnabled(finished);
    // Stop and Clear Finished only show while they can be used (Resolve has Render All alone).
    if (m_r21) {
        m_stop->setVisible(m_queue->isRunning());
        m_clear->setVisible(finished);
    }
}

} // namespace kk
