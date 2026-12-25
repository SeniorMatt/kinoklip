// SPDX-License-Identifier: GPL-3.0-or-later
// test_remoterender — rendering on another computer (spec 385.6): the whole run against a fake
// ssh, scp and Kinoklip (shell scripts), failure, cancel, the shared folder, quoting, the queue,
// and `render --settings` of a single-file project (what runs on the other computer).
#include "app/commands/Command.h"
#include "export/RemoteRender.h"
#include "export/RenderQueue.h"
#include "pack/ProjectPackage.h"
#include "ui/dialogs/RemoteComputersDialog.h"

#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QLineEdit>
#include <QProcess>
#include <QPushButton>
#include <QRandomGenerator>
#include <QSettings>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>

using namespace kk;

namespace {

void writeFile(const QString& path, const QByteArray& data)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write(data);
    f.close();
    f.setPermissions(f.permissions() | QFileDevice::ExeOwner);
}

QByteArray readFile(const QString& path)
{
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
}

const char* const kSsh = R"(#!/bin/sh
while [ "$1" != "--" ]; do shift; done
shift
if [ "$1" = down ]; then echo "ssh: connect to host down: Connection refused" >&2; exit 255; fi
shift
cd "$FAKE_HOME" && exec sh -c "$1"
)";

const char* const kScp = R"(#!/bin/sh
r=
while [ "$1" != "--" ]; do [ "$1" = -r ] && r=-r; shift; done
shift
if [ -n "$r" ] && [ -f "$FAKE_HOME/nofetch" ]; then echo "scp: connection closed" >&2; exit 1; fi
n=$#
while [ $n -gt 0 ]; do
  a=$1; shift
  case $a in tower:*) a="$FAKE_HOME/${a#tower:}";; esac
  set -- "$@" "$a"
  n=$((n-1))
done
exec cp $r "$@"
)";

const char* const kKinoklip = R"(#!/bin/sh
if [ "$1" = version ]; then echo '{"ok":true,"result":{"version":"9.9"}}'; exit 0; fi
while [ $# -gt 0 ]; do [ "$1" = --output ] && out=$2; [ "$1" = --project ] && project=$2; shift; done
[ -s "$project" ] || exit 3
echo "render: 50% 12/24 frames, 30.0 fps" >&2
if [ -f "$FAKE_HOME/fail" ]; then echo '{"ok":false,"error":{"code":"x","message":"no such codec"}}'; exit 1; fi
if [ -f "$FAKE_HOME/slow" ]; then sleep 20; fi
printf movie > "$out"
echo '{"ok":true,"result":{"frames":24}}'
)";

#ifndef Q_OS_WIN
/// An sshd of the test's own: a random port of localhost, its own configuration, host key and
/// client key, all in one folder; `ssh` and `scp` there use a configuration that knows it.
struct Sshd
{
    QString folder;
    QProcess server;

    explicit Sshd(const QString& dir)
        : folder(dir)
    {
        QDir().mkpath(folder);
        QDir().mkpath(QStringLiteral("/run/sshd")); // sshd run by root wants it
        for (const char* key : {"host_key", "client_key"})
            QProcess::execute(QStringLiteral("ssh-keygen"),
                {QStringLiteral("-q"), QStringLiteral("-t"), QStringLiteral("ed25519"),
                    QStringLiteral("-N"), QString(), QStringLiteral("-f"),
                    folder + QLatin1Char('/') + QLatin1String(key)});
        const int port = 20000 + int(QRandomGenerator::global()->bounded(20000));
        writeFile(folder + QStringLiteral("/sshd_config"),
            QStringLiteral("Port %1\nListenAddress 127.0.0.1\nHostKey %2/host_key\n"
                           "AuthorizedKeysFile %2/client_key.pub\nPidFile %2/pid\n"
                           "StrictModes no\nUsePAM no\nPasswordAuthentication no\n"
                           "PermitRootLogin yes\nSubsystem sftp internal-sftp\n")
                .arg(port)
                .arg(folder)
                .toUtf8());
        const QByteArray hostKey = readFile(folder + QStringLiteral("/host_key.pub"));
        writeFile(folder + QStringLiteral("/known_hosts"),
            QStringLiteral("[127.0.0.1]:%1 ").arg(port).toUtf8() + hostKey);
        writeFile(folder + QStringLiteral("/ssh_config"),
            QStringLiteral("Host tower\nHostName 127.0.0.1\nPort %1\nUser %3\n"
                           "IdentityFile %2/client_key\nIdentitiesOnly yes\n"
                           "UserKnownHostsFile %2/known_hosts\nStrictHostKeyChecking yes\n")
                .arg(port)
                .arg(folder, userName())
                .toUtf8());
        for (const char* program : {"ssh", "scp"})
            writeFile(folder + QLatin1Char('/') + QLatin1String(program),
                QStringLiteral("#!/bin/sh\nexec %1 -F '%2/ssh_config' \"$@\"\n")
                    .arg(QLatin1String(program), folder)
                    .toUtf8());
        server.setProcessChannelMode(QProcess::MergedChannels);
        server.setStandardOutputFile(folder + QStringLiteral("/log"));
        server.start(QStandardPaths::findExecutable(QStringLiteral("sshd"),
                         {QStringLiteral("/usr/sbin"), QStringLiteral("/usr/bin")}),
            {QStringLiteral("-D"), QStringLiteral("-e"), QStringLiteral("-f"),
                folder + QStringLiteral("/sshd_config")});
        server.waitForStarted();
        QTest::qWait(500); // listening
    }
    ~Sshd()
    {
        server.terminate();
        server.waitForFinished(3000);
    }
    static QString userName()
    {
        QProcess id;
        id.start(QStringLiteral("id"), {QStringLiteral("-un")});
        id.waitForFinished();
        return QString::fromUtf8(id.readAllStandardOutput()).trimmed();
    }
    [[nodiscard]] bool running() const { return server.state() == QProcess::Running; }
    [[nodiscard]] QString log() const
    {
        return QString::fromUtf8(readFile(folder + QStringLiteral("/log")));
    }
};
#endif

} // namespace

class TestRemoteRender : public QObject
{
    Q_OBJECT

    QTemporaryDir m_dir;

    QString path(const QString& name) const { return m_dir.filePath(name); }

    std::shared_ptr<remote::Task> task(const remote::Computer& computer)
    {
        auto t = remote::makeTask(computer);
        t->ssh = path(QStringLiteral("bin/ssh"));
        t->scp = path(QStringLiteral("bin/scp"));
        QFile::copy(path(QStringLiteral("p.kkproj")), t->projectFile());
        return t;
    }

    remote::Computer computer() const
    {
        remote::Computer c;
        c.name = QStringLiteral("Tower");
        c.host = QStringLiteral("tower");
        c.program = path(QStringLiteral("bin/it's kinoklip"));
        return c;
    }

    ExportSettings settings(const QString& output) const
    {
        ExportSettings s;
        s.outputPath = output;
        return s;
    }

    /// Job folders left on the "other computer".
    QStringList jobFolders(const QString& base) const
    {
        return QDir(base).entryList(QDir::Dirs | QDir::NoDotAndDotDot);
    }

private slots:
    void initTestCase()
    {
        QVERIFY(m_dir.isValid());
        QStandardPaths::setTestModeEnabled(true); // the work folders in a cache of the test
        QSettings::setDefaultFormat(QSettings::IniFormat);
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, path(QStringLiteral("cfg")));
        const commands::CommandResult made = commands::CommandRegistry::builtin().execute(
            QStringLiteral("project.new"),
            {{QStringLiteral("project"), path(QStringLiteral("p.kkproj"))},
                {QStringLiteral("width"), 320}, {QStringLiteral("height"), 180}});
        QVERIFY2(made.ok, qPrintable(made.error));
        const commands::CommandResult clip = commands::CommandRegistry::builtin().execute(
            QStringLiteral("title.add"),
            {{QStringLiteral("project"), path(QStringLiteral("p.kkproj"))},
                {QStringLiteral("text"), QStringLiteral("Hi")},
                {QStringLiteral("duration"), QStringLiteral("8")}});
        QVERIFY2(clip.ok, qPrintable(clip.error));
    }

    void settingsOfAPackedProjectRender()
    {
        const QString packed = path(QStringLiteral("p.kinoklip"));
        const pack::PackResult pr = pack::packProject(path(QStringLiteral("p.kkproj")), packed);
        QVERIFY2(pr.status == pack::Status::Ok, qPrintable(pr.error));
        ExportSettings s;
        s.container = QStringLiteral("mp4");
        s.audio.enabled = false;
        const QString file = path(QStringLiteral("settings.json"));
        writeFile(file, QJsonDocument(s.toJson()).toJson());
        const commands::CommandResult r = commands::CommandRegistry::builtin().execute(
            QStringLiteral("render"),
            {{QStringLiteral("project"), packed},
                {QStringLiteral("output"), path(QStringLiteral("o.mp4"))},
                {QStringLiteral("settings"), file}});
        QVERIFY2(r.ok, qPrintable(r.error));
        QCOMPARE(r.data.value(QStringLiteral("frames")).toInt(), 8);
        QVERIFY(QFileInfo(path(QStringLiteral("o.mp4"))).size() > 0);
        // Other commands still refuse a single-file project.
        QCOMPARE(commands::CommandRegistry::builtin()
                     .execute(QStringLiteral("clip.list"), {{QStringLiteral("project"), packed}})
                     .errorCode,
            QStringLiteral("packed_project"));
    }

    void unusableComputers()
    {
        remote::Computer c = computer();
        QVERIFY2(c.problem().isEmpty(), qPrintable(c.problem()));
        for (const char* host : {"-oProxyCommand=x", "a b", "", "x;y"}) {
            c.host = QLatin1String(host);
            QVERIFY2(!c.problem().isEmpty(), host);
        }
        c.host = QStringLiteral("me@192.168.0.2");
        QVERIFY(c.problem().isEmpty());
        for (const char* folder : {"../x", "a b", "-x", "$HOME"}) {
            c.folder = QLatin1String(folder);
            QVERIFY2(!c.problem().isEmpty(), folder);
        }
        c.folder = QStringLiteral("jobs");
        c.sharedHere = QStringLiteral("/mnt/share");
        QVERIFY(!c.problem().isEmpty()); // no path there
    }

#ifndef Q_OS_WIN
    void quotingKeepsEveryCharacter()
    {
        const QString nasty = QStringLiteral("a'b \"c\" $HOME `id` ; rm -rf x\n*?");
        QProcess sh;
        sh.start(QStringLiteral("sh"),
            {QStringLiteral("-c"), QStringLiteral("printf %s ") + remote::quoted(nasty)});
        QVERIFY(sh.waitForFinished());
        QCOMPARE(QString::fromUtf8(sh.readAllStandardOutput()), nasty);
    }

    void rendersFetchesAndCleansUp()
    {
        writeFile(path(QStringLiteral("bin/ssh")), kSsh);
        writeFile(path(QStringLiteral("bin/scp")), kScp);
        writeFile(path(QStringLiteral("bin/it's kinoklip")), kKinoklip);
        QDir().mkpath(path(QStringLiteral("home")));
        qputenv("FAKE_HOME", path(QStringLiteral("home")).toUtf8());
        const QString base = path(QStringLiteral("home/kinoklip-remote"));

        QString version;
        QCOMPARE(remote::check(*task(computer()), &version), QString());
        QCOMPARE(version, QStringLiteral("9.9"));
        remote::Computer down = computer();
        down.host = QStringLiteral("down");
        QVERIFY(remote::check(*task(down), &version).contains(QStringLiteral("refused")));

        const std::atomic<bool> go {false};
        int64_t seen = 0;
        const QString output = path(QStringLiteral("out/My film; 'x'.mp4"));
        ExportResult r = remote::render(*task(computer()), settings(output),
            [&](const ExportProgress& p) { seen = std::max(seen, p.framesDone); }, go);
        QVERIFY2(r.ok, qPrintable(r.error));
        QCOMPARE(readFile(output), QByteArray("movie"));
        QCOMPARE(r.frames, int64_t(24));
        QCOMPARE(seen, int64_t(12));
        QVERIFY(jobFolders(base).isEmpty());

        // A failure there arrives as the job's error, and nothing is left.
        writeFile(path(QStringLiteral("home/fail")), "");
        r = remote::render(
            *task(computer()), settings(path(QStringLiteral("out/f.mp4"))), {}, go);
        QVERIFY(!r.ok && !r.cancelled);
        QVERIFY2(r.error.contains(QStringLiteral("no such codec")), qPrintable(r.error));
        QVERIFY(jobFolders(base).isEmpty());
        QVERIFY(QFile::remove(path(QStringLiteral("home/fail"))));
    }

    void cancelStopsAndCleansUp()
    {
        writeFile(path(QStringLiteral("home/slow")), "");
        std::atomic<bool> cancel {false};
        QElapsedTimer clock;
        clock.start();
        const QString output = path(QStringLiteral("out/c.mp4"));
        const ExportResult r = remote::render(*task(computer()), settings(output),
            [&](const ExportProgress& p) { cancel = p.framesDone > 0; }, cancel);
        QVERIFY(r.cancelled);
        QVERIFY(clock.elapsed() < 15000);
        QVERIFY(!QFileInfo::exists(output));
        QVERIFY(jobFolders(path(QStringLiteral("home/kinoklip-remote"))).isEmpty());
        QVERIFY(QFile::remove(path(QStringLiteral("home/slow"))));
    }

    void aFinishedRenderThatCannotBeFetchedStaysThere()
    {
        writeFile(path(QStringLiteral("home/nofetch")), "");
        const std::atomic<bool> go {false};
        const ExportResult r = remote::render(
            *task(computer()), settings(path(QStringLiteral("out/k.mp4"))), {}, go);
        QVERIFY(!r.ok);
        QVERIFY2(r.error.contains(QStringLiteral("is kept in tower:")), qPrintable(r.error));
        const QString base = path(QStringLiteral("home/kinoklip-remote"));
        const QStringList kept = jobFolders(base);
        QCOMPARE(kept.size(), 1);
        const QString job = base + QLatin1Char('/') + kept.first();
        QCOMPARE(readFile(job + QStringLiteral("/out/k.mp4")), QByteArray("movie"));
        QVERIFY(!QFileInfo::exists(job + QStringLiteral("/project.kinoklip")));
        QVERIFY(QDir(job).removeRecursively());
        QVERIFY(QFile::remove(path(QStringLiteral("home/nofetch"))));

        // The same when the output's folder cannot be made here.
        writeFile(path(QStringLiteral("blocked")), "a file, not a folder");
        const ExportResult w = remote::render(
            *task(computer()), settings(path(QStringLiteral("blocked/x.mp4"))), {}, go);
        QVERIFY(!w.ok);
        QVERIFY2(w.error.contains(QStringLiteral("is kept in tower:")), qPrintable(w.error));
        QCOMPARE(jobFolders(base).size(), 1);
        QVERIFY(QDir(base).removeRecursively());
    }

    void packsOnDiskWithEnoughRoom()
    {
        const auto t = task(computer());
        QVERIFY(t->work->path().startsWith(remote::workRoot()));
        const std::atomic<bool> go {false};
        auto poor = std::make_shared<remote::Task>(*t);
        poor->freeBytes = 1000;
        const ExportResult r
            = remote::render(*poor, settings(path(QStringLiteral("out/n.mp4"))), {}, go);
        QVERIFY(!r.ok);
        QVERIFY2(r.error.contains(QStringLiteral("free space")), qPrintable(r.error));
        // A folder a crashed run left is removed by the next job; a running job's stays.
        const QString dead = remote::workRoot() + QStringLiteral("/job-dead");
        writeFile(dead + QStringLiteral("/project.kinoklip"), "old");
        writeFile(dead + QStringLiteral("/lock"), "999999999\nkinoklip\n\n");
        const auto next = task(computer());
        QVERIFY(!QFileInfo::exists(dead));
        QVERIFY(QFileInfo::exists(t->projectFile()));
        QVERIFY(QFileInfo::exists(next->projectFile()));
    }

    void sharedFolderAndTheQueue()
    {
        remote::Computer c = computer();
        c.sharedHere = path(QStringLiteral("share"));
        c.sharedThere = path(QStringLiteral("share"));
        QDir().mkpath(c.sharedHere);
        writeFile(c.sharedHere + QStringLiteral("/keep.txt"), "mine");
        auto t = task(c);
        t->scp = QStringLiteral("/bin/false"); // not used with a shared folder
        RenderQueue queue;
        const quint64 id = queue.addJob(QStringLiteral("Job"),
            settings(path(QStringLiteral("out/s.mp4"))), std::make_shared<TimelineData>(),
            std::make_shared<MediaPathMap>());
        queue.setRemote(id, t);
        QCOMPARE(queue.job(id)->name, QStringLiteral("Job (on Tower)"));
        queue.startAll();
        QVERIFY(queue.waitForIdle(30000));
        QVERIFY2(queue.job(id)->status == RenderQueue::Status::Done,
            qPrintable(queue.job(id)->result.error));
        QCOMPARE(readFile(path(QStringLiteral("out/s.mp4"))), QByteArray("movie"));
        QVERIFY(jobFolders(c.sharedHere).isEmpty());
        QCOMPARE(readFile(c.sharedHere + QStringLiteral("/keep.txt")), QByteArray("mine"));
    }
#endif

#ifndef Q_OS_WIN
    void realSshd_data()
    {
        QTest::addColumn<bool>("shared");
        QTest::newRow("scp") << false;
        QTest::newRow("shared folder") << true;
    }

    /// A real sshd on localhost with keys made for this run, and the real program on the other
    /// side. Only on the CI runner: a developer's machine gets no server from a test.
    void realSshd()
    {
        QFETCH(bool, shared);
        if (!qEnvironmentVariableIsSet("GITHUB_ACTIONS"))
            QSKIP("runs on the CI runner only");
        const QString app = QCoreApplication::applicationDirPath() + QStringLiteral("/" KK_APP_ID);
        QVERIFY2(QFileInfo(app).isExecutable(), qPrintable(app));
        const Sshd sshd(path(shared ? QStringLiteral("sshd2") : QStringLiteral("sshd1")));
        QVERIFY2(sshd.running(), qPrintable(sshd.log()));
        // The program there, with two switches for the test: wait, or cut the connection.
        const QString flags = sshd.folder;
        writeFile(flags + QStringLiteral("/kinoklip.sh"),
            QStringLiteral(R"(#!/bin/sh
if [ "$1" = render ]; then
  if [ -f '%1/slow' ]; then echo "render: 1% 1/100 frames, 1.0 fps" >&2; sleep 20; fi
  if [ -f '%1/drop' ]; then
    p=$PPID
    while [ "$p" -gt 1 ]; do
      case "$(cat /proc/$p/comm)" in sshd*) kill -9 "$p"; break;; esac
      p=$(awk '/^PPid/ {print $2}' /proc/$p/status)
    done
    sleep 5
  fi
fi
QT_QPA_PLATFORM=offscreen exec '%2' "$@"
)")
                .arg(flags, app)
                .toUtf8());

        remote::Computer c;
        c.name = QStringLiteral("Tower");
        c.host = QStringLiteral("tower");
        c.program = flags + QStringLiteral("/kinoklip.sh");
        c.folder = flags + QStringLiteral("/jobs");
        if (shared) {
            c.sharedHere = flags + QStringLiteral("/share");
            c.sharedThere = c.sharedHere;
            QDir().mkpath(c.sharedHere);
        }
        const QString base = shared ? c.sharedHere : c.folder;
        auto make = [&] {
            auto t = task(c);
            t->ssh = sshd.folder + QStringLiteral("/ssh");
            t->scp = sshd.folder + QStringLiteral("/scp");
            return t;
        };
        QString version;
        QCOMPARE(remote::check(*make(), &version), QString());
        QVERIFY(!version.isEmpty());

        ExportSettings s = settings(flags + QStringLiteral("/out/real; 'x'.mp4"));
        s.container = QStringLiteral("mp4");
        s.audio.enabled = false;
        const std::atomic<bool> go {false};
        ExportResult r = remote::render(*make(), s, {}, go);
        QVERIFY2(r.ok, qPrintable(r.error));
        QCOMPARE(r.frames, int64_t(8));
        QVERIFY(QFileInfo(s.outputPath).size() > 0);
        QVERIFY(jobFolders(base).isEmpty());

        writeFile(flags + QStringLiteral("/slow"), "");
        std::atomic<bool> cancel {false};
        QElapsedTimer clock;
        clock.start();
        r = remote::render(
            *make(), s, [&](const ExportProgress& p) { cancel = p.framesDone > 0; }, cancel);
        QVERIFY(r.cancelled);
        QVERIFY(clock.elapsed() < 15000);
        QVERIFY(jobFolders(base).isEmpty());
        QVERIFY(QFile::remove(flags + QStringLiteral("/slow")));

        writeFile(flags + QStringLiteral("/drop"), "");
        r = remote::render(*make(), s, {}, go);
        QVERIFY(!r.ok && !r.cancelled);
        QVERIFY(!r.error.isEmpty());
        QVERIFY(jobFolders(base).isEmpty());
    }
#endif

    void theDialogKeepsTheList()
    {
        remote::setComputers({});
        RemoteComputersDialog dialog;
        dialog.findChild<QPushButton*>(QStringLiteral("remoteAdd"))->click();
        dialog.findChild<QLineEdit*>(QStringLiteral("remoteName"))->setText(
            QStringLiteral("Tower"));
        QVERIFY(!dialog.save()); // no host
        QVERIFY(remote::computers().isEmpty());
        dialog.findChild<QLineEdit*>(QStringLiteral("remoteHost"))->setText(
            QStringLiteral("tower"));
        QVERIFY(dialog.save());
        QCOMPARE(remote::computers().size(), 1);
        QCOMPARE(remote::computers().first().host, QStringLiteral("tower"));
        QCOMPARE(remote::computers().first().folder, QStringLiteral("kinoklip-remote"));
    }
};

QTEST_MAIN(TestRemoteRender)
#include "test_remoterender.moc"
