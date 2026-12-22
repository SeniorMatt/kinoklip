// SPDX-License-Identifier: GPL-3.0-or-later
// Quick Export: the dialog and the job it adds to the Deliver page's render queue.
#include "ui/deliver/QuickExport.h"

#include "core/Project.h"
#include "export/ExportPresets.h"
#include "export/RenderQueue.h"
#include "render/RenderTypes.h"
#include "ui/common/ActionRegistry.h"
#include "ui/common/AppContext.h"

#include <QAction>
#include <QComboBox>
#include <QDir>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QProgressBar>
#include <QPushButton>
#include <QRegularExpression>
#include <QSettings>
#include <QStandardPaths>
#include <QVBoxLayout>

#include "platform/FileDialogs.h"

namespace kk {

namespace {

constexpr auto kLastDirKey = "paths/lastExportDir";

QString timelineTitle(AppContext& ctx)
{
    QString name;
    if (ctx.project) {
        name = ctx.project->timeline()->snapshot()->name;
        if (name.isEmpty())
            name = ctx.project->name();
    }
    // A file name: no path separators or characters Windows refuses.
    name.replace(QRegularExpression(QStringLiteral("[\\\\/:*?\"<>|]")), QStringLiteral("_"));
    name = name.trimmed();
    return name.isEmpty() ? QStringLiteral("Timeline") : name;
}

QString defaultFolder(AppContext& ctx)
{
    const QString last = QSettings().value(QLatin1String(kLastDirKey)).toString();
    if (!last.isEmpty() && QFileInfo(last).isDir())
        return last;
    if (ctx.project && !ctx.project->filePath().isEmpty())
        return QFileInfo(ctx.project->filePath()).absolutePath();
    const QString movies = QStandardPaths::writableLocation(QStandardPaths::MoviesLocation);
    return movies.isEmpty() ? QDir::homePath() : movies;
}

} // namespace

QStringList quickExportPresetIds()
{
    static const QStringList wanted = {QStringLiteral("youtube_1080p"),
        QStringLiteral("h265_mp4"), QStringLiteral("youtube_4k"), QStringLiteral("vimeo_1080p"),
        QStringLiteral("x_1080p"), QStringLiteral("av1_mp4"), QStringLiteral("master_prores_hq")};
    QStringList ids;
    const ExportPresets presets;
    for (const QString& id : wanted) {
        if (presets.find(id))
            ids << id;
    }
    return ids;
}

quint64 startQuickExport(
    AppContext& ctx, RenderQueue& queue, const QuickExportRequest& request, QString* error)
{
    auto fail = [error](const QString& text) {
        if (error)
            *error = text;
        return quint64(0);
    };
    if (!ctx.project)
        return fail(QObject::tr("No project is open."));
    ExportSettings settings;
    const ExportPresets presets;
    if (!presets.apply(request.presetId, settings, ctx.project->timeline()->data()))
        return fail(QObject::tr("Unknown export preset."));
    const QString base = request.fileName.trimmed();
    if (base.isEmpty() || request.folder.trimmed().isEmpty())
        return fail(QObject::tr("Choose a file name and a folder."));
    settings.outputPath = withContainerExtension(
        QDir(request.folder.trimmed()).filePath(base), settings.container);
    QString problem;
    if (!settings.validate(&problem))
        return fail(problem);
    const auto timeline = ctx.project->timeline()->snapshot();
    const auto [first, end] = settings.frameRange(*timeline);
    if (end <= first)
        return fail(QObject::tr("Nothing to render: the timeline is empty."));
    const QString name = QStringLiteral("%1 - %2").arg(
        timeline->name.isEmpty() ? ctx.project->name() : timeline->name,
        QFileInfo(settings.outputPath).fileName());
    const quint64 id = queue.addJob(
        name, settings, timeline, makeMediaPathMap(ctx.project->mediaPool()->state()));
    queue.start(id);
    return id;
}

QuickExportDialog::QuickExportDialog(AppContext& ctx, RenderQueue& queue, QWidget* parent)
    : QDialog(parent)
    , m_ctx(ctx)
    , m_queue(queue)
{
    setObjectName(QStringLiteral("QuickExportDialog"));
    setWindowTitle(tr("Quick Export"));
    setModal(true);

    m_preset = new QComboBox(this);
    m_preset->setObjectName(QStringLiteral("QuickExportPreset"));
    const ExportPresets presets;
    for (const QString& id : quickExportPresetIds()) {
        const ExportPreset* p = presets.find(id);
        m_preset->addItem(p->name, id);
        m_preset->setItemData(m_preset->count() - 1, p->description, Qt::ToolTipRole);
    }
    m_name = new QLineEdit(timelineTitle(ctx), this);
    m_name->setObjectName(QStringLiteral("QuickExportName"));
    m_name->setAccessibleName(tr("File name"));
    m_folder = new QLineEdit(defaultFolder(ctx), this);
    m_folder->setObjectName(QStringLiteral("QuickExportFolder"));
    m_folder->setAccessibleName(tr("Folder"));
    auto* browse = new QPushButton(tr("Browse…"), this);
    browse->setObjectName(QStringLiteral("QuickExportBrowse"));
    auto* folderRow = new QHBoxLayout;
    folderRow->addWidget(m_folder, 1);
    folderRow->addWidget(browse);

    m_progress = new QProgressBar(this);
    m_progress->setObjectName(QStringLiteral("QuickExportProgress"));
    m_progress->setRange(0, 1000);
    m_progress->setVisible(false);
    m_status = new QLabel(this);
    m_status->setObjectName(QStringLiteral("QuickExportStatus"));
    m_status->setWordWrap(true);
    m_export = new QPushButton(tr("Export"), this);
    m_export->setObjectName(QStringLiteral("QuickExportButton"));
    m_export->setDefault(true);
    m_close = new QPushButton(tr("Cancel"), this);
    m_close->setObjectName(QStringLiteral("QuickExportCancel"));

    auto* form = new QFormLayout;
    form->addRow(tr("Preset"), m_preset);
    form->addRow(tr("File name"), m_name);
    form->addRow(tr("Folder"), folderRow);
    auto* buttons = new QHBoxLayout;
    buttons->addStretch(1);
    buttons->addWidget(m_close);
    buttons->addWidget(m_export);
    auto* layout = new QVBoxLayout(this);
    layout->addLayout(form);
    layout->addWidget(m_progress);
    layout->addWidget(m_status);
    layout->addLayout(buttons);
    setMinimumWidth(440);

    connect(browse, &QPushButton::clicked, this, [this] { this->browse(); });
    connect(m_export, &QPushButton::clicked, this, [this] { startExport(); });
    connect(m_close, &QPushButton::clicked, this, [this] {
        // While rendering, Cancel stops the job; otherwise it closes the dialog.
        const RenderQueue::Job* job = m_jobId ? m_queue.job(m_jobId) : nullptr;
        if (job && job->status == RenderQueue::Status::Rendering)
            m_queue.cancel(m_jobId);
        else
            reject();
    });
    connect(&m_queue, &RenderQueue::jobChanged, this, [this](quint64 id) { updateProgress(id); });
    connect(&m_queue, &RenderQueue::jobFinished, this, [this](quint64 id, bool) { updateProgress(id); });
}

QuickExportRequest QuickExportDialog::request() const
{
    return {m_preset->currentData().toString(), m_name->text(), m_folder->text()};
}

void QuickExportDialog::browse()
{
    const QString dir = platform::getExistingDirectory(
        this, tr("Export Folder"), QLatin1String(kLastDirKey), m_folder->text());
    if (!dir.isEmpty())
        m_folder->setText(dir);
}

void QuickExportDialog::startExport()
{
    QString error;
    const quint64 id = startQuickExport(m_ctx, m_queue, request(), &error);
    if (!id) {
        m_status->setText(error);
        return;
    }
    QSettings().setValue(QLatin1String(kLastDirKey), m_folder->text().trimmed());
    m_jobId = id;
    m_export->setEnabled(false);
    m_progress->setVisible(true);
    updateProgress(id);
}

void QuickExportDialog::updateProgress(quint64 id)
{
    if (id != m_jobId)
        return;
    const RenderQueue::Job* job = m_queue.job(id);
    if (!job)
        return;
    m_progress->setValue(int(job->progress.fraction() * 1000));
    m_status->setText(RenderQueue::statusText(*job));
    const bool running = job->status == RenderQueue::Status::Rendering
        || job->status == RenderQueue::Status::Queued;
    m_close->setText(running ? tr("Stop") : tr("Close"));
    m_export->setEnabled(!running);
}

void connectQuickExport(AppContext& ctx, QWidget* window, std::function<RenderQueue*()> queue)
{
    if (!ctx.actions || !ctx.project)
        return;
    QAction* action = ctx.actions->action(QStringLiteral("file.quick_export"));
    if (!action)
        return;
    AppContext* c = &ctx;
    auto refresh = [c, action] {
        action->setEnabled(c->project->timeline()->snapshot()->duration() > 0);
    };
    refresh();
    QObject::connect(c->project->timeline(), &Timeline::changed, action, refresh);
    QObject::connect(action, &QAction::triggered, window, [c, window, queue = std::move(queue)] {
        RenderQueue* q = queue();
        if (!q)
            return;
        QuickExportDialog dialog(*c, *q, window);
        dialog.exec();
    });
}

} // namespace kk
