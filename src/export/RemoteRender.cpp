// SPDX-License-Identifier: GPL-3.0-or-later
#include "export/RemoteRender.h"

#include "pack/MediaSelection.h"
#include "pack/ProjectPackage.h"
#include "platform/ChildProcessEnv.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocale>
#include <QLockFile>
#include <QProcess>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QSettings>
#include <QStandardPaths>
#include <QStorageInfo>
#include <QTemporaryDir>

namespace kk::remote {

namespace {

const char* const kKey = "remoteRender/computers";

QString tr(const char* text)
{
    return QCoreApplication::translate("kk::remote", text);
}

struct Run
{
    int code = -1; ///< exit code; -1 when it did not start, crashed or was stopped
    bool cancelled = false;
    QString out;
    QString error; ///< the last lines of the error output
};

/// Runs a program to its end. @p line gets every finished line of the error output.
Run run(const QString& program, const QStringList& arguments, const std::atomic<bool>* cancelled,
    const std::function<void(const QString&)>& line = {})
{
    Run result;
    QProcess process;
    platform::prepareChildProcess(process);
    process.setStandardInputFile(QProcess::nullDevice());
    process.start(program, arguments);
    if (!process.waitForStarted()) {
        result.error = tr("%1 cannot be started: %2").arg(program, process.errorString());
        return result;
    }
    QByteArray errors;
    QByteArray pending;
    auto drain = [&] {
        result.out += QString::fromUtf8(process.readAllStandardOutput());
        pending += process.readAllStandardError();
        for (qsizetype end = pending.indexOf('\n'); end >= 0; end = pending.indexOf('\n')) {
            const QByteArray text = pending.left(end);
            pending.remove(0, end + 1);
            if (line)
                line(QString::fromUtf8(text));
            errors = (errors + text + '\n').right(2000);
        }
    };
    while (!process.waitForFinished(50) && process.state() != QProcess::NotRunning) {
        drain();
        if (cancelled && cancelled->load()) {
            process.kill();
            process.waitForFinished(3000);
            result.cancelled = true;
            return result;
        }
    }
    drain();
    errors += pending;
    result.error = QString::fromUtf8(errors).trimmed();
    if (process.exitStatus() == QProcess::NormalExit)
        result.code = process.exitCode();
    return result;
}

/// Options of every ssh and scp call: never ask for anything (no password is ever stored or
/// typed), and do not wait for ever on a computer that is off.
QStringList options()
{
    return {QStringLiteral("-o"), QStringLiteral("BatchMode=yes"), QStringLiteral("-o"),
        QStringLiteral("ConnectTimeout=15"), QStringLiteral("-o"),
        QStringLiteral("ServerAliveInterval=15")};
}

/// Runs @p words on the computer, each one quoted; @p script parts (&& etc.) are ours.
Run sshRun(const Task& task, const QString& command, const std::atomic<bool>* cancelled,
    const std::function<void(const QString&)>& line = {})
{
    return run(task.ssh, options() + QStringList {QStringLiteral("--"), task.computer.host, command},
        cancelled, line);
}

QString words(const QStringList& list)
{
    QStringList out;
    for (const QString& w : list)
        out << quoted(w);
    return out.join(QLatin1Char(' '));
}

/// What went wrong, for the job card.
QString reason(const Run& r, const Computer& computer)
{
    // `render --json` puts its own message on the standard output.
    const QJsonObject json
        = QJsonDocument::fromJson(r.out.trimmed().section(QLatin1Char('\n'), -1).toUtf8()).object();
    const QString own = json.value(QStringLiteral("error"))
                            .toObject()
                            .value(QStringLiteral("message"))
                            .toString();
    if (!own.isEmpty())
        return tr("%1: %2").arg(computer.name, own);
    QString text = r.error.section(QLatin1Char('\n'), -3).trimmed();
    if (text.isEmpty())
        text = tr("exit code %1").arg(r.code);
    return tr("%1: %2").arg(computer.name, text);
}

const char* const kLockName = "lock";

/// Removes the work folders whose Kinoklip is gone (a crash); one in use holds its lock.
void removeLeftovers(const QString& root)
{
    const QFileInfoList folders = QDir(root).entryInfoList(
        {QStringLiteral("job-*")}, QDir::Dirs | QDir::NoDotAndDotDot | QDir::NoSymLinks);
    for (const QFileInfo& folder : folders) {
        QLockFile lock(folder.filePath() + QLatin1Char('/') + QLatin1String(kLockName));
        lock.setStaleLockTime(0); // stale only when its process is gone
        // A folder without a lock that was made just now may be another window's, still empty.
        if (!QFileInfo::exists(lock.fileName())
            && folder.lastModified().secsTo(QDateTime::currentDateTime()) < 60)
            continue;
        if (!lock.tryLock(0))
            continue;
        lock.unlock();
        QDir(folder.filePath()).removeRecursively();
    }
}

/// Bytes the packed project will take, about: the files the timelines use.
qint64 packedSize(const QString& projectFile)
{
    QFile f(projectFile);
    if (!f.open(QIODevice::ReadOnly))
        return 0;
    const QJsonObject root = QJsonDocument::fromJson(f.readAll()).object();
    pack::SelectionOptions options;
    options.usedOnly = true;
    const pack::Selection selection = pack::analyzeSelection(root, options);
    const QDir folder = QFileInfo(projectFile).absoluteDir();
    qint64 bytes = 0;
    for (const QJsonValue& v : root.value(QStringLiteral("mediaPool"))
                                   .toObject()
                                   .value(QStringLiteral("items"))
                                   .toArray()) {
        const QJsonObject item = v.toObject();
        if (!selection.uses.value(item.value(QStringLiteral("id")).toString()).used)
            continue;
        const QFileInfo media(
            folder.absoluteFilePath(item.value(QStringLiteral("path")).toString()));
        if (media.isFile())
            bytes += media.size();
    }
    return bytes;
}

} // namespace

QString workRoot()
{
    return QStandardPaths::writableLocation(QStandardPaths::CacheLocation)
        + QStringLiteral("/remote-render");
}

QString Computer::problem() const
{
    static const QRegularExpression hostForm(
        QStringLiteral("^[A-Za-z0-9_\\[][A-Za-z0-9_.@:\\[\\]%-]*$"));
    static const QRegularExpression folderForm(QStringLiteral("^[A-Za-z0-9_./-]+$"));
    if (name.trimmed().isEmpty())
        return tr("Give the computer a name.");
    if (!hostForm.match(host).hasMatch())
        return tr("The host is a name from your ssh config or user@address.");
    if (program.trimmed().isEmpty() || program.startsWith(QLatin1Char('-')))
        return tr("Give the path of Kinoklip on that computer.");
    if (!folderForm.match(folder).hasMatch() || folder.startsWith(QLatin1Char('-'))
        || folder.split(QLatin1Char('/')).contains(QStringLiteral("..")))
        return tr("The work folder may contain only letters, digits, and _ . - /");
    if (sharedHere.isEmpty() != sharedThere.isEmpty())
        return tr("A shared folder needs its path here and there.");
    if (shared() && (!QDir::isAbsolutePath(sharedHere) || !sharedThere.startsWith(QLatin1Char('/'))))
        return tr("The paths of a shared folder must be absolute.");
    return {};
}

QList<Computer> computers()
{
    QList<Computer> list;
    QSettings settings;
    const int n = settings.beginReadArray(QLatin1String(kKey));
    for (int i = 0; i < n; ++i) {
        settings.setArrayIndex(i);
        Computer c;
        c.name = settings.value(QStringLiteral("name")).toString();
        c.host = settings.value(QStringLiteral("host")).toString();
        c.program = settings.value(QStringLiteral("program"), c.program).toString();
        c.folder = settings.value(QStringLiteral("folder"), c.folder).toString();
        c.sharedHere = settings.value(QStringLiteral("sharedHere")).toString();
        c.sharedThere = settings.value(QStringLiteral("sharedThere")).toString();
        list << c;
    }
    settings.endArray();
    return list;
}

void setComputers(const QList<Computer>& list)
{
    QSettings settings;
    settings.remove(QLatin1String(kKey));
    settings.beginWriteArray(QLatin1String(kKey), int(list.size()));
    for (int i = 0; i < list.size(); ++i) {
        settings.setArrayIndex(i);
        const Computer& c = list.at(i);
        settings.setValue(QStringLiteral("name"), c.name);
        settings.setValue(QStringLiteral("host"), c.host);
        settings.setValue(QStringLiteral("program"), c.program);
        settings.setValue(QStringLiteral("folder"), c.folder);
        settings.setValue(QStringLiteral("sharedHere"), c.sharedHere);
        settings.setValue(QStringLiteral("sharedThere"), c.sharedThere);
    }
    settings.endArray();
}

QString quoted(const QString& text)
{
    QString inner = text;
    inner.replace(QLatin1Char('\''), QLatin1String("'\\''"));
    return QLatin1Char('\'') + inner + QLatin1Char('\'');
}

QString Task::projectFile() const
{
    return work->filePath(QStringLiteral("project.kkproj"));
}

std::shared_ptr<Task> makeTask(const Computer& computer)
{
    auto task = std::make_shared<Task>();
    task->computer = computer;
    const QString root = workRoot();
    if (!QDir().mkpath(root))
        return nullptr;
    removeLeftovers(root);
    task->work = std::make_shared<QTemporaryDir>(root + QStringLiteral("/job-XXXXXX"));
    if (!task->work->isValid())
        return nullptr;
    task->lock = std::make_shared<QLockFile>(task->work->filePath(QLatin1String(kLockName)));
    task->lock->setStaleLockTime(0);
    return task->lock->tryLock(0) ? task : nullptr;
}

QString check(const Task& task, QString* version)
{
    if (const QString problem = task.computer.problem(); !problem.isEmpty())
        return problem;
    const Run r = sshRun(task,
        words({task.computer.program, QStringLiteral("version"), QStringLiteral("--json")}),
        nullptr);
    const QJsonObject json
        = QJsonDocument::fromJson(r.out.trimmed().section(QLatin1Char('\n'), -1).toUtf8()).object();
    const QString found = json.value(QStringLiteral("result"))
                              .toObject()
                              .value(QStringLiteral("version"))
                              .toString();
    if (r.code != 0 || found.isEmpty())
        return reason(r, task.computer);
    if (version)
        *version = found;
    return {};
}

ExportResult render(const Task& task, const ExportSettings& settings,
    const ExportJob::ProgressCallback& progress, const std::atomic<bool>& cancelled)
{
    QElapsedTimer clock;
    clock.start();
    ExportResult result;
    const Computer& computer = task.computer;
    ExportProgress state;
    auto say = [&](const QString& note) {
        state.note = note;
        state.elapsedSeconds = double(clock.elapsed()) / 1000.0;
        if (progress)
            progress(state);
    };
    auto fail = [&](const QString& error) {
        result.cancelled = cancelled.load();
        result.error = result.cancelled ? QString() : error;
        return result;
    };
    if (const QString problem = computer.problem(); !problem.isEmpty())
        return fail(problem);

    // Pack: one file with only the media the timelines use.
    say(tr("Packing the project"));
    const QString packed = task.work->filePath(QStringLiteral("project.kinoklip"));
    // The job card stays in the queue: the packed copy must not stay with it.
    const auto dropPacked = qScopeGuard([&packed] { QFile::remove(packed); });
    const qint64 need = packedSize(task.projectFile());
    const qint64 free = task.freeBytes >= 0
        ? task.freeBytes
        : QStorageInfo(task.work->path()).bytesAvailable();
    if (free >= 0 && free < need + need / 20 + 64 * 1024 * 1024)
        return fail(tr("Not enough free space to pack the project: about %1 is needed and %2 is "
                       "free in %3.")
                        .arg(QLocale().formattedDataSize(need), QLocale().formattedDataSize(free),
                            QDir::toNativeSeparators(workRoot())));
    pack::SelectionOptions selection;
    selection.usedOnly = true;
    const pack::PackResult pr = pack::packProject(
        task.projectFile(), packed, [&](qint64, qint64) { return !cancelled.load(); }, selection);
    if (pr.status != pack::Status::Ok)
        return fail(pr.error);
    if (!pr.skipped.isEmpty())
        return fail(tr("Media cannot be sent: %1").arg(pr.skipped.join(QStringLiteral(", "))));

    // A folder of our own there: a new one with a random name, so nothing else is touched.
    const QString id = QStringLiteral("kk-render-%1")
                           .arg(QRandomGenerator::system()->generate64(), 16, 16, QLatin1Char('0'));
    const QString base = computer.shared() ? computer.sharedThere : computer.folder;
    const QString there = base + QLatin1Char('/') + id;
    const QString here = computer.shared() ? computer.sharedHere + QLatin1Char('/') + id : QString();
    const QFileInfo output(settings.outputPath);

    bool made = false;
    auto cleanUp = [&] {
        if (!made)
            return;
        if (computer.shared())
            QDir(here).removeRecursively();
        else
            sshRun(task, QStringLiteral("rm -rf -- ") + quoted(there), nullptr);
    };

    ExportSettings remoteSettings = settings;
    remoteSettings.outputPath = there + QStringLiteral("/out/") + output.fileName();
    const QString settingsFile = task.work->filePath(QStringLiteral("settings.json"));
    {
        QFile f(settingsFile);
        const QByteArray json = QJsonDocument(remoteSettings.toJson()).toJson();
        if (!f.open(QIODevice::WriteOnly) || f.write(json) != json.size())
            return fail(tr("Cannot write %1").arg(settingsFile));
    }

    say(tr("Sending to %1").arg(computer.name));
    if (computer.shared()) {
        if (!QDir().mkpath(here + QStringLiteral("/out")))
            return fail(tr("Cannot create %1").arg(here));
        made = true;
        if (!QFile::copy(packed, here + QStringLiteral("/project.kinoklip"))
            || !QFile::copy(settingsFile, here + QStringLiteral("/settings.json"))) {
            cleanUp();
            return fail(tr("Cannot copy the project to %1").arg(here));
        }
    } else {
        // mkdir without -p for the job's folder: it fails rather than use an existing one.
        const Run mk = sshRun(task,
            QStringLiteral("mkdir -p -- ") + quoted(base) + QStringLiteral(" && mkdir -- ")
                + words({there, there + QStringLiteral("/out")}),
            &cancelled);
        if (mk.cancelled || mk.code != 0)
            return fail(reason(mk, computer));
        made = true;
        // Names we chose and a checked folder: nothing for the other side's shell to interpret.
        const Run send = run(task.scp,
            options() + QStringList {QStringLiteral("-q"), QStringLiteral("--"), packed,
                settingsFile, computer.host + QLatin1Char(':') + there + QLatin1Char('/')},
            &cancelled);
        if (send.cancelled || send.code != 0) {
            cleanUp();
            return fail(reason(send, computer));
        }
    }

    // Closing the connection does not stop the render there: end the process of this job
    // (the [r] keeps the pattern from matching the shell that runs it).
    auto stopRender = [&] {
        QString pattern = id;
        pattern.replace(QStringLiteral("render"), QStringLiteral("rende[r]"));
        sshRun(task, QStringLiteral("pkill -f -- ") + quoted(pattern), nullptr);
    };

    say(tr("Rendering on %1").arg(computer.name));
    static const QRegularExpression progressLine(
        QStringLiteral("(\\d+)/(\\d+) frames, ([0-9.]+) fps"));
    const Run r = sshRun(task,
        words({computer.program, QStringLiteral("render"), QStringLiteral("--project"),
            there + QStringLiteral("/project.kinoklip"), QStringLiteral("--output"),
            remoteSettings.outputPath, QStringLiteral("--settings"),
            there + QStringLiteral("/settings.json"), QStringLiteral("--json")}),
        &cancelled, [&](const QString& line) {
            const QRegularExpressionMatch m = progressLine.match(line);
            if (!m.hasMatch())
                return;
            state.framesDone = m.captured(1).toLongLong();
            state.totalFrames = m.captured(2).toLongLong();
            state.fps = m.captured(3).toDouble();
            state.etaSeconds = state.fps > 0
                ? double(state.totalFrames - state.framesDone) / state.fps
                : -1.0;
            say(state.note);
        });
    if (r.cancelled) {
        stopRender();
        cleanUp();
        return fail({});
    }
    if (r.code != 0) {
        // The connection may be what failed, with the render still going there.
        stopRender();
        cleanUp();
        return fail(reason(r, computer));
    }
    const QJsonObject done
        = QJsonDocument::fromJson(r.out.trimmed().section(QLatin1Char('\n'), -1).toUtf8())
              .object()
              .value(QStringLiteral("result"))
              .toObject();

    say(tr("Fetching the result"));
    // The render is finished: when it cannot be brought here, it stays there.
    auto keep = [&](const QString& why) {
        QString where = here + QStringLiteral("/out");
        if (!computer.shared()) {
            sshRun(task,
                QStringLiteral("rm -f -- ")
                    + words({there + QStringLiteral("/project.kinoklip"),
                        there + QStringLiteral("/settings.json")}),
                nullptr);
            where = computer.host + QLatin1Char(':') + there + QStringLiteral("/out");
        } else {
            QFile::remove(here + QStringLiteral("/project.kinoklip"));
        }
        return fail(tr("%1 The finished render is kept in %2.").arg(why, where));
    };
    // Fetched into a folder on the output's disk: no second copy, and no room used in the cache.
    const bool folderThere = QDir().mkpath(output.absolutePath());
    QTemporaryDir fetched(output.absolutePath() + QStringLiteral("/.kinoklip-fetch-XXXXXX"));
    if (!folderThere || !fetched.isValid())
        return keep(tr("Cannot write to %1.").arg(output.absolutePath()));
    QString from = here + QStringLiteral("/out");
    if (!computer.shared()) {
        const Run get = run(task.scp,
            options() + QStringList {QStringLiteral("-q"), QStringLiteral("-r"),
                QStringLiteral("--"), computer.host + QLatin1Char(':') + there
                    + QStringLiteral("/out"), fetched.path()},
            &cancelled);
        if (get.cancelled) {
            cleanUp();
            return fail({});
        }
        if (get.code != 0)
            return keep(reason(get, computer));
        from = fetched.filePath(QStringLiteral("out"));
    }
    // Move the files next to the job's output (overwriting was confirmed when it was queued).
    const QDir source(from);
    const QStringList files = source.entryList(QDir::Files | QDir::Hidden, QDir::Name);
    for (const QString& file : files) {
        const QString target = output.absolutePath() + QLatin1Char('/') + file;
        const QString part = target + QStringLiteral(".part");
        QFile::remove(part);
        const bool moved = computer.shared() ? QFile::copy(source.filePath(file), part)
                                             : QFile::rename(source.filePath(file), part);
        if (!moved || (QFileInfo::exists(target) && !QFile::remove(target))
            || !QFile::rename(part, target)) {
            QFile::remove(part);
            return keep(tr("Cannot write %1.").arg(target));
        }
        result.files << target;
    }
    cleanUp();
    if (result.files.isEmpty())
        return fail(tr("%1 made no file.").arg(computer.name));
    result.ok = true;
    result.outputPath = settings.outputPath;
    result.frames = done.value(QStringLiteral("frames")).toInteger();
    result.videoEncoder = done.value(QStringLiteral("videoEncoder")).toString();
    result.seconds = double(clock.elapsed()) / 1000.0;
    return result;
}

} // namespace kk::remote
