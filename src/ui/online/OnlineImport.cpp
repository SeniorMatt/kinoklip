// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/online/OnlineImport.h"

#include "core/MediaPool.h"
#include "core/MediaUsage.h"
#include "core/Preferences.h"
#include "core/Project.h"
#include "core/Timeline.h"
#include "online/OnlineProvider.h"
#include "online/OnlineTransfer.h"
#include "ui/common/AppContext.h"
#include "ui/common/MediaImport.h"
#include "ui/common/MediaStore.h"

#include <QClipboard>
#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QGuiApplication>
#include <QMessageBox>
#include <QPointer>
#include <QProgressDialog>
#include <QSet>
#include <QSettings>
#include <QStandardPaths>

namespace kk::online {

namespace {

constexpr qint64 kMaxDownloadBytes = qint64(8) << 30;

QString tr(const char* text)
{
    return QCoreApplication::translate("kk::online", text);
}

/// Files being downloaded, so that a second click does not write the same .part twice.
QSet<QString>& running()
{
    static QSet<QString> paths;
    return paths;
}

class ImportJob final : public QObject
{
public:
    ImportJob(AppContext& ctx, const Result& result, QString path, QWidget* window,
        std::function<void(const QStringList&)> done, std::optional<QString> binId)
        : QObject(window)
        , m_ctx(ctx)
        , m_result(result)
        , m_path(std::move(path))
        , m_window(window)
        , m_done(std::move(done))
        , m_binId(std::move(binId))
        , m_transfer(new Transfer(*provider(result.provider), this))
    {
        running().insert(m_path);
        m_transfer->setMaxBytes(kMaxDownloadBytes);
        m_dialog = new QProgressDialog(
            tr("Downloading \"%1\"…").arg(m_result.title), tr("Cancel"), 0, 1000, window);
        m_dialog->setObjectName(QStringLiteral("OnlineDownloadDialog"));
        m_dialog->setWindowTitle(tr("Online Resources"));
        m_dialog->setAutoClose(false);
        m_dialog->setAutoReset(false);
        m_dialog->setMinimumDuration(0);
        connect(m_dialog, &QProgressDialog::canceled, m_transfer, &Transfer::cancel);
        connect(m_transfer, &Transfer::progress, this, [this](qint64 got, qint64 total) {
            m_dialog->setMaximum(total > 0 ? 1000 : 0);
            if (total > 0)
                m_dialog->setValue(int(got * 1000 / total));
        });
        connect(m_transfer, &Transfer::finished, this, &ImportJob::onDownloaded);
        // Another project: the file belongs to the one it was asked for.
        connect(ctx.project, &Project::projectReset, this, [this] {
            m_done = {};
            m_transfer->cancel();
        });
        m_dialog->show();
        m_transfer->download(m_result.downloadUrl, m_path, m_result.sizeBytes);
    }

    ~ImportJob() override
    {
        running().remove(m_path);
        delete m_dialog;
    }

private:
    void onDownloaded(const QString& error)
    {
        m_dialog->hide();
        if (m_transfer->cancelled()) {
            deleteLater();
            return;
        }
        if (!error.isEmpty()) {
            auto* box = new QMessageBox(QMessageBox::Warning, tr("Online Resources"),
                tr("\"%1\" could not be downloaded.").arg(m_result.title),
                QMessageBox::Retry | QMessageBox::Close, m_window);
            box->setObjectName(QStringLiteral("OnlineDownloadFailed"));
            box->setTextFormat(Qt::PlainText);
            box->setInformativeText(error);
            box->setAttribute(Qt::WA_DeleteOnClose);
            connect(box, &QMessageBox::finished, this, [this](int button) {
                if (button != QMessageBox::Retry) {
                    deleteLater();
                    return;
                }
                m_dialog->reset();
                m_dialog->show();
                m_transfer->download(m_result.downloadUrl, m_path, m_result.sizeBytes);
            });
            box->open();
            return;
        }
        addToPool();
        deleteLater();
    }

    void addToPool()
    {
        const OnlineCredit credit = m_result.credit(QDateTime::currentDateTimeUtc());
        QStringList ids;
        const auto after = [&](MediaPool& pool, const QStringList& paths) {
            for (const QString& path : paths) {
                const MediaItem* item = pool.itemByPath(path);
                if (!item)
                    continue;
                const QString id = item->id;
                MediaMetadata metadata = item->metadata;
                pool.setOnlineCredit(id, credit);
                if (metadata.description.isEmpty()) {
                    metadata.description = creditLine(credit);
                    pool.setMetadata(id, metadata);
                }
                ids << id;
            }
        };
        importMediaWithFeedback(m_ctx, {m_path}, m_window, m_binId, after);
        if (ids.isEmpty())
            return;
        const QStringList warnings = licenceWarnings(credit);
        if (!warnings.isEmpty()) {
            auto* box = new QMessageBox(QMessageBox::Warning, tr("Licence"),
                QStringLiteral("%1 (%2)").arg(m_result.title, credit.licence), QMessageBox::Ok,
                m_window);
            box->setObjectName(QStringLiteral("OnlineLicenceWarning"));
            box->setTextFormat(Qt::PlainText);
            box->setInformativeText(warnings.join(QLatin1Char('\n')));
            box->setAttribute(Qt::WA_DeleteOnClose);
            box->open();
        }
        if (m_done)
            m_done(ids);
    }

    AppContext& m_ctx;
    Result m_result;
    QString m_path;
    QPointer<QWidget> m_window;
    std::function<void(const QStringList&)> m_done;
    std::optional<QString> m_binId;
    Transfer* m_transfer;
    QProgressDialog* m_dialog = nullptr;
};

} // namespace

QString downloadFolder(const AppContext& ctx)
{
    if (ctx.mediaStore && ctx.mediaStore->storesMedia())
        return QStandardPaths::writableLocation(QStandardPaths::TempLocation)
            + QStringLiteral("/kinoklip-online");
    const QString chosen = QSettings().value(QLatin1String(prefs::kOnlineFolder)).toString();
    if (!chosen.isEmpty() && QDir::isAbsolutePath(chosen))
        return chosen;
    const QString project = ctx.project ? ctx.project->filePath() : QString();
    if (!project.isEmpty())
        return QFileInfo(project).absolutePath() + QStringLiteral("/Online Media");
    return QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)
        + QStringLiteral("/Online Media");
}

void importResult(AppContext& ctx, const Result& result, QWidget* parent,
    std::function<void(const QStringList&)> done, const std::optional<QString>& binId)
{
    if (!ctx.project || !parent || !provider(result.provider) || result.downloadUrl.isEmpty())
        return;
    const QString path = QDir(downloadFolder(ctx))
                             .filePath(safeFileName(result.title, result.provider,
                                 result.downloadUrl.toString(), result.extension));
    if (running().contains(path))
        return;
    new ImportJob(ctx, result, path, parent->window(), std::move(done), binId);
}

QVector<OnlineCredit> creditsOfTimeline(const Project& project)
{
    QVector<OnlineCredit> credits;
    const MediaPoolState& pool = project.mediaPool()->state();
    QSet<QString> seenItems;
    QSet<quint64> seenTimelines;
    std::function<void(const TimelineData&)> walk = [&](const TimelineData& data) {
        for (const auto* tracks : {&data.videoTracks, &data.audioTracks}) {
            for (const TrackData& track : *tracks) {
                for (const ClipData& clip : track.clips) {
                    if (clip.kind == ClipKind::Nested && !seenTimelines.contains(clip.nestedUid)) {
                        seenTimelines.insert(clip.nestedUid);
                        if (const auto nested = project.timelineData(clip.nestedUid))
                            walk(*nested);
                    }
                    const QString id = usage::itemIdOf(clip, pool);
                    if (id.isEmpty() || seenItems.contains(id))
                        continue;
                    seenItems.insert(id);
                    if (const MediaItem* item = project.mediaPool()->item(id);
                        item && !item->online.isEmpty())
                        credits.append(item->online);
                }
            }
        }
    };
    walk(project.timeline()->data());
    return credits;
}

void copyCredits(AppContext& ctx, QWidget* parent)
{
    if (!ctx.project)
        return;
    const QVector<OnlineCredit> credits = creditsOfTimeline(*ctx.project);
    const QString text = creditsText(credits);
    QStringList warnings;
    for (const OnlineCredit& c : credits)
        for (const QString& w : licenceWarnings(c))
            warnings << QStringLiteral("%1: %2").arg(c.title, w);
    if (!text.isEmpty())
        QGuiApplication::clipboard()->setText(text);
    auto* box = new QMessageBox(warnings.isEmpty() ? QMessageBox::Information : QMessageBox::Warning,
        tr("Copy Credits"),
        text.isEmpty() ? tr("The current timeline uses no media from online.")
                       : tr("The credits are on the clipboard."),
        QMessageBox::Ok, parent);
    box->setObjectName(QStringLiteral("OnlineCreditsDialog"));
    box->setTextFormat(Qt::PlainText);
    if (!text.isEmpty())
        box->setInformativeText(warnings.isEmpty()
                ? text
                : warnings.join(QLatin1Char('\n')) + QStringLiteral("\n\n") + text);
    box->setAttribute(Qt::WA_DeleteOnClose);
    box->open();
}

} // namespace kk::online
