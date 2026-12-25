// SPDX-License-Identifier: GPL-3.0-or-later
// test_clonetool — the Media page's Clone Tool (spec 196): copies with checksums, several
// destinations, the checksum list, no overwriting, the command and the dialog.
#include "app/commands/Command.h"
#include "media/AscMhl.h"
#include "media/CloneTool.h"
#include "ui/dialogs/CloneToolDialog.h"

#include <QCheckBox>
#include <QComboBox>
#include <QCryptographicHash>
#include <QDirIterator>
#include <QFile>
#include <QListWidget>
#include <QProcess>
#include <QPushButton>
#include <QSignalSpy>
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
}

QByteArray readFile(const QString& path)
{
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
}

/// The sample history of the ASC MHL reference tool (tests/data/ascmhl): two clips, a sidecar
/// and two generations with xxHash64 checksums made by that tool.
void copySample(const QString& to)
{
    const QDir from(QStringLiteral(KK_TEST_DATA_DIR "/ascmhl/A002R2EC"));
    QDirIterator it(from.absolutePath(), QDir::Files, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const QString path = it.next();
        writeFile(to + QLatin1Char('/') + from.relativeFilePath(path), readFile(path));
    }
}

/// A fake camera card: two clips (one bigger than the 4 MiB copy block) and a sidecar.
void makeCard(const QString& root)
{
    QByteArray big(9 * 1024 * 1024 + 123, 0);
    for (int i = 0; i < big.size(); ++i)
        big[i] = char((i * 31) ^ (i >> 8));
    writeFile(root + QStringLiteral("/A001/C0001.MXF"), big);
    writeFile(root + QStringLiteral("/A001/sub/C0002.MXF"), QByteArray("small clip"));
    writeFile(root + QStringLiteral("/A001/.hidden.xml"), QByteArray("<x/>"));
}

} // namespace

class TestCloneTool : public QObject
{
    Q_OBJECT
private slots:
    void copiesToTwoDestinationsAndVerifies()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString card = dir.filePath(QStringLiteral("card"));
        makeCard(card);
        clone::Job job;
        job.sources = {card + QStringLiteral("/A001")};
        job.destinations = {dir.filePath(QStringLiteral("d1")), dir.filePath(QStringLiteral("d2"))};
        qint64 lastDone = 0;
        qint64 lastTotal = 0;
        const clone::Result r = clone::run(job, [&](qint64 done, qint64 total) {
            lastDone = done;
            lastTotal = total;
            return true;
        });
        QVERIFY2(r.ok, qPrintable(r.failures.join('\n') + r.error));
        QCOMPARE(r.files, 3);
        QCOMPARE(r.verified, 6); // 3 files x 2 destinations
        QCOMPARE(lastDone, lastTotal);
        for (const QString& d : job.destinations) {
            for (const QString& rel : {QStringLiteral("A001/C0001.MXF"),
                     QStringLiteral("A001/sub/C0002.MXF"), QStringLiteral("A001/.hidden.xml")})
                QCOMPARE(
                    readFile(d + QLatin1Char('/') + rel), readFile(card + QLatin1Char('/') + rel));
        }
        // The list is in md5sum format and agrees with a real hash of the copy.
        const QByteArray list = readFile(job.destinations[0] + QStringLiteral("/A001/A001.md5"));
        const QString expected = QString::fromLatin1(QCryptographicHash::hash(
            readFile(card + QStringLiteral("/A001/sub/C0002.MXF")), QCryptographicHash::Md5)
                                                         .toHex());
        QVERIFY(list.contains((expected + QStringLiteral("  sub/C0002.MXF")).toUtf8()));
        // The time of the source is kept.
        QCOMPARE(
            QFileInfo(job.destinations[1] + QStringLiteral("/A001/sub/C0002.MXF")).lastModified(),
            QFileInfo(card + QStringLiteral("/A001/sub/C0002.MXF")).lastModified());
        // md5sum -c agrees (when the tool exists).
        QProcess check;
        check.setWorkingDirectory(job.destinations[1] + QStringLiteral("/A001"));
        check.start(QStringLiteral("md5sum"), {QStringLiteral("-c"), QStringLiteral("A001.md5")});
        if (check.waitForStarted()) {
            QVERIFY(check.waitForFinished());
            QCOMPARE(check.exitCode(), 0);
        }
    }

    void everyChecksumType()
    {
        QTemporaryDir dir;
        const QString file = dir.filePath(QStringLiteral("clip.bin"));
        writeFile(file, QByteArray("hello world"));
        // Known answers for "hello world".
        QCOMPARE(clone::fileChecksum(file, clone::Checksum::Md5),
            QStringLiteral("5eb63bbbe01eeed093cb22bb8f5acdc3"));
        QCOMPARE(clone::fileChecksum(file, clone::Checksum::Sha1),
            QStringLiteral("2aae6c35c94fcfb415dbe95f408b9ce91ee846ed"));
        QCOMPARE(clone::fileChecksum(file, clone::Checksum::Sha256),
            QStringLiteral("b94d27b9934d3e08a52e52d7da7dabfac484efe37a5380ee9088f7ace2efcde9"));
        QCOMPARE(clone::fileChecksum(file, clone::Checksum::Crc32), QStringLiteral("0d4a1185"));
        clone::Checksum c = clone::Checksum::Md5;
        QVERIFY(clone::parseChecksum(QStringLiteral("SHA-256"), c));
        QCOMPARE(c, clone::Checksum::Sha256);
        QVERIFY(!clone::parseChecksum(QStringLiteral("xxh"), c));
        // A single file source: the list lies next to the copy.
        clone::Job job;
        job.sources = {file};
        job.destinations = {dir.filePath(QStringLiteral("out"))};
        job.checksum = clone::Checksum::Sha1;
        QVERIFY(clone::run(job).ok);
        QVERIFY(readFile(job.destinations[0] + QStringLiteral("/clip.bin.sha1"))
                    .startsWith("2aae6c35c94fcfb415dbe95f408b9ce91ee846ed  clip.bin"));
    }

    void neverOverwrites()
    {
        QTemporaryDir dir;
        const QString card = dir.filePath(QStringLiteral("card"));
        makeCard(card);
        const QString target = dir.filePath(QStringLiteral("d1"));
        writeFile(target + QStringLiteral("/A001/sub/C0002.MXF"), QByteArray("mine"));
        clone::Job job;
        job.sources = {card + QStringLiteral("/A001")};
        job.destinations = {target};
        const clone::Result r = clone::run(job);
        QVERIFY(!r.ok);
        QCOMPARE(r.failures.size(), 1);
        QVERIFY(r.failures.first().contains(QStringLiteral("already exists")));
        QCOMPARE(readFile(target + QStringLiteral("/A001/sub/C0002.MXF")), QByteArray("mine"));
        QCOMPARE(
            readFile(target + QStringLiteral("/A001/C0001.MXF")).size(), 9 * 1024 * 1024 + 123);
    }

    void jobErrorsAndCancel()
    {
        QTemporaryDir dir;
        clone::Job job;
        QVERIFY(!clone::run(job).error.isEmpty()); // no source
        job.sources = {dir.filePath(QStringLiteral("missing"))};
        job.destinations = {dir.filePath(QStringLiteral("d"))};
        QVERIFY(clone::run(job).error.contains(QStringLiteral("does not exist")));
        const QString card = dir.filePath(QStringLiteral("card"));
        makeCard(card);
        job.sources = {card};
        const clone::Result r = clone::run(job, [](qint64, qint64) { return false; });
        QVERIFY(r.cancelled);
        QVERIFY(!r.ok);
        // A cancelled copy leaves no half-written file (QSaveFile).
        QVERIFY(!QFileInfo::exists(dir.filePath(QStringLiteral("d/card/A001/C0001.MXF"))));
    }

    void xxHash64AndC4Vectors()
    {
        auto sum = [](const QByteArray& data, clone::Checksum c, qsizetype step) {
            clone::Hasher h(c);
            for (qsizetype i = 0; i < data.size(); i += step)
                h.add(data.constData() + i, std::min(step, data.size() - i));
            return h.text();
        };
        QCOMPARE(sum({}, clone::Checksum::XxHash64, 1), QStringLiteral("ef46db3751d8e999"));
        QCOMPARE(sum("a", clone::Checksum::XxHash64, 1), QStringLiteral("d24ec4f1a98c6e5b"));
        QCOMPARE(sum("abc", clone::Checksum::XxHash64, 3), QStringLiteral("44bc2cf5ad770999"));
        // Over 32 bytes, fed in pieces of every size.
        const QByteArray long_("Nobody inspects the spammish repetition");
        for (int step = 1; step <= long_.size(); ++step)
            QCOMPARE(sum(long_, clone::Checksum::XxHash64, step),
                QStringLiteral("fbcea83c8a378bf1"));
        QCOMPARE(sum({}, clone::Checksum::C4, 1),
            QStringLiteral("c459dsjfscH38cYeXXYogktxf4Cd9ibshE3BHUo6a58hBXmRQdZrAkZzsWcbWtDg5oQ"
                           "stpDuni4Hirj75GEmTc1sFT"));
    }

    void readsTheReferenceToolsHistory()
    {
        QTemporaryDir dir;
        const QString root = dir.filePath(QStringLiteral("A002R2EC"));
        copySample(root);
        const mhl::History history = mhl::load(root);
        QVERIFY2(history.errors.isEmpty(), qPrintable(history.errors.join('\n')));
        QCOMPARE(history.generations, 2);
        QCOMPARE(history.expected().size(), 3);
        mhl::Report report = mhl::verify(root);
        QVERIFY2(report.ok, qPrintable(report.failures.join('\n')));
        QCOMPARE(report.checked, 3);
        QVERIFY(report.newFiles.isEmpty());

        // A changed file, a missing one and a new one.
        writeFile(root + QStringLiteral("/Sidecar.txt"), "changed");
        QVERIFY(QFile::remove(root + QStringLiteral("/Clips/A002C007_141024_R2EC.mov")));
        writeFile(root + QStringLiteral("/extra.txt"), "x");
        report = mhl::verify(root);
        QVERIFY(!report.ok);
        QCOMPARE(report.checked, 1);
        const QString failures = report.failures.join('\n');
        QVERIFY2(failures.contains(QStringLiteral("Sidecar.txt: changed")), qPrintable(failures));
        QVERIFY(failures.contains(QStringLiteral("A002C007_141024_R2EC.mov: missing")));
        QCOMPARE(report.newFiles, QStringList {QStringLiteral("extra.txt")});

        // A manifest edited after it was written no longer has the C4 ID of the chain.
        const QString manifest
            = root + QStringLiteral("/ascmhl/0002_A002R2EC_2020-01-17_143000Z.mhl");
        writeFile(manifest, readFile(manifest).replace("myHost", "yourHost"));
        QVERIFY(mhl::load(root).errors.join('\n').contains(QStringLiteral("was changed")));
    }

    void folderHashesMatchTheReferenceTool()
    {
        QTemporaryDir dir;
        const QString root = dir.filePath(QStringLiteral("A002R2EC"));
        copySample(root);
        const mhl::History history = mhl::load(root);
        QString error;
        QVERIFY2(mhl::writeGeneration(
                     root, history.expected(), QStringLiteral("in-place"), &error),
            qPrintable(error));
        const QStringList manifests = QDir(root + QStringLiteral("/ascmhl"))
                                          .entryList({QStringLiteral("0003_*.mhl")});
        QCOMPARE(manifests.size(), 1);
        const QByteArray text = readFile(root + QStringLiteral("/ascmhl/") + manifests.first());
        // The values the reference tool wrote for the same files.
        const qsizetype rootAt = text.indexOf("<roothash>");
        const qsizetype folderAt = text.indexOf("<directoryhash>");
        QVERIFY(rootAt > 0 && folderAt > rootAt);
        const QByteArray rootPart = text.mid(rootAt, text.indexOf("</roothash>") - rootAt);
        QVERIFY2(rootPart.contains("8d02114c32e28cbe"), rootPart.constData());
        QVERIFY2(rootPart.contains("f557f8ca8e5a88ef"), rootPart.constData());
        const QByteArray folderPart
            = text.mid(folderAt, text.indexOf("</directoryhash>") - folderAt);
        QVERIFY(folderPart.contains(">Clips</path>"));
        QVERIFY2(folderPart.contains("4c226b42e27d7af3"), folderPart.constData());
        QVERIFY2(folderPart.contains("906faa843d591a9f"), folderPart.constData());
        QVERIFY(mhl::load(root).errors.isEmpty());
        QVERIFY(mhl::verify(root).ok);
        // A C4 ID goes back to its bytes (folder hashes of a C4 history).
        const QString c4 = QStringLiteral("c459dsjfscH38cYeXXYogktxf4Cd9ibshE3BHUo6a58hBXmRQdZr"
                                          "AkZzsWcbWtDg5oQstpDuni4Hirj75GEmTc1sFT");
        QCOMPARE(clone::digestBytes(clone::Checksum::C4, c4),
            QCryptographicHash::hash({}, QCryptographicHash::Sha512));
    }

    void transferWritesGenerations()
    {
        QTemporaryDir dir;
        const QString card = dir.filePath(QStringLiteral("card"));
        makeCard(card);
        clone::Job job;
        job.sources = {card + QStringLiteral("/A001")};
        job.destinations = {dir.filePath(QStringLiteral("d1")), dir.filePath(QStringLiteral("d2"))};
        job.mhl = true;
        job.checksum = clone::Checksum::Sha256;
        QVERIFY(!clone::run(job).error.isEmpty()); // not an ASC MHL checksum
        job.checksum = clone::Checksum::XxHash64;
        job.verify = false; // ASC MHL verifies anyway
        clone::Result r = clone::run(job);
        QVERIFY2(r.ok, qPrintable(r.failures.join('\n') + r.error));
        QCOMPARE(r.verified, 6);
        for (const QString& d : job.destinations) {
            const QString root = d + QStringLiteral("/A001");
            const mhl::History history = mhl::load(root);
            QVERIFY2(history.errors.isEmpty(), qPrintable(history.errors.join('\n')));
            QCOMPARE(history.generations, 1);
            QCOMPARE(history.entries.size(), 3);
            QCOMPARE(history.entries.first().hashes.first().action, QStringLiteral("original"));
            QVERIFY(!QFileInfo::exists(root + QStringLiteral("/A001.xxh64")));
            QVERIFY(mhl::verify(root).ok);
        }
        // A copy of the copy carries the history on: the next generation says "verified".
        job.sources = {job.destinations[0] + QStringLiteral("/A001")};
        job.destinations = {dir.filePath(QStringLiteral("d3"))};
        job.checksum = clone::Checksum::Md5;
        r = clone::run(job);
        QVERIFY2(r.ok, qPrintable(r.failures.join('\n') + r.error));
        mhl::History history = mhl::load(dir.filePath(QStringLiteral("d3/A001")));
        QVERIFY2(history.errors.isEmpty(), qPrintable(history.errors.join('\n')));
        QCOMPARE(history.generations, 2);
        QCOMPARE(history.entries.last().hashes.size(), 2); // the old type and the new one
        for (const mhl::HashValue& h : history.entries.last().hashes)
            QCOMPARE(h.action, QStringLiteral("verified"));
        QVERIFY(mhl::verify(dir.filePath(QStringLiteral("d3/A001"))).ok);
        // A source that no longer matches its history is reported, and the manifest says so.
        writeFile(job.sources.first() + QStringLiteral("/sub/C0002.MXF"), "damaged!!!");
        job.destinations = {dir.filePath(QStringLiteral("d4"))};
        r = clone::run(job);
        QVERIFY(!r.ok);
        QVERIFY(r.failures.join('\n').contains(QStringLiteral("differs from its ASC MHL")));
        history = mhl::load(dir.filePath(QStringLiteral("d4/A001")));
        bool failed = false;
        for (const mhl::Entry& e : std::as_const(history.entries))
            for (const mhl::HashValue& h : e.hashes)
                failed |= h.action == QStringLiteral("failed");
        QVERIFY(failed);
        QVERIFY(!mhl::verify(dir.filePath(QStringLiteral("d4/A001"))).ok);
        // The command checks a folder too.
        const commands::CommandResult checked = commands::CommandRegistry::builtin().execute(
            QStringLiteral("media.verify-mhl"),
            {{QStringLiteral("folder"), dir.filePath(QStringLiteral("d3/A001"))}});
        QVERIFY2(checked.errorCode.isEmpty(), qPrintable(checked.error));
        QCOMPARE(checked.data.value(QStringLiteral("files")).toInt(), 3);
    }

    void dialogQueuePausesCancelsAndGoesOn()
    {
        QTemporaryDir dir;
        const QString card = dir.filePath(QStringLiteral("card"));
        makeCard(card);
        CloneToolDialog dialog;
        // ASC MHL has no SHA-256: turning it on picks xxHash64.
        auto* types = dialog.findChild<QComboBox*>(QStringLiteral("cloneChecksum"));
        types->setCurrentIndex(types->findData(int(clone::Checksum::Sha256)));
        dialog.findChild<QCheckBox*>(QStringLiteral("cloneMhl"))->setChecked(true);
        QCOMPARE(dialog.job().checksum, clone::Checksum::XxHash64);
        dialog.addSource(card);
        dialog.addDestination(dir.filePath(QStringLiteral("first")));
        QVERIFY(dialog.addToQueue());
        QVERIFY(dialog.job().sources.isEmpty()); // ready for the next card
        // The next card goes to another drive: the cancelled job may have finished a small file.
        dialog.findChild<QListWidget*>(QStringLiteral("cloneDestinations"))->clear();
        dialog.addDestination(dir.filePath(QStringLiteral("second")));
        dialog.addSource(card);
        QSignalSpy spy(&dialog, &CloneToolDialog::cloneFinished);
        QVERIFY(dialog.start()); // queues the second and runs the first
        QCOMPARE(dialog.queueSize(), 2);
        dialog.setPaused(true);
        QTest::qWait(300);
        QVERIFY(dialog.running());
        QCOMPARE(dialog.jobState(0), CloneToolDialog::State::Running);
        QCOMPARE(dialog.jobState(1), CloneToolDialog::State::Waiting);
        dialog.removeJob(0); // the running job stays
        QCOMPARE(dialog.queueSize(), 2);
        dialog.cancel();
        QTRY_COMPARE_WITH_TIMEOUT(spy.count(), 2, 20000);
        QCOMPARE(dialog.jobState(0), CloneToolDialog::State::Cancelled);
        QCOMPARE(dialog.jobState(1), CloneToolDialog::State::Done);
        QVERIFY(!dialog.running());
        // A check is a job like any other.
        dialog.verifyMhl(dir.filePath(QStringLiteral("second/card")));
        QVERIFY(spy.wait(20000));
        QCOMPARE(dialog.jobState(2), CloneToolDialog::State::Done);
        QCOMPARE(dialog.report().checked, 3);
        dialog.removeJob(0);
        QCOMPARE(dialog.queueSize(), 2);
    }

    void commandCopiesAndReports()
    {
        QTemporaryDir dir;
        const QString card = dir.filePath(QStringLiteral("card"));
        makeCard(card);
        const commands::CommandResult result
            = commands::CommandRegistry::builtin().execute(QStringLiteral("media.clone"),
                {{QStringLiteral("source"), QJsonArray {card}},
                    {QStringLiteral("destination"), QJsonArray {dir.filePath(QStringLiteral("o"))}},
                    {QStringLiteral("checksum"), QStringLiteral("sha256")}});
        QVERIFY2(result.errorCode.isEmpty(), qPrintable(result.error));
        QCOMPARE(result.data.value(QStringLiteral("files")).toInt(), 3);
        QVERIFY(QFileInfo::exists(dir.filePath(QStringLiteral("o/card/card.sha256"))));
    }

    void dialogRunsAJob()
    {
        QTemporaryDir dir;
        const QString card = dir.filePath(QStringLiteral("card"));
        makeCard(card);
        CloneToolDialog dialog;
        auto* button = dialog.findChild<QPushButton*>(QStringLiteral("cloneStart"));
        QVERIFY(button);
        QVERIFY(!button->isEnabled()); // nothing added yet
        dialog.addSource(card);
        dialog.addSource(card); // the same folder twice stays one entry
        QVERIFY(!button->isEnabled());
        dialog.addDestination(dir.filePath(QStringLiteral("out1")));
        QVERIFY(button->isEnabled());
        QCOMPARE(dialog.job().sources.size(), 1);
        QSignalSpy spy(&dialog, &CloneToolDialog::cloneFinished);
        QVERIFY(dialog.start());
        QVERIFY(!dialog.start()); // already running
        QVERIFY(spy.wait(20000));
        QVERIFY(dialog.result().ok);
        QCOMPARE(dialog.result().files, 3);
        QVERIFY(QFileInfo::exists(dir.filePath(QStringLiteral("out1/card/A001/C0001.MXF"))));
        QVERIFY(button->isEnabled());
    }
};

QTEST_MAIN(TestCloneTool)
#include "test_clonetool.moc"
