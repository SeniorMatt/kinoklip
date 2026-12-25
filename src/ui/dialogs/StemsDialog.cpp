// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/dialogs/StemsDialog.h"

#include "core/EditOps.h"
#include "core/MediaPool.h"
#include "core/Project.h"
#include "core/Timeline.h"
#include "ui/common/DialogSizing.h"

#include <QDialogButtonBox>
#include <QFileInfo>
#include <QLabel>
#include <QProgressBar>
#include <QVBoxLayout>

namespace kk {

StemsDialog::StemsDialog(Project* project, const QStringList& mediaIds,
    const QVector<quint64>& clipIds, QWidget* parent)
    : QDialog(parent)
    , m_project(project)
    , m_clipIds(clipIds)
    , m_timeline(project->activeTimelineUid())
{
    setObjectName(QStringLiteral("StemsDialog"));
    setWindowTitle(tr("Separate Stems"));
    const auto addJob = [this](const QString& mediaId, int audioTrack) {
        const MediaItem* item = m_project->mediaPool()->item(mediaId);
        if (!item || item->isTimeline() || !item->info.hasAudio)
            return;
        Job job;
        job.mediaId = mediaId;
        job.request.path = item->path;
        job.request.audioTrack = audioTrack;
        job.request.directory = stems::stemsDirectory(item->path, audioTrack);
        job.request.baseName = QFileInfo(item->path).completeBaseName();
        for (const Job& other : std::as_const(m_jobs)) {
            if (other.request.directory == job.request.directory)
                return;
        }
        m_jobs.append(job);
    };
    for (const QString& id : mediaIds)
        addJob(id, -1);
    const TimelineData& data = project->timeline()->data();
    for (const quint64 id : clipIds) {
        if (const ClipData* clip = editops::clipById(data, id))
            addJob(clip->mediaId, clip->audioStream);
    }

    m_status = new QLabel(tr("Separating vocals, drums, bass and the rest on this computer. This "
                             "is an optional AI tool."));
    m_status->setObjectName(QStringLiteral("StemsStatus"));
    m_status->setWordWrap(true);
    m_progress = new QProgressBar;
    m_progress->setObjectName(QStringLiteral("StemsProgress"));
    m_progress->setRange(0, 1000);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Cancel);
    connect(buttons, &QDialogButtonBox::rejected, this, &StemsDialog::reject);
    auto* layout = new QVBoxLayout(this);
    layout->addWidget(m_status);
    layout->addWidget(m_progress);
    layout->addStretch(1);
    layout->addWidget(buttons);
    dialogsizing::fit(this, QSize(460, 160));
}

StemsDialog::~StemsDialog()
{
    m_cancel = true;
    if (m_worker.joinable())
        m_worker.join();
}

QString StemsDialog::statusText() const
{
    return m_status->text();
}

void StemsDialog::start()
{
    if (m_running || m_jobs.isEmpty())
        return;
    m_running = true;
    m_cancel = false;
    m_worker = std::thread([this, jobs = m_jobs] {
        QString error;
        bool ok = true;
        for (int i = 0; ok && i < jobs.size(); ++i) {
            ok = stems::separateFile(
                jobs[i].request, &m_cancel,
                [this, i, n = jobs.size()](double p) {
                    QMetaObject::invokeMethod(this,
                        [this, v = int((i + p) * 1000 / n)] { m_progress->setValue(v); },
                        Qt::QueuedConnection);
                },
                &error);
        }
        QMetaObject::invokeMethod(
            this, [this, ok, error] { finish(ok, error); }, Qt::QueuedConnection);
    });
}

void StemsDialog::finish(bool ok, const QString& error)
{
    if (m_worker.joinable())
        m_worker.join();
    m_running = false;
    if (ok && !m_cancel) {
        apply();
        accept();
    } else if (m_cancel) {
        QDialog::reject();
    } else {
        m_status->setText(tr("The stems could not be made: %1").arg(error));
    }
    emit done_(ok);
}

void StemsDialog::reject()
{
    if (!m_running) {
        QDialog::reject();
        return;
    }
    m_cancel = true; // finish() closes the dialog once the worker has stopped
    m_status->setText(tr("Cancelling…"));
}

void StemsDialog::apply()
{
    m_project->beginEdit(tr("Separate Stems"));
    QHash<QString, QStringList> made; // by stem folder: the four media ids
    for (const Job& job : std::as_const(m_jobs)) {
        const MediaItem* source = m_project->mediaPool()->item(job.mediaId);
        const QString bin = source ? source->binId : QString();
        QStringList ids;
        for (const QString& file : stems::outputFiles(job.request)) {
            // Asked again: the files are in the pool already.
            QString id;
            for (const MediaItem& m : m_project->mediaPool()->state().items) {
                if (m.path == file)
                    id = m.id;
            }
            if (id.isEmpty()) {
                const ImportResult r = m_project->importMedia({file}, bin);
                id = r.importedIds.value(0);
            }
            ids.append(id);
        }
        made.insert(job.request.directory, ids);
    }

    if (!m_clipIds.isEmpty() && m_project->activeTimelineUid() == m_timeline) {
        TimelineData& data = m_project->timeline()->mutableData();
        const QStringList names = stems::stemNames();
        // Four new tracks below the others, shared by the clips.
        const int first = int(data.audioTracks.size());
        for (int stem = 0; stem < stems::kStems; ++stem) {
            const int index = editops::addTrack(data, TrackType::Audio);
            data.audioTracks[size_t(index)].name = names[stem];
        }
        for (const quint64 clipId : std::as_const(m_clipIds)) {
            const auto loc = editops::findClip(data, clipId);
            if (!loc)
                continue;
            const ClipData clip = *editops::clipById(data, clipId);
            const MediaItem* item = m_project->mediaPool()->item(clip.mediaId);
            if (!item)
                continue;
            const QStringList ids
                = made.value(stems::stemsDirectory(item->path, clip.audioStream));
            if (ids.size() != stems::kStems)
                continue;
            for (int stem = 0; stem < stems::kStems; ++stem) {
                if (ids[stem].isEmpty())
                    continue;
                ClipData part = clip; // same times, speed, levels and fades: in sync
                part.id = 0;
                part.mediaId = ids[stem];
                part.name = QStringLiteral("%1 - %2").arg(
                    clip.name.isEmpty() ? item->name : clip.name, names[stem]);
                part.audioStream = -1;
                part.linkGroup = 0;
                part.transitionIn.reset();
                part.transitionOut.reset();
                editops::overwriteClip(data, {TrackType::Audio, first + stem}, part);
            }
            // The original stays, switched off.
            if (ClipData* original = editops::clipById(data, clipId))
                original->enabled = false;
        }
    }
    m_project->endEdit();
}

} // namespace kk
