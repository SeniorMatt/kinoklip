// SPDX-License-Identifier: GPL-3.0-or-later
// Update check: version and channel logic, release parsing, checksum file, and the verified download
// (local files only, no network).
#include "app/UpdateCheck.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

using namespace kk::update;

namespace {
QByteArray releaseJson(const QString& tag, const QString& body, const QString& prefix)
{
    QJsonArray assets;
    for (const QString& n : {prefix + "-windows-x86_64.zip", prefix + "-windows-x86_64.zip.sha256",
                             prefix + "-windows-x86_64-setup.exe", prefix + "-windows-x86_64-setup.exe.sha256",
                             prefix + "-x86_64.AppImage"}) {
        QJsonObject a;
        a["name"] = n;
        a["browser_download_url"] = "https://example.invalid/dl/" + n;
        assets.append(a);
    }
    QJsonObject o;
    o["tag_name"] = tag;
    o["body"] = body;
    o["html_url"] = "https://example.invalid/rel/" + tag;
    o["assets"] = assets;
    return QJsonDocument(o).toJson();
}
const QString kSha = QString(40, 'a');
} // namespace

class TestUpdateCheck : public QObject
{
    Q_OBJECT
private slots:
    void versionOrder()
    {
        QVERIFY(compareVersions("1.17.0", "1.18.0") < 0);
        QVERIFY(compareVersions("1.9.0", "1.10.0") < 0);
        QCOMPARE(compareVersions("v1.17.0", "1.17.0"), 0);
        QVERIFY(compareVersions("1.17.0-beta.1", "1.17.0") < 0);
        QVERIFY(compareVersions("1.17.1", "1.17.0-beta.1") > 0);
        QVERIFY(isNewerStable("0.17.0", "v0.18.0"));
        QVERIFY(!isNewerStable("0.18.0", "v0.18.0"));
        QVERIFY(!isNewerStable("0.19.0", "v0.18.0"));
        // The numbers went from 1.17 back to 0.18.
        QVERIFY(isNewerStable("1.17.3", "v0.18.0"));
        QVERIFY(!isNewerStable("0.18.0", "v1.17.3"));
        QVERIFY(isNewerStable("0.17.3", "v1.17.3"));
    }

    void nightlyMarker()
    {
        const QString body = "Notes\n<!-- kk-nightly-sha: " + kSha + " -->";
        QCOMPARE(nightlySha(body), kSha);
        QCOMPARE(nightlySha("no marker"), QString());
        QVERIFY(!isNewerNightly("aaaaaaa", body));
        QVERIFY(isNewerNightly("bbbbbbb", body));
        QVERIFY(!isNewerNightly("bbbbbbb", "no marker")); // nothing to compare: never offer
        QVERIFY(!isNewerNightly("", body));
    }

    void stableRelease()
    {
        const auto r = parseRelease(releaseJson("v0.19.0", "", "Kinoklip"), Channel::Stable, "0.18.0", "");
        QVERIFY(r.valid);
        QVERIFY(r.newer);
        QCOMPARE(r.label, QString("0.19.0"));
        QCOMPARE(r.zip.name, QString("Kinoklip-windows-x86_64.zip"));
        QCOMPARE(r.zipSha.name, QString("Kinoklip-windows-x86_64.zip.sha256"));
        QCOMPARE(r.setup.name, QString("Kinoklip-windows-x86_64-setup.exe"));
        QVERIFY(r.setupSha.url.isValid());
        const auto same = parseRelease(releaseJson("v0.18.0", "", "Kinoklip"), Channel::Stable, "0.18.0", "");
        QVERIFY(same.valid && !same.newer);
    }

    void nightlyRelease()
    {
        const QString body = "<!-- kk-nightly-sha: " + kSha + " -->";
        const auto r = parseRelease(releaseJson("nightly", body, "KinoklipNightly"), Channel::Nightly, "0.18.0", "bbbbbbb");
        QVERIFY(r.valid && r.newer);
        QCOMPARE(r.label, QString("nightly aaaaaaa"));
        QCOMPARE(r.zip.name, QString("KinoklipNightly-windows-x86_64.zip"));
        const auto same = parseRelease(releaseJson("nightly", body, "KinoklipNightly"), Channel::Nightly, "0.18.0", "aaaaaaa");
        QVERIFY(same.valid && !same.newer);
        // a nightly release without the marker, or garbage, is not valid
        QVERIFY(!parseRelease(releaseJson("nightly", "x", "KinoklipNightly"), Channel::Nightly, "0.18.0", "bbbbbbb").valid);
        QVERIFY(!parseRelease("not json", Channel::Stable, "0.18.0", "").valid);
    }

    void checksumFile()
    {
        const QString h(64, 'F');
        QCOMPARE(parseSha256File((h + "  file.zip\n").toUtf8()), h.toLower());
        QCOMPARE(parseSha256File("short  file.zip"), QString());
        QCOMPARE(parseSha256File(""), QString());
    }

    void helperScriptHasTheSteps()
    {
        const QString s = helperScript();
        QVERIFY(s.contains("Wait-Process"));
        QVERIFY(s.contains("/VERYSILENT"));
        QVERIFY(s.contains("Expand-Archive"));
        QVERIFY(s.contains("SendToRecycleBin"));
        QVERIFY(s.contains("Start-Process -FilePath $Exe"));
    }

    void foreignFilesInThePortableFolder()
    {
        QTemporaryDir dir;
        QVERIFY(QDir(dir.path()).mkpath("bin") && QDir(dir.path()).mkpath("share"));
        QVERIFY(folderIsOnlyKinoklip(dir.path()));
        QVERIFY(QDir(dir.path()).mkpath("My projects"));
        QVERIFY(!folderIsOnlyKinoklip(dir.path()));
        QVERIFY(!folderIsOnlyKinoklip(dir.filePath("missing")));
    }

    // Runs the real helper on Windows: a clean folder is swapped, one with the user's files is left alone.
    void helperSwapsOnlyItsOwnFolder()
    {
#ifndef Q_OS_WIN
        QSKIP("the helper is a Windows PowerShell script");
#else
        QTemporaryDir dir;
        const auto put = [&](const QString& rel, const QByteArray& text) {
            QDir().mkpath(QFileInfo(dir.filePath(rel)).absolutePath());
            QFile f(dir.filePath(rel));
            return f.open(QIODevice::WriteOnly) && f.write(text) == text.size();
        };
        const auto get = [&](const QString& rel) {
            QFile f(dir.filePath(rel));
            return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
        };
        const auto ps = [](const QStringList& args) {
            QProcess p;
            p.start("powershell.exe", QStringList {"-NoProfile", "-ExecutionPolicy", "Bypass"} + args);
            return p.waitForFinished(120000) && p.exitCode() == 0;
        };
        const auto native = [&](const QString& rel) { return QDir::toNativeSeparators(dir.filePath(rel)); };
        QVERIFY(put("new/Kinoklip/bin/kinoklip.exe", "new"));
        QVERIFY(ps({"-Command", QString("Compress-Archive -Path '%1' -DestinationPath '%2'").arg(native("new/Kinoklip"), native("p.zip"))}));
        QVERIFY(put("helper.ps1", "\xEF\xBB\xBF" + helperScript().toUtf8()));
        for (const bool foreign : {true, false}) {
            const QString app = foreign ? "a" : "b";
            QVERIFY(put(app + "/bin/kinoklip.exe", "old"));
            if (foreign)
                QVERIFY(put(app + "/My projects/film.kkproj", "film"));
            QVERIFY(ps({"-File", native("helper.ps1"), "-AppPid", "999999", "-Package", native("p.zip"), "-Mode", "zip", "-InstallDir",
                native(app), "-Exe", "hostname.exe", "-Log", native(app + ".log")}));
            QVERIFY2(get(app + "/bin/kinoklip.exe") == (foreign ? "old" : "new"), get(app + ".log").constData());
            if (foreign)
                QCOMPARE(get(app + "/My projects/film.kkproj"), QByteArray("film"));
        }
#endif
    }

    void verifiedDownload()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QByteArray payload(300000, 'x');
        const QString pkg = dir.filePath("pkg.zip");
        QFile f(pkg);
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write(payload);
        f.close();
        QCOMPARE(sha256OfFile(pkg), QString::fromLatin1(QCryptographicHash::hash(payload, QCryptographicHash::Sha256).toHex()));
        QCOMPARE(sha256OfFile(dir.filePath("missing")), QString());

        auto writeSha = [&](const QString& name, const QString& hex) {
            QFile s(dir.filePath(name));
            QVERIFY(s.open(QIODevice::WriteOnly));
            s.write((hex + "  pkg.zip\n").toUtf8());
        };
        writeSha("good.sha256", sha256OfFile(pkg));
        writeSha("bad.sha256", QString(64, '0'));

        Updater up;
        QSignalSpy done(&up, &Updater::downloaded);

        // good checksum: the file arrives
        const QString dest = dir.filePath("out/ok.zip");
        QVERIFY(QDir().mkpath(dir.filePath("out")));
        up.downloadVerified(QUrl::fromLocalFile(pkg), QUrl::fromLocalFile(dir.filePath("good.sha256")), dest);
        QTRY_COMPARE_WITH_TIMEOUT(done.size(), 1, 10000);
        QCOMPARE(done.last().at(1).toString(), QString());
        QCOMPARE(done.last().at(0).toString(), dest);
        QCOMPARE(sha256OfFile(dest), sha256OfFile(pkg));

        // wrong checksum: error, nothing left behind
        const QString dest2 = dir.filePath("out/bad.zip");
        up.downloadVerified(QUrl::fromLocalFile(pkg), QUrl::fromLocalFile(dir.filePath("bad.sha256")), dest2);
        QTRY_COMPARE_WITH_TIMEOUT(done.size(), 2, 10000);
        QVERIFY(!done.last().at(1).toString().isEmpty());
        QVERIFY(!QFile::exists(dest2));
        QVERIFY(!QFile::exists(dest2 + ".part"));

        // no checksum file: refused before any download
        up.downloadVerified(QUrl::fromLocalFile(pkg), QUrl(), dir.filePath("out/none.zip"));
        QCOMPARE(done.size(), 3);
        QVERIFY(!done.last().at(1).toString().isEmpty());
        QVERIFY(!QFile::exists(dir.filePath("out/none.zip")));
    }
};

QTEST_GUILESS_MAIN(TestUpdateCheck)
#include "test_updatecheck.moc"
