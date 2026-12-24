// SPDX-License-Identifier: GPL-3.0-or-later
// ProjectController, single-file projects (docs/single-file-project.md, spec section 39): the
// open container and its lock, Save As between the two kinds, copying imported media in, and
// File > Pack / Unpack / Compact / Verify Project.
#include "app/AppInfo.h"
#include "app/AutosaveController.h"
#include "app/ProjectController.h"
#include "core/MediaPool.h"
#include "core/Plural.h"
#include "core/Preferences.h"
#include "core/Project.h"
#include "export/MediaTransfer.h"
#include "export/RenderCacheManager.h"
#include "media/MediaCache.h"
#include "pack/EmbeddedMedia.h"
#include "pack/FontFiles.h"
#include "pack/ProjectArchive.h"
#include "pack/ProjectPackage.h"
#include "platform/FileDialogs.h"
#include "playback/PlaybackEngine.h"
#include "projects/ProjectLock.h"
#include "render/Compositor.h"
#include "ui/common/ActionRegistry.h"
#include "ui/common/AppContext.h"
#include "ui/common/MediaManagement.h"
#include "ui/common/ProgressTask.h"
#include "ui/dialogs/MergeProjectDialog.h"
#include "ui/dialogs/MediaSelectionWidget.h"
#include "ui/dialogs/MediaTransferDialog.h"

#include <QAction>
#include <QCheckBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QVBoxLayout>
#include <QCoreApplication>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocale>
#include <QMessageBox>
#include <QPushButton>
#include <QSaveFile>
#include <QTimer>

#include <algorithm>

namespace kk {

namespace {
constexpr char kLastProjectDirKey[] = "paths/lastProjectDir";
constexpr int kMaxListed = 12; // names listed in a message box (the rest in its details)

QString native(const QString& path)
{
    return QDir::toNativeSeparators(path);
}

QString sizeText(qint64 bytes)
{
    return QLocale().formattedDataSize(bytes);
}

QString singleFileFilter()
{
    return QObject::tr("Single-file project (*.%1)").arg(QLatin1String(pack::kContainerSuffix));
}

/// The first kMaxListed lines of @p lines, plus "... and N more".
QString shortList(const QStringList& lines)
{
    QStringList shown = lines.mid(0, kMaxListed);
    if (lines.size() > kMaxListed)
        shown.append(QObject::tr("… and %1 more").arg(lines.size() - kMaxListed));
    return shown.join(QLatin1Char('\n'));
}

/// What "only used media" and "trim" did, for the notice after writing.
QString selectionReport(int removed, int trimmed, const QStringList& notes)
{
    QString text;
    if (removed > 0)
        text += QLatin1String("\n\n")
            + plural(removed, QObject::tr("%n unused media pool item was left out."),
                QObject::tr("%n unused media pool items were left out."));
    if (trimmed > 0)
        text += QLatin1String("\n\n")
            + plural(trimmed, QObject::tr("%n file was trimmed without recoding."),
                QObject::tr("%n files were trimmed without recoding."));
    if (!notes.isEmpty())
        text += QLatin1String("\n\n") + shortList(notes);
    return text;
}

/// A container opened for this window, before it replaces the current one.
struct Held
{
    std::unique_ptr<pack::ProjectPackage> package;
    std::unique_ptr<ProjectLock> lock; ///< null = read-only
    QString readOnlyReason;
    bool lockWasCurrent = false; ///< the lock was the window's own (the same file again)
};

/// Takes the lock of @p path (or the window's own lock @p current if it is that file's) and
/// opens the container, writable if the lock was free and the file can be written.
bool openHeld(const QString& path, std::unique_ptr<ProjectLock>& current, Held* out, QString* error)
{
    const QString absolute = QDir::cleanPath(QFileInfo(path).absoluteFilePath());
    if (current && current->projectPath() == absolute) {
        out->lock = std::move(current);
        out->lockWasCurrent = true;
    } else {
        out->lock = ProjectLock::acquire(absolute);
    }
    if (!out->lock)
        out->readOnlyReason = QObject::tr("it is open in another window or program");
    else if (!QFileInfo(absolute).isWritable())
        out->readOnlyReason = QObject::tr("the file cannot be written here");
    const bool writable = out->readOnlyReason.isEmpty();
    QString why;
    out->package = pack::ProjectPackage::open(absolute, writable, &why);
    if (!out->package && writable) {
        // E.g. a read-only file system that still reports the file as writable.
        out->package = pack::ProjectPackage::open(absolute, false, &why);
        if (out->package)
            out->readOnlyReason = QObject::tr("the file cannot be written here");
    }
    if (!out->package) {
        if (out->lockWasCurrent)
            current = std::move(out->lock);
        if (error)
            *error = QObject::tr("Cannot open %1: %2").arg(native(absolute), why);
        return false;
    }
    if (!out->readOnlyReason.isEmpty() && !out->lockWasCurrent)
        out->lock.reset(); // read-only: nothing to protect
    else if (!out->readOnlyReason.isEmpty())
        current = std::move(out->lock);
    return true;
}

/// Rewrites a runtime document's media paths inside @p container to the same entry below
/// @p folder (the media an Unpack wrote there), so the document becomes a linked project.
QByteArray relinkToFolder(
    const QByteArray& runtime, const QString& container, const QString& folder)
{
    QJsonObject root = QJsonDocument::fromJson(runtime).object();
    QJsonObject pool = root.value(QLatin1String("mediaPool")).toObject();
    QJsonArray items = pool.value(QLatin1String("items")).toArray();
    const QString prefix = QDir::cleanPath(container) + QLatin1Char('/');
    const QDir dir(folder);
    for (qsizetype i = 0; i < items.size(); ++i) {
        QJsonObject item = items.at(i).toObject();
        const QString path = item.value(QLatin1String("path")).toString();
        if (!path.startsWith(prefix))
            continue;
        const QString entry = path.mid(prefix.size());
        item[QLatin1String("path")] = dir.absoluteFilePath(entry);
        item[QLatin1String("relativePath")] = entry;
        item.remove(QLatin1String("embedded"));
        items.replace(i, item);
    }
    pool[QLatin1String("items")] = items;
    root[QLatin1String("mediaPool")] = pool;
    return pack::lutsToFolder(
        QJsonDocument(root).toJson(QJsonDocument::Indented), container, folder);
}

bool writeFile(const QString& path, const QByteArray& bytes, QString* error)
{
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size() || !file.commit()) {
        if (error)
            *error = QObject::tr("Cannot write %1: %2").arg(native(path), file.errorString());
        return false;
    }
    return true;
}
} // namespace

// ---- The open container ----

bool ProjectController::isSingleFile() const
{
    return pack::isContainerFile(m_ctx.project->filePath());
}

bool ProjectController::openContainer(const QString& path, QString* error, QWidget* dialogParent)
{
    const QString absolute = QFileInfo(path).absoluteFilePath();
    Held held;
    if (!openHeld(absolute, m_lock, &held, error))
        return false;
    const bool writable = held.readOnlyReason.isEmpty();
    // On failure the current project (and its container) stay as they are.
    const auto restoreLock = [&] {
        if (held.lockWasCurrent && held.lock)
            m_lock = std::move(held.lock);
    };
    QString why;
    if (!held.package->hasDocument()) {
        // A container without a document yet: an empty project named after the file.
        m_ctx.project->newProject();
        m_ctx.project->setName(QFileInfo(absolute).completeBaseName());
        m_ctx.project->markSaved(absolute);
    } else {
        const QByteArray document = held.package->document(&why);
        if (document.isEmpty() || !m_ctx.project->loadDocument(document, absolute, &why)) {
            restoreLock();
            if (error)
                *error = why.isEmpty()
                    ? tr("%1 has no readable project document.").arg(native(absolute))
                    : why;
            return false;
        }
    }
    m_package.reset();
    if (!held.lockWasCurrent)
        m_lock.reset();
    m_package = std::move(held.package);
    if (writable)
        m_lock = std::move(held.lock);
    m_readOnly = !writable;
    updatePackageActions();
    emit storageChanged();
    if (!writable) {
        notify(dialogParent, tr("Open Project"),
            tr("“%1” is opened read-only because %2. Changes can be saved under another name "
               "(Save Project As).")
                .arg(QFileInfo(absolute).fileName(), held.readOnlyReason));
    }
    return true;
}

bool ProjectController::attachContainer(const QString& path, QString* error)
{
    Held held;
    if (!openHeld(path, m_lock, &held, error)) {
        releaseContainer();
        m_readOnly = true; // the project is open, but its file cannot be saved in place
        updatePackageActions();
        return false;
    }
    const bool writable = held.readOnlyReason.isEmpty();
    m_package.reset();
    if (!held.lockWasCurrent)
        m_lock.reset();
    m_package = std::move(held.package);
    if (writable)
        m_lock = std::move(held.lock);
    m_readOnly = !writable;
    updatePackageActions();
    emit storageChanged();
    return true;
}

bool ProjectController::saveContainer(QString* error)
{
    const QString path = m_package->path();
    if (!m_package->saveDocument(m_ctx.project->documentJson(path), error))
        return false;
    pack::invalidateIndexCache(path);
    m_ctx.project->markSaved(path);
    // Media nothing refers to any more (deleted from the Media Pool) does not stay in the file:
    // the file is rewritten without it (issue 73). A failure here keeps the saved file as it is.
    // A font that was tried and changed again is no reason to: it stays until then or Compact.
    const QStringList unused = m_package->unusedMedia();
    const QStringList restricted = m_package->restrictedFonts();
    if (std::any_of(unused.cbegin(), unused.cend(),
            [](const QString& entry) { return !pack::fontfiles::isFontFile(entry); }))
        dropUnusedMedia();
    QStringList untold;
    for (const QString& family : restricted) {
        if (!m_toldFonts.contains(family))
            untold.append(family);
    }
    if (!untold.isEmpty()) {
        m_toldFonts += untold;
        notify(m_window, tr("Save Project"),
            tr("The licence of these fonts does not allow storing them in the project file. Install "
               "them on every computer that opens it:")
                + QLatin1Char('\n') + shortList(untold));
    }
    return true;
}

void ProjectController::dropUnusedMedia()
{
    const QString path = m_package->path();
    // Every reader of the file lets go before it is replaced (Windows cannot rename over an
    // open file); decoders open the new file afterwards.
    if (m_ctx.playback)
        m_ctx.playback->stop();
    QStringList embedded;
    const QString prefix = path + QLatin1Char('/');
    for (const MediaItem& m : m_ctx.project->mediaPool()->state().items) {
        if (m.path.startsWith(prefix))
            embedded.append(m.path);
    }
    media::MediaCache& cache = media::MediaCache::instance();
    for (const QString& p : std::as_const(embedded))
        cache.invalidate(p);
    cache.clearMemoryCache();
    m_package.reset(); // the lock stays: nobody else writes meanwhile
    pack::CompactResult result;
    runWithProgress(m_window, tr("Save Project"),
        tr("Removing unused media from %1…").arg(QFileInfo(path).fileName()),
        [&](const TaskProgress&) { result = pack::compactProject(path); });
    pack::invalidateIndexCache(path);
    QString error;
    m_package = pack::ProjectPackage::open(path, true, &error);
    if (!m_package) {
        releaseContainer();
        m_readOnly = true;
        updatePackageActions();
        QMessageBox::critical(m_window, tr("Save Project"),
            tr("The project file could not be opened again: %1").arg(error));
        return;
    }
    for (const QString& p : std::as_const(embedded))
        cache.invalidate(p);
    m_ctx.project->mediaPool()->recheckOffline();
}

void ProjectController::releasePackage()
{
    m_package.reset();
}

bool ProjectController::reopenPackage(QString* error)
{
    if (!isSingleFile())
        return false;
    const QString path = QFileInfo(m_ctx.project->filePath()).absoluteFilePath();
    pack::invalidateIndexCache(path);
    m_package = pack::ProjectPackage::open(path, m_lock && !m_readOnly, error);
    if (!m_package) {
        m_lock.reset();
        m_readOnly = true;
        updatePackageActions();
        emit storageChanged();
        return false;
    }
    return true;
}

void ProjectController::releaseContainer()
{
    const bool had = m_package || m_lock || m_readOnly;
    m_package.reset();
    m_lock.reset();
    m_readOnly = false;
    if (!had)
        return;
    updatePackageActions();
    emit storageChanged();
}

void ProjectController::updatePackageActions()
{
    ActionRegistry* actions = m_ctx.actions;
    if (!actions)
        return;
    const bool single = isSingleFile();
    const bool held = single && m_package;
    if (QAction* a = actions->action(QStringLiteral("file.pack_project")))
        a->setEnabled(!single);
    if (QAction* a = actions->action(QStringLiteral("file.unpack_project")))
        a->setEnabled(held);
    if (QAction* a = actions->action(QStringLiteral("file.compact_project")))
        a->setEnabled(held && !m_readOnly);
    if (QAction* a = actions->action(QStringLiteral("file.verify_project")))
        a->setEnabled(single && QFileInfo(m_ctx.project->filePath()).isFile());
}

void ProjectController::notify(QWidget* parent, const QString& title, const QString& text)
{
    // Not blocking: opening a project goes on (start-up, Project Manager, tests).
    auto* box = new QMessageBox(
        QMessageBox::Information, title, text, QMessageBox::Ok, parent ? parent : m_window);
    box->setObjectName(QStringLiteral("ProjectNotice"));
    box->setAttribute(Qt::WA_DeleteOnClose);
    box->setWindowModality(Qt::NonModal);
    box->show();
}

// ---- MediaStore: imports into a single-file project ----

bool ProjectController::storesMedia() const
{
    return isSingleFile();
}

QString ProjectController::containerPath() const
{
    if (m_package)
        return m_package->path();
    return isSingleFile() ? QFileInfo(m_ctx.project->filePath()).absoluteFilePath() : QString();
}

bool ProjectController::storeMedia(QStringList& paths, QWidget* parent)
{
    if (!storesMedia())
        return true;
    QWidget* dialogParent = parent ? parent : m_window;
    if (!m_package || m_readOnly) {
        QMessageBox::warning(dialogParent, tr("Import Media"),
            tr("“%1” is open read-only: media cannot be copied into it. Save it under another "
               "name first (Save Project As).")
                .arg(QFileInfo(m_ctx.project->filePath()).fileName()));
        return false;
    }
    const QString container = m_package->path();
    QStringList sources;
    QVector<qsizetype> positions;
    for (qsizetype i = 0; i < paths.size(); ++i) {
        const QString& p = paths[i];
        QString owner;
        QString entry;
        if (pack::splitEmbeddedPath(p, &owner, &entry)
            && QFileInfo(owner).absoluteFilePath() == container)
            continue; // already inside this project
        // Folders cannot be stored: they stay linked. Image sequences go in frame by frame.
        if (!pack::mayBeEmbeddedPath(p) && !QFileInfo(p).isFile()
            && pack::sequenceFiles(p).isEmpty())
            continue;
        sources.append(pack::mayBeEmbeddedPath(p) ? p : QFileInfo(p).absoluteFilePath());
        positions.append(i);
    }
    if (sources.isEmpty())
        return true;

    pack::ProjectPackage* package = m_package.get();
    QVector<pack::ProjectPackage::Added> added;
    pack::Status status = pack::Status::Failed;
    QString error;
    runWithProgress(dialogParent, tr("Import Media"),
        plural(sources.size(), tr("Copying %n file into the project…"),
            tr("Copying %n files into the project…")),
        [&](const TaskProgress& progress) {
            status = package->addMedia(sources, &added, progress, &error);
        });
    pack::invalidateIndexCache(container);
    if (status == pack::Status::Cancelled)
        return false;
    if (status != pack::Status::Ok) {
        QMessageBox::critical(dialogParent, tr("Import Media"),
            tr("The media could not be copied into the project: %1").arg(error));
        return false;
    }
    QHash<QString, QString> stored;
    QStringList duplicates;
    for (const pack::ProjectPackage::Added& a : std::as_const(added)) {
        stored.insert(a.source, a.path);
        if (a.duplicate)
            duplicates.append(QFileInfo(a.source).fileName());
    }
    for (qsizetype k = 0; k < sources.size(); ++k) {
        const QString path = stored.value(sources[k]);
        if (!path.isEmpty())
            paths[positions[k]] = path;
    }
    if (!duplicates.isEmpty()) {
        notify(dialogParent, tr("Import Media"),
            plural(duplicates.size(),
                tr("%n file was already stored in this project and was not copied again:"),
                tr("%n files were already stored in this project and were not copied again:"))
                + QLatin1Char('\n') + shortList(duplicates));
    }
    // The file changed (newer than the last autosave): autosave the import soon, so crash
    // recovery does not take the autosave for an obsolete one.
    QTimer::singleShot(0, this, [this] {
        if (m_autosave)
            m_autosave->autosaveNow();
    });
    return true;
}

// ---- Save As between the kinds ----

bool ProjectController::saveAsSingleFile(const QString& target)
{
    const QString absolute = QFileInfo(target).absoluteFilePath();
    if (ProjectLock::isLocked(absolute)) {
        QMessageBox::warning(m_window, tr("Save Project As"),
            tr("%1 is open in another window or program.").arg(native(absolute)));
        return false;
    }
    // The current state as a linked document next to the target, then Pack it.
    const QFileInfo info(absolute);
    const QString temp = info.absolutePath() + QStringLiteral("/.") + info.completeBaseName()
        + QStringLiteral(".pack-%1.").arg(QCoreApplication::applicationPid())
        + QLatin1String(appinfo::projectExtension);
    QString error;
    if (!m_ctx.project->saveCopy(temp, &error)) {
        QMessageBox::critical(m_window, tr("Save Project As"), error);
        return false;
    }
    pack::PackResult result;
    runWithProgress(m_window, tr("Save Project As"),
        tr("Copying the project and its media into %1…").arg(info.fileName()),
        [&](const TaskProgress& progress) {
            result = pack::packProject(temp, absolute, progress);
        });
    QFile::remove(temp);
    if (result.status == pack::Status::Cancelled)
        return false;
    if (result.status != pack::Status::Ok) {
        QMessageBox::critical(m_window, tr("Save Project As"),
            tr("The project could not be packed: %1").arg(result.error));
        return false;
    }
    if (!openContainer(absolute, &error, m_window)) {
        QMessageBox::critical(m_window, tr("Save Project As"), error);
        return false;
    }
    if (!result.skipped.isEmpty()) {
        notify(m_window, tr("Save Project As"),
            plural(result.skipped.size(),
                tr("%n media file stays linked (not stored in the project file):"),
                tr("%n media files stay linked (not stored in the project file):"))
                + QLatin1Char('\n') + shortList(result.skipped));
    }
    return true;
}

bool ProjectController::saveAsLinked(const QString& kkprojTarget)
{
    if (!m_package) {
        QMessageBox::warning(m_window, tr("Save Project As"),
            tr("The project file is not available; save the project as a single file instead."));
        return false;
    }
    const QString target = QFileInfo(kkprojTarget).absoluteFilePath();
    const QString folder = QFileInfo(target).absolutePath();
    const QString container = m_package->path();
    // Unpack writes its own copy of the stored document as <folder>/<name>.kkproj and never
    // overwrites anything: a file the user chose to replace is moved aside, put back on failure.
    const QString unpackedProject
        = QDir(folder).absoluteFilePath(QFileInfo(container).completeBaseName() + QLatin1Char('.')
            + QLatin1String(appinfo::projectExtension));
    QString aside;
    if (QFileInfo::exists(unpackedProject)) {
        if (unpackedProject != target) {
            QMessageBox::warning(m_window, tr("Save Project As"),
                tr("%1 already exists. Choose another folder.").arg(native(unpackedProject)));
            return false;
        }
        aside = target + QStringLiteral(".replaced-%1").arg(QCoreApplication::applicationPid());
        if (!QFile::rename(target, aside)) {
            QMessageBox::critical(
                m_window, tr("Save Project As"), tr("Cannot replace %1.").arg(native(target)));
            return false;
        }
    }
    pack::UnpackResult result;
    runWithProgress(m_window, tr("Unpack Project"),
        tr("Writing the media of %1 into %2…").arg(QFileInfo(container).fileName(), native(folder)),
        [&](const TaskProgress& progress) {
            result = pack::unpackProject(container, folder, progress);
        });
    const auto restore = [&] {
        if (!aside.isEmpty())
            QFile::rename(aside, target);
    };
    if (result.status == pack::Status::Cancelled) {
        restore();
        return false;
    }
    if (result.status != pack::Status::Ok) {
        restore();
        QMessageBox::critical(m_window, tr("Unpack Project"),
            tr("The project could not be unpacked: %1").arg(result.error));
        return false;
    }
    // The open state (perhaps unsaved), its media pointing at the files just written.
    QString error;
    const QByteArray json = relinkToFolder(m_ctx.project->documentJson(target), container, folder);
    if (!writeFile(target, json, &error)) {
        restore();
        QMessageBox::critical(m_window, tr("Unpack Project"), error);
        return false;
    }
    if (result.projectFile != target)
        QFile::remove(result.projectFile);
    if (!aside.isEmpty())
        QFile::remove(aside);
    if (!m_ctx.project->load(target, &error)) {
        QMessageBox::critical(m_window, tr("Unpack Project"), error);
        return false;
    }
    releaseContainer();
    return true;
}

bool ProjectController::convertStorage(bool single)
{
    const QString current = m_ctx.project->filePath();
    if (current.isEmpty() || single == isSingleFile())
        return false;
    const QFileInfo info(current);
    const QString suffix
        = single ? QLatin1String(pack::kContainerSuffix) : QLatin1String(appinfo::projectExtension);
    const QString target = info.absolutePath() + QLatin1Char('/') + info.completeBaseName()
        + QLatin1Char('.') + suffix;
    if (QFileInfo::exists(target)) {
        QMessageBox::warning(m_window, tr("Save Project"),
            tr("%1 already exists. Move or rename it, then save again to change how the project "
               "is stored.")
                .arg(native(target)));
        return false;
    }
    const bool ok = single ? saveAsSingleFile(target) : saveAsLinked(target);
    if (!ok)
        return false; // the request stays: the next save tries again
    m_ctx.project->setStorageRequest(Project::StorageRequest::None);
    addRecentProject(target);
    notify(m_window, tr("Save Project"),
        single ? tr("The project is now a single file: %1\nThe previous project file %2 was left "
                    "in place.")
                     .arg(native(target), native(current))
               : tr("The project now links its media: %1\nThe previous project file %2 was left "
                    "in place.")
                     .arg(native(target), native(current)));
    return true;
}

// ---- File menu: Pack, Unpack, Compact, Verify ----

void ProjectController::packProject()
{
    if (isSingleFile())
        return;
    // Pack reads a saved linked project: save first (a new project asks where).
    if (m_ctx.project->filePath().isEmpty() || m_ctx.project->isDirty()) {
        if (!save())
            return;
        if (isSingleFile())
            return; // Save As already made it a single-file project
    }
    const QString source = m_ctx.project->filePath();
    QString target = platform::getSaveFileName(m_window, tr("Pack Project"), singleFileFilter(),
        QLatin1String(kLastProjectDirKey),
        QFileInfo(source).completeBaseName() + QLatin1Char('.')
            + QLatin1String(pack::kContainerSuffix));
    if (target.isEmpty())
        return;
    if (!pack::isContainerFile(target))
        target += QLatin1Char('.') + QLatin1String(pack::kContainerSuffix);
    target = QFileInfo(target).absoluteFilePath();
    if (ProjectLock::isLocked(target)) {
        QMessageBox::warning(m_window, tr("Pack Project"),
            tr("%1 is open in another window or program.").arg(native(target)));
        return;
    }
    const std::unique_ptr<QDialog> dialog = packDialog(m_window);
    if (dialog->exec() != QDialog::Accepted)
        return;
    auto* selection = dialog->findChild<MediaSelectionWidget*>();
    const pack::SelectionOptions choices = selection->options();
    pack::PackResult result;
    runWithProgress(m_window, tr("Pack Project"),
        tr("Copying the project and its media into %1…").arg(QFileInfo(target).fileName()),
        [&](const TaskProgress& progress) {
            result = pack::packProject(source, target, progress, choices);
        });
    if (result.status == pack::Status::Cancelled)
        return;
    if (result.status != pack::Status::Ok) {
        QMessageBox::critical(m_window, tr("Pack Project"),
            tr("The project could not be packed: %1").arg(result.error));
        return;
    }
    QMessageBox box(QMessageBox::Information, tr("Pack Project"),
        plural(result.embedded, tr("%n media file was copied into %1 (%2)."),
            tr("%n media files were copied into %1 (%2)."))
            .arg(native(target), sizeText(QFileInfo(target).size())),
        QMessageBox::NoButton, m_window);
    if (!result.skipped.isEmpty()) {
        box.setInformativeText(plural(result.skipped.size(),
                                   tr("%n media file stays linked (not stored in the file):"),
                                   tr("%n media files stay linked (not stored in the file):"))
            + QLatin1Char('\n') + shortList(result.skipped));
        box.setDetailedText(result.skipped.join(QLatin1Char('\n')));
    }
    const QString report
        = selectionReport(result.removedMedia, result.trimmedMedia, result.notes).trimmed();
    if (!report.isEmpty()) {
        box.setInformativeText(box.informativeText().isEmpty()
                ? report
                : box.informativeText() + QLatin1String("\n\n") + report);
    }
    QPushButton* open = box.addButton(tr("&Open Packed Project"), QMessageBox::AcceptRole);
    box.addButton(tr("&Close"), QMessageBox::RejectRole);
    box.setDefaultButton(open);
    box.exec();
    if (box.clickedButton() == open && openFile(target, true)) {
        // openFile() remembered it as a recent project
    } else {
        addRecentProject(target);
        m_ctx.actions->action(QStringLiteral("file.pack_project"))->setEnabled(!isSingleFile());
    }
}

void ProjectController::unpackProject()
{
    if (!isSingleFile() || !m_package)
        return;
    const QString folder = platform::getExistingDirectory(m_window,
        tr("Unpack Project: Choose the Folder for the Media"), QLatin1String(kLastProjectDirKey));
    if (folder.isEmpty())
        return;
    const QString target
        = QDir(folder).absoluteFilePath(QFileInfo(m_package->path()).completeBaseName()
            + QLatin1Char('.') + QLatin1String(appinfo::projectExtension));
    if (QFileInfo::exists(target)) {
        QMessageBox::warning(m_window, tr("Unpack Project"),
            tr("%1 already exists. Choose another folder.").arg(native(target)));
        return;
    }
    const int media = int(m_package->media().size());
    if (!saveAsLinked(target))
        return;
    addRecentProject(target);
    notify(m_window, tr("Unpack Project"),
        plural(media,
            tr("%n media file was written to %1. The project is now the linked project %2."),
            tr("%n media files were written to %1. The project is now the linked project %2."))
            .arg(native(QDir(folder).absoluteFilePath(QLatin1String("media"))), native(target)));
}

void ProjectController::compactProject()
{
    if (!m_package || m_readOnly)
        return;
    // Compact keeps what the saved document uses: unsaved imports must be saved first.
    QString error;
    if (m_ctx.project->isDirty() && !saveContainer(&error)) {
        QMessageBox::critical(m_window, tr("Compact Project"), error);
        return;
    }
    const QString path = m_package->path();
    const qint64 before = QFileInfo(path).size();
    const qint64 estimate = m_package->compactedSizeEstimate();
    QStringList unused;
    for (const QString& entry : m_package->unusedMedia())
        unused.append(entry.section(QLatin1Char('/'), -1));
    QMessageBox ask(QMessageBox::Question, tr("Compact Project"),
        tr("Compacting rewrites “%1” without the media no clip of the media pool uses and "
           "without the older saved versions.\n\nCurrent size: %2\nEstimated size after "
           "compacting: %3")
            .arg(QFileInfo(path).fileName(), sizeText(before), sizeText(estimate)),
        QMessageBox::NoButton, m_window);
    ask.setObjectName(QStringLiteral("CompactQuestion"));
    if (unused.isEmpty()) {
        ask.setInformativeText(tr("No unused media."));
    } else {
        ask.setInformativeText(plural(unused.size(), tr("%n unused media file will be removed:"),
                                   tr("%n unused media files will be removed:"))
            + QLatin1Char('\n') + shortList(unused));
        ask.setDetailedText(unused.join(QLatin1Char('\n')));
    }
    QPushButton* compact = ask.addButton(tr("&Compact"), QMessageBox::AcceptRole);
    ask.addButton(QMessageBox::Cancel);
    ask.setDefaultButton(compact);
    ask.exec();
    if (ask.clickedButton() != compact)
        return;

    // Every reader of the file lets go before it is replaced (Windows cannot rename over an
    // open file); decoders open the new file afterwards.
    if (m_ctx.playback)
        m_ctx.playback->stop();
    QStringList embedded;
    const QString prefix = path + QLatin1Char('/');
    for (const MediaItem& m : m_ctx.project->mediaPool()->state().items) {
        if (m.path.startsWith(prefix))
            embedded.append(m.path);
    }
    media::MediaCache& cache = media::MediaCache::instance();
    for (const QString& p : std::as_const(embedded))
        cache.invalidate(p);
    cache.clearMemoryCache(); // idle preview decoders
    m_package.reset(); // the lock stays: nobody else writes meanwhile

    pack::CompactResult result;
    runWithProgress(m_window, tr("Compact Project"),
        tr("Compacting %1…").arg(QFileInfo(path).fileName()),
        [&](const TaskProgress& progress) { result = pack::compactProject(path, progress); });
    pack::invalidateIndexCache(path);
    m_package = pack::ProjectPackage::open(path, true, &error);
    if (!m_package) {
        releaseContainer();
        m_readOnly = true;
        updatePackageActions();
        QMessageBox::critical(m_window, tr("Compact Project"),
            tr("The project file could not be opened again: %1").arg(error));
        return;
    }
    for (const QString& p : std::as_const(embedded))
        cache.invalidate(p);
    m_ctx.project->mediaPool()->recheckOffline();
    if (result.status == pack::Status::Cancelled)
        return;
    if (result.status != pack::Status::Ok) {
        QMessageBox::critical(m_window, tr("Compact Project"),
            tr("The project could not be compacted: %1").arg(result.error));
        return;
    }
    notify(m_window, tr("Compact Project"),
        tr("“%1” was compacted from %2 to %3.")
                .arg(QFileInfo(path).fileName(), sizeText(result.sizeBefore),
                    sizeText(result.sizeAfter))
            + (result.removedMedia.isEmpty() ? QString()
                                             : QLatin1Char(' ')
                        + plural(result.removedMedia.size(), tr("%n unused media file removed."),
                            tr("%n unused media files removed."))));
}

void ProjectController::verifyProject()
{
    if (!isSingleFile())
        return;
    const QString path = containerPath();
    pack::VerifyResult result;
    const bool finished = runWithProgress(m_window, tr("Verify Project File"),
        tr("Checking %1…").arg(QFileInfo(path).fileName()), [&](const TaskProgress& progress) {
            result = pack::verifyContainer(path, true, progress);
        });
    if (!finished)
        return;
    if (result.ok) {
        QString text
            = plural(result.entries, tr("No problems found in “%1”: %n entry, %2 checked."),
                tr("No problems found in “%1”: %n entries, %2 checked."))
                  .arg(QFileInfo(path).fileName(), sizeText(result.checkedBytes));
        if (!result.notes.isEmpty())
            text += QLatin1Char('\n') + shortList(result.notes);
        notify(m_window, tr("Verify Project File"), text);
        return;
    }
    QMessageBox box(QMessageBox::Warning, tr("Verify Project File"),
        plural(result.problems.size(), tr("“%1” has %n problem."), tr("“%1” has %n problems."))
            .arg(QFileInfo(path).fileName()),
        QMessageBox::NoButton, m_window);
    box.setObjectName(QStringLiteral("VerifyProblems"));
    box.setInformativeText(shortList(result.problems));
    box.setDetailedText((result.problems + result.notes).join(QLatin1Char('\n')));
    QPushButton* repair = nullptr;
    if (m_package && !m_readOnly) {
        repair = box.addButton(tr("&Repair"), QMessageBox::AcceptRole);
        repair->setToolTip(tr("Cuts off what an interrupted save left behind and writes a "
                              "fresh index; the last complete save is kept."));
    }
    box.addButton(QMessageBox::Close);
    box.exec();
    if (!repair || box.clickedButton() != repair)
        return;
    m_package.reset(); // the container is written by repairContainer() alone
    QString error;
    const bool repaired = pack::repairContainer(path, &error);
    pack::invalidateIndexCache(path);
    QString reopenError;
    m_package = pack::ProjectPackage::open(path, true, &reopenError);
    if (!m_package) {
        releaseContainer();
        m_readOnly = true;
        updatePackageActions();
        error = reopenError;
    }
    const pack::VerifyResult again = pack::verifyContainer(path, false);
    if (!repaired || !again.ok) {
        QMessageBox::critical(m_window, tr("Repair Project File"),
            tr("“%1” could not be repaired: %2")
                .arg(QFileInfo(path).fileName(),
                    error.isEmpty() ? again.problems.join(QLatin1Char('\n')) : error));
        return;
    }
    notify(m_window, tr("Repair Project File"),
        tr("“%1” was repaired. Verify it again to check every byte.")
            .arg(QFileInfo(path).fileName()));
}

// ---- File menu: Merge Project Changes ----

void ProjectController::mergeChanges()
{
    // Paths are compared relative to the project's folder (an unsaved project: the current one).
    const QString path = m_ctx.project->filePath().isEmpty()
        ? QDir::current().absoluteFilePath(QStringLiteral("untitled"))
        : m_ctx.project->filePath();
    MergeProjectDialog dialog(m_ctx.project->documentJson(path), path, m_window);
    if (dialog.exec() != QDialog::Accepted)
        return;
    QString error;
    if (!m_ctx.project->applyDocumentAsEdit(
            dialog.result().document, tr("Merge Project Changes"), &error))
        QMessageBox::warning(m_window, tr("Merge Project Changes"), error);
}

// ---- File menu: Export / Restore Project Archive ----

namespace {

QString archiveFilter()
{
    return QObject::tr("Project archive (*.%1)").arg(QLatin1String(pack::kArchiveSuffix));
}

} // namespace

QStringList ProjectController::renderCacheFiles() const
{
    QStringList files;
    const RenderCacheManager* cache = m_ctx.media ? m_ctx.media->renderCache() : nullptr;
    if (!cache)
        return files;
    for (const CacheChunk& chunk : cache->chunks()) {
        const QString file = QDir(cache->folder())
                                 .absoluteFilePath(QString::fromLatin1(chunk.key) + QStringLiteral(".mov"));
        if (QFileInfo(file).isFile() && !files.contains(file))
            files.append(file);
    }
    return files;
}

pack::ArchiveResult ProjectController::exportArchiveTo(
    const QString& folder, pack::ArchiveOptions options,
    const std::function<bool(qint64, qint64)>& progress)
{
    const QString file = m_ctx.project->filePath();
    const QString baseDir = file.isEmpty() ? QDir::currentPath() : QFileInfo(file).absolutePath();
    const QString name = m_ctx.project->settings().name;
    return pack::exportArchive(m_ctx.project->documentJson(file.isEmpty() ? baseDir + QStringLiteral("/untitled") : file),
        baseDir, name, folder, options, progress);
}

std::unique_ptr<QDialog> ProjectController::packDialog(QWidget* parent)
{
    auto dialog = std::make_unique<QDialog>(parent);
    dialog->setWindowTitle(tr("Pack Project"));
    auto* layout = new QVBoxLayout(dialog.get());
    layout->addWidget(new MediaSelectionWidget(QStringLiteral("pack"), dialog.get()));
    auto* buttons
        = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, dialog.get());
    connect(buttons, &QDialogButtonBox::accepted, dialog.get(), &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, dialog.get(), &QDialog::reject);
    layout->addWidget(buttons);
    return dialog;
}

std::unique_ptr<QDialog> ProjectController::archiveDialog(QWidget* parent)
{
    auto dialog = std::make_unique<QDialog>(parent);
    dialog->setWindowTitle(tr("Export Project Archive"));
    auto* layout = new QVBoxLayout(dialog.get());
    auto* proxies = new QCheckBox(tr("Include Proxy Media"), dialog.get());
    auto* optimized = new QCheckBox(tr("Include Optimized Media"), dialog.get());
    auto* cache = new QCheckBox(tr("Include Render Cache"), dialog.get());
    proxies->setObjectName(QStringLiteral("archiveProxies"));
    optimized->setObjectName(QStringLiteral("archiveOptimized"));
    cache->setObjectName(QStringLiteral("archiveRenderCache"));
    layout->addWidget(new MediaSelectionWidget(QStringLiteral("archive"), dialog.get()));
    layout->addWidget(proxies);
    layout->addWidget(optimized);
    layout->addWidget(cache);
    auto* buttons
        = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, dialog.get());
    connect(buttons, &QDialogButtonBox::accepted, dialog.get(), &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, dialog.get(), &QDialog::reject);
    layout->addWidget(buttons);
    return dialog;
}

void ProjectController::exportArchive()
{
    const std::unique_ptr<QDialog> dialog = archiveDialog(m_window);
    if (dialog->exec() != QDialog::Accepted)
        return;
    auto* selection = dialog->findChild<MediaSelectionWidget*>();
    auto* proxies = dialog->findChild<QCheckBox*>(QStringLiteral("archiveProxies"));
    auto* optimized = dialog->findChild<QCheckBox*>(QStringLiteral("archiveOptimized"));
    auto* cache = dialog->findChild<QCheckBox*>(QStringLiteral("archiveRenderCache"));
    QString target = platform::getSaveFileName(m_window, tr("Export Project Archive"),
        archiveFilter(), QLatin1String(kLastProjectDirKey),
        m_ctx.project->settings().name + QLatin1Char('.') + QLatin1String(pack::kArchiveSuffix));
    if (target.isEmpty())
        return;
    if (QFileInfo(target).suffix().compare(QLatin1String(pack::kArchiveSuffix), Qt::CaseInsensitive) != 0)
        target += QLatin1Char('.') + QLatin1String(pack::kArchiveSuffix);
    pack::ArchiveOptions options;
    options.selection = selection->options();
    options.proxyMedia = proxies->isChecked();
    options.optimizedMedia = optimized->isChecked();
    if (cache->isChecked())
        options.renderCacheFiles = renderCacheFiles();
    pack::ArchiveResult result;
    runWithProgress(m_window, tr("Export Project Archive"),
        tr("Copying the project and its media into %1…").arg(QFileInfo(target).fileName()),
        [&](const TaskProgress& progress) { result = exportArchiveTo(target, options, progress); });
    if (result.status == pack::Status::Cancelled)
        return;
    if (result.status != pack::Status::Ok) {
        QMessageBox::critical(m_window, tr("Export Project Archive"),
            tr("The project archive could not be written: %1").arg(result.error));
        return;
    }
    QString text = plural(result.mediaFiles,
                       tr("%n media file was copied into %1 (%2)."),
                       tr("%n media files were copied into %1 (%2)."))
                       .arg(native(target), sizeText(result.bytesCopied));
    if (!result.skipped.isEmpty()) {
        text += QLatin1String("\n\n")
            + plural(result.skipped.size(), tr("%n file stays linked (not stored in the archive):"),
                tr("%n files stay linked (not stored in the archive):"))
            + QLatin1Char('\n') + shortList(result.skipped);
    }
    text += selectionReport(result.removedMedia, result.trimmedMedia, result.notes);
    notify(m_window, tr("Export Project Archive"), text);
}

QStringList ProjectController::otherProjectFiles() const
{
    QStringList files = recentProjects();
    QDirIterator it(prefs::projectLibraryDirectory(),
        {QStringLiteral("*.kkproj"), QLatin1Char('*') + QLatin1String(pack::kContainerSuffix)},
        QDir::Files, QDirIterator::Subdirectories);
    while (it.hasNext())
        files.append(it.next());
    const QString current = QFileInfo(m_ctx.project->filePath()).canonicalFilePath();
    QStringList out;
    for (const QString& file : std::as_const(files)) {
        const QString path = QFileInfo(file).canonicalFilePath();
        if (!path.isEmpty() && path != current && !out.contains(path))
            out.append(path);
    }
    return out;
}

void ProjectController::manageMedia()
{
    const QString file = m_ctx.project->filePath();
    const QString baseDir = file.isEmpty() ? QDir::currentPath() : QFileInfo(file).absolutePath();
    const QByteArray json = m_ctx.project->documentJson(
        file.isEmpty() ? baseDir + QStringLiteral("/untitled") : file);
    const QAction* selected = m_ctx.actions->action(QStringLiteral("mediapool.generate_proxy"));
    MediaTransferDialog dialog(
        json, baseDir, selected ? selected->data().toStringList() : QStringList(), m_window);
    if (dialog.exec() != QDialog::Accepted)
        return;
    transfer::Options options = dialog.options();
    if (options.action == transfer::Action::Move) {
        QStringList files;
        for (const transfer::PlannedItem& item : transfer::plan(json, baseDir, options).items) {
            for (const QString& f : item.files)
                files.append(native(f));
        }
        QMessageBox box(QMessageBox::Warning, tr("Media Management"),
            plural(files.size(),
                tr("%n file is moved into %1. It is removed from its old place after the copy "
                   "has been verified."),
                tr("%n files are moved into %1. They are removed from their old places after "
                   "every copy has been verified."))
                .arg(native(options.folder)),
            QMessageBox::Cancel, m_window);
        box.setInformativeText(
            tr("Files that a recent project or one in the project library uses too are kept. "
               "Other projects will not find the moved files any more. The undo history is "
               "cleared.")
            + QLatin1String("\n\n") + shortList(files));
        box.setDetailedText(files.join(QLatin1Char('\n')));
        QPushButton* move = box.addButton(tr("&Move"), QMessageBox::AcceptRole);
        box.setDefaultButton(QMessageBox::Cancel);
        box.exec();
        if (box.clickedButton() != move)
            return;
    }
    if (m_ctx.playback)
        m_ctx.playback->stop();
    // On the GUI thread (QOffscreenSurface); the transcode itself runs on the worker.
    std::unique_ptr<Compositor> compositor;
    if (options.action == transfer::Action::Transcode) {
        compositor = std::make_unique<Compositor>(Compositor::Options {.background = true});
        options.compositor = compositor.get();
    }
    if (options.action == transfer::Action::Move)
        options.otherProjects = otherProjectFiles();
    transfer::Result result;
    runWithProgress(m_window, tr("Media Management"),
        tr("Writing the media into %1…").arg(native(options.folder)),
        [&](const TaskProgress& progress) {
            result = transfer::run(json, baseDir, options, progress);
        });
    if (result.status == pack::Status::Cancelled)
        return;
    if (result.status != pack::Status::Ok) {
        QMessageBox::critical(m_window, tr("Media Management"),
            tr("The media could not be written: %1").arg(result.error));
        return;
    }
    if (!result.json.isEmpty()) {
        media::MediaCache::instance().clearMemoryCache();
        const bool move = options.action == transfer::Action::Move;
        QString error;
        // A move removes files the old paths name, so it cannot be an undo step.
        const bool applied = move
            ? m_ctx.project->applyDocument(result.json, &error)
            : m_ctx.project->applyDocumentAsEdit(result.json, tr("Media Management"), &error);
        if (!applied) {
            QMessageBox::critical(m_window, tr("Media Management"),
                tr("The project could not be relinked: %1").arg(error));
            return;
        }
        // The originals go only once a saved project points at the new places.
        if (move && !result.originals.isEmpty()) {
            if (save())
                transfer::removeOriginals(result);
            else
                result.notes.prepend(
                    tr("The project was not saved, so the original files were kept."));
        }
    }
    QString text = plural(result.written.size(), tr("%n file was written to %1."),
        tr("%n files were written to %1."))
                       .arg(native(options.folder));
    text += QLatin1String("\n\n")
        + tr("Before: %1. After: %2.").arg(sizeText(result.bytes), sizeText(result.bytesAfter));
    if (!result.notes.isEmpty())
        text += QLatin1String("\n\n") + shortList(result.notes);
    notify(m_window, tr("Media Management"), text);
}

void ProjectController::restoreArchive()
{
    const QString archive = platform::getExistingDirectory(m_window,
        tr("Restore Project Archive: Choose the Archive Folder"), QLatin1String(kLastProjectDirKey));
    if (archive.isEmpty())
        return;
    if (!pack::isArchiveFolder(archive)) {
        QMessageBox::warning(m_window, tr("Restore Project Archive"),
            tr("%1 is not a project archive.").arg(native(archive)));
        return;
    }
    const QString parent = platform::getExistingDirectory(m_window,
        tr("Restore Project Archive: Choose the Folder to Restore Into"),
        QLatin1String(kLastProjectDirKey));
    if (parent.isEmpty())
        return;
    const QString target
        = QDir(parent).absoluteFilePath(QFileInfo(archive).completeBaseName());
    pack::RestoreResult result;
    runWithProgress(m_window, tr("Restore Project Archive"),
        tr("Copying the archive into %1…").arg(native(target)),
        [&](const TaskProgress& progress) {
            result = pack::restoreArchive(archive, target, prefs::renderCacheDirectory(), progress);
        });
    if (result.status == pack::Status::Cancelled)
        return;
    if (result.status != pack::Status::Ok) {
        QMessageBox::critical(m_window, tr("Restore Project Archive"),
            tr("The project archive could not be restored: %1").arg(result.error));
        return;
    }
    openFile(result.projectFile, true);
}

} // namespace kk
