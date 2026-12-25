// SPDX-License-Identifier: GPL-3.0-or-later
// RemoteRender — renders a queue job on another computer the user has set up, with the system's
// ssh / scp and Kinoklip's own command line there. The project is packed (single-file project,
// only used media), put into a new folder of its own on that computer, rendered with
// `kinoklip render --settings`, the result is fetched and the folder is removed again.
//
// No password is stored or asked (ssh runs with BatchMode: keys or an agent), host keys are
// checked by ssh as usual, nothing listens on a port. ssh and scp get argument lists, never a
// local shell; the one command line the remote shell reads is made of quoted arguments, none of
// which comes from project data (file names travel inside the settings file).
#pragma once

#include "export/ExportJob.h"

#include <QList>
#include <QString>
#include <QStringList>

#include <atomic>
#include <memory>

class QLockFile;
class QTemporaryDir;

namespace kk::remote {

/// A computer the user set up.
struct Computer
{
    QString name; ///< shown in the list
    QString host; ///< a host of the ssh config, or user@address
    QString program = QStringLiteral("kinoklip"); ///< Kinoklip there
    /// Folder there for the jobs, below the home folder or absolute (letters, digits, _ . - /).
    QString folder = QStringLiteral("kinoklip-remote");
    /// A folder both computers see (a network share): its path here and there. Both empty:
    /// the files are copied with scp.
    QString sharedHere;
    QString sharedThere;

    [[nodiscard]] bool shared() const { return !sharedHere.isEmpty(); }
    /// Why this computer cannot be used; empty when it can.
    [[nodiscard]] QString problem() const;
};

/// The computers of the settings (none until the user adds one).
[[nodiscard]] QList<Computer> computers();
void setComputers(const QList<Computer>& list);

/// @p text as one word for a POSIX shell.
[[nodiscard]] QString quoted(const QString& text);

/// One render on one computer.
struct Task
{
    Computer computer;
    /// The project as it was when the job was queued: project.kkproj in this folder (on disk,
    /// below workRoot(); it goes away with the task).
    std::shared_ptr<QTemporaryDir> work;
    std::shared_ptr<QLockFile> lock; ///< held while the task lives; declared after work
    QString ssh = QStringLiteral("ssh"); ///< the programs (tests put fakes here)
    QString scp = QStringLiteral("scp");
    qint64 freeBytes = -1; ///< tests: pretend this much is free for packing

    /// The file the queued project document is written to.
    [[nodiscard]] QString projectFile() const;
};

/// Where the jobs of this computer are packed: the cache folder, on disk (a temporary folder is
/// memory on many systems, and a project can be tens of gigabytes).
[[nodiscard]] QString workRoot();

/// A task with an empty work folder (the caller writes projectFile()), or nullptr when no folder
/// can be made. Folders left by a run that crashed are removed first.
[[nodiscard]] std::shared_ptr<Task> makeTask(const Computer& computer);

/// Connects and asks for Kinoklip's version there: "" and the version in @p version, or why not.
[[nodiscard]] QString check(const Task& task, QString* version);

/// Runs the task on the calling thread. @p settings are the job's (the output path is local).
/// @p progress is called with ExportProgress (note = what is happening).
[[nodiscard]] ExportResult render(const Task& task, const ExportSettings& settings,
    const ExportJob::ProgressCallback& progress, const std::atomic<bool>& cancelled);

} // namespace kk::remote
