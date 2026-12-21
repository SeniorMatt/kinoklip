// SPDX-License-Identifier: GPL-3.0-or-later
// Update check: version and channel logic, release parsing, checksum file, and the verified download
// (local files only, no network).
#include "app/UpdateCheck.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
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
        QVERIFY(s.contains(".old"));
        QVERIFY(s.contains("Start-Process -FilePath $Exe"));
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
