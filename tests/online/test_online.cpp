// SPDX-License-Identifier: GPL-3.0-or-later
// Online Resources (spec 295, #102): parsing, the allow-list, search and download against a
// local server, import with credits, and the panel's silence before a search. No internet.
#include "app/SettingsTransfer.h"
#include "core/MediaPool.h"
#include "core/Preferences.h"
#include "core/Project.h"
#include "core/SelectionModel.h"
#include "online/OnlineProvider.h"
#include "online/OnlineTransfer.h"
#include "ui/common/ActionRegistry.h"
#include "ui/common/AppContext.h"
#include "ui/online/OnlineImport.h"
#include "ui/online/OnlineResourcesPanel.h"

#include <QApplication>
#include <QClipboard>
#include <QComboBox>
#include <QFile>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPushButton>
#include <QSettings>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTabBar>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTest>
#include <QUndoStack>
#include <QUrlQuery>

#include <algorithm>
#include <functional>

using namespace kk;
using namespace kk::online;

namespace {

/// A small HTTP/1.1 server: one answer per connection, made by `answer`.
class Server : public QTcpServer
{
public:
    struct Reply
    {
        int status = 200;
        QByteArray body;
        QList<QByteArray> headers;
        qint64 claimed = -1; ///< Content-Length to state; -1 = the body's
        bool silent = false; ///< never answer
    };
    std::function<Reply(const QByteArray& path, const QByteArray& request)> answer;
    QList<QByteArray> requests;

    Server()
    {
        listen(QHostAddress::LocalHost);
        connect(this, &QTcpServer::newConnection, this, [this] {
            QTcpSocket* s = nextPendingConnection();
            connect(s, &QTcpSocket::readyRead, this, [this, s] {
                const QByteArray request = s->property("in").toByteArray() + s->readAll();
                s->setProperty("in", request);
                if (!request.contains("\r\n\r\n"))
                    return;
                s->setProperty("in", QByteArray());
                requests << request;
                const Reply r = answer(request.split(' ').value(1), request);
                if (r.silent)
                    return;
                QByteArray out = "HTTP/1.1 " + QByteArray::number(r.status) + " X\r\n";
                for (const QByteArray& h : r.headers)
                    out += h + "\r\n";
                out += "Content-Length: "
                    + QByteArray::number(r.claimed >= 0 ? r.claimed : qint64(r.body.size()))
                    + "\r\nConnection: close\r\n\r\n" + r.body;
                s->write(out);
                s->disconnectFromHost();
            });
        });
    }
    QUrl url(const QString& path = QString()) const
    {
        return QUrl(QStringLiteral("http://127.0.0.1:%1%2").arg(serverPort()).arg(path));
    }
};

QByteArray fixture(const char* name)
{
    QFile f(QStringLiteral(KK_TEST_DATA_DIR "/../online/data/") + QLatin1String(name));
    return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
}

SearchPage parse(const char* service, Kind kind, const QByteArray& json)
{
    Query q;
    q.kind = kind;
    return provider(QLatin1String(service))->parse(json, q);
}

/// One second of silence as a WAV file.
QByteArray wav()
{
    const quint32 data = 16000;
    QByteArray b = "RIFF";
    auto u32 = [&b](quint32 v) { b.append(reinterpret_cast<const char*>(&v), 4); };
    auto u16 = [&b](quint16 v) { b.append(reinterpret_cast<const char*>(&v), 2); };
    u32(36 + data);
    b += "WAVEfmt ";
    u32(16);
    u16(1);
    u16(1);
    u32(8000);
    u32(16000);
    u16(2);
    u16(16);
    b += "data";
    u32(data);
    b += QByteArray(int(data), '\0');
    return b;
}

/// Runs a transfer to its end; returns the error.
QString wait(Transfer& t)
{
    QSignalSpy spy(&t, &Transfer::finished);
    if (spy.isEmpty())
        spy.wait(10000);
    return spy.isEmpty() ? QStringLiteral("no answer") : spy.first().first().toString();
}

} // namespace

class TestOnline : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase()
    {
        QStandardPaths::setTestModeEnabled(true);
        QCoreApplication::setOrganizationName(QStringLiteral("KinoklipTest"));
        QCoreApplication::setApplicationName(QStringLiteral("test_online"));
        QSettings().clear();
    }
    void cleanup()
    {
        setTestServer({});
        QSettings().clear();
    }

    void commonsAnswers()
    {
        const SearchPage video = parse("commons", Kind::Video, fixture("commons_video.json"));
        QVERIFY2(video.error.isEmpty(), qPrintable(video.error));
        QVERIFY(video.hasMore);
        QVERIFY(!video.results.isEmpty());
        const auto found = std::find_if(video.results.cbegin(), video.results.cend(),
            [](const Result& v) { return v.extension == QLatin1String("webm"); });
        QVERIFY(found != video.results.cend());
        const Result& r = *found;
        QCOMPARE(r.licenceId, QStringLiteral("cc-by-sa"));
        QCOMPARE(r.extension, QStringLiteral("webm"));
        QCOMPARE(r.downloadUrl.host(), QStringLiteral("upload.wikimedia.org"));
        QCOMPARE(r.thumbUrl.host(), QStringLiteral("thumb.wikimedia.org"));
        QVERIFY(!r.previewUrl.isEmpty());
        QVERIFY(!r.author.contains(QLatin1Char('<')));
        QVERIFY(r.sizeBytes > 0 && r.durationMs > 0);
        for (const char* name : {"commons_photo.json", "commons_audio.json"}) {
            const Kind kind = QByteArray(name).contains("audio") ? Kind::Audio : Kind::Photo;
            const SearchPage p = parse("commons", kind, fixture(name));
            QVERIFY2(!p.results.isEmpty(), name);
            QVERIFY(!p.results.first().licence.isEmpty());
        }
        const SearchPage busy = parse("commons", Kind::Video,
            "{\"error\":{\"code\":\"cirrussearch-too-busy-error\",\"info\":\"x\"}}");
        QVERIFY(busy.results.isEmpty() && !busy.error.isEmpty() && busy.busy);
    }

    void openverseAndPexelsAnswers()
    {
        const SearchPage o = parse("openverse", Kind::Audio, fixture("openverse_audio.json"));
        QCOMPARE(o.results.size(), 1);
        QCOMPARE(o.results[0].licenceId, QStringLiteral("cc-by-nc-sa"));
        QCOMPARE(o.results[0].licence, QStringLiteral("CC BY-NC-SA 3.0"));
        QCOMPARE(o.results[0].durationMs, qint64(270000));
        QCOMPARE(o.results[0].extension, QStringLiteral("mp3"));
        const SearchPage v = parse("pexels", Kind::Video, fixture("pexels_video.json"));
        QCOMPARE(v.results.size(), 1);
        QCOMPARE(v.results[0].downloadUrl.fileName(), QStringLiteral("uhd.mp4"));
        QCOMPARE(v.results[0].previewUrl.fileName(), QStringLiteral("sd.mp4"));
        QCOMPARE(v.results[0].author, QStringLiteral("Ruvim Miksanskiy"));
        QVERIFY(v.hasMore);
        const SearchPage p = parse("pexels", Kind::Photo, fixture("pexels_photo.json"));
        QCOMPARE(p.results.size(), 1);
        QCOMPARE(p.results[0].extension, QStringLiteral("jpeg"));
        QVERIFY(!p.hasMore);
    }

    void iconifyAnswers()
    {
        const Provider* iconify = provider("iconify");
        const SearchPage page = parse("iconify", Kind::Vector, fixture("iconify_svg.json"));
        QVERIFY2(page.error.isEmpty(), qPrintable(page.error));
        QCOMPARE(page.results.size(), 4);
        QVERIFY(!page.hasMore);
        const Result& r = page.results.first();
        QCOMPARE(r.title, QStringLiteral("gentoo"));
        QCOMPARE(r.author, QStringLiteral("konpa (Devicon)"));
        QCOMPARE(r.licence, QStringLiteral("MIT"));
        QCOMPARE(r.licenceId, QStringLiteral("open"));
        QCOMPARE(r.extension, QStringLiteral("svg"));
        QCOMPARE(r.downloadUrl.toString(QUrl::FullyEncoded),
            QStringLiteral("https://api.iconify.design/devicon/gentoo.svg?height=1024&color=%23ffffff"));
        QVERIFY(iconify->allows(r.downloadUrl) && iconify->allows(r.thumbUrl));
        QVERIFY(licenceWarnings(r.credit(QDateTime::currentDateTimeUtc())).isEmpty());
        Result out;
        QVERIFY(Result::fromJson(r.toJson(), &out)); // a drag
        QCOMPARE(out.downloadUrl, r.downloadUrl);
        QCOMPARE(out.kind, Kind::Vector);
        QCOMPARE(out.licenceId, r.licenceId);

        Query q;
        q.kind = Kind::Vector;
        q.text = "arrow";
        q.page = 2;
        q.filters.insert("color", "black");
        QCOMPARE(iconify->searchUrl(q).query(), QStringLiteral("query=arrow&limit=128&start=64"));
        const SearchPage black = iconify->parse(
            "{\"icons\":[\"mdi:arrow-up\",\"../a:b\",\"mdi:a/b\",\"mdi:\",7],\"total\":128}", q);
        QCOMPARE(black.results.size(), 1); // names that are not icon names never become an address
        QVERIFY(black.hasMore);
        QVERIFY(black.results[0].downloadUrl.query(QUrl::FullyEncoded).contains("color=%23000000"));
        QCOMPARE(black.results[0].title, QStringLiteral("arrow up"));
        // The licence is not stated: the user is told to look.
        QVERIFY(!licenceWarnings(black.results[0].credit(QDateTime::currentDateTimeUtc())).isEmpty());
        QCOMPARE(licenceIdFrom("CC-BY-NC-4.0"), QStringLiteral("cc-by-nc"));
        QCOMPARE(licenceIdFrom("OFL-1.1"), QStringLiteral("open"));
    }

    void pngFilterIsSent()
    {
        Query q;
        q.kind = Kind::Photo;
        q.text = "gentoo";
        q.filters.insert("type", "filemime:png");
        QVERIFY(provider("commons")->searchUrl(q).query(QUrl::FullyDecoded).contains("gentoo filemime:png"));
        q.filters.insert("type", "png");
        QVERIFY(provider("openverse")->searchUrl(q).query().contains("extension=png"));
        QVERIFY(!provider("commons")->searchUrl(q).query(QUrl::FullyDecoded).contains("png")); // not offered there
        q.filters.clear();
        q.kind = Kind::Vector;
        QVERIFY(provider("commons")->searchUrl(q).query(QUrl::FullyDecoded).contains("filemime:svg gentoo"));
    }

    void hostileAnswers()
    {
        for (const Provider* p : providers()) {
            for (const QByteArray& json : {QByteArray(), QByteArray("<html>"), QByteArray("[1]"),
                     QByteArray("{}"), QByteArray("{\"results\":[1,null,{}],\"videos\":[{}],\"photos\":\"x\","
            "                     \"query\":{\"pages\":[{\"videoinfo\":[]},7]}}")}) {
                Query q;
                q.kind = Kind::Video;
                QVERIFY(p->parse(json, q).results.isEmpty());
            }
        }
        // Foreign hosts, other schemes and credentials in an address never become a download.
        for (const char* url : {"https://evil.example/a.mp3", "http://cdn.freesound.org/a.mp3",
                 "file:///etc/passwd", "https://cdn.freesound.org.evil.example/a.mp3",
                 "https://user@cdn.freesound.org/a.mp3", "https://cdn.freesound.org:8443/a.mp3"}) {
            const QByteArray json = QByteArray("{\"page_count\":1,\"results\":[{\"id\":\"1\",\"url\":\"")
                + url + "\"}]}";
            QVERIFY2(parse("openverse", Kind::Audio, json).results.isEmpty(), url);
        }
        const SearchPage p = parse("openverse", Kind::Audio,
            "{\"results\":[{\"id\":5,\"url\":\"https://cdn.freesound.org/x\",\"title\":\"<img src=x>A\\nB\","
            "            \"creator\":{},\"duration\":-4,\"license\":17,\"foreign_landing_url\":\"javascript:alert(1)\"}]}");
        QCOMPARE(p.results.size(), 1);
        QCOMPARE(p.results[0].title, QStringLiteral("A B"));
        QVERIFY(p.results[0].sourceUrl.isEmpty());
        QCOMPARE(p.results[0].durationMs, qint64(0));
        Result out;
        QVERIFY(Result::fromJson(p.results[0].toJson(), &out));
        QCOMPARE(out.downloadUrl, p.results[0].downloadUrl);
        Result foreign = p.results[0];
        foreign.downloadUrl = QUrl(QStringLiteral("https://evil.example/a.mp3"));
        QVERIFY(!Result::fromJson(foreign.toJson(), &out));
    }

    void namesAndCredits()
    {
        for (const char* title : {"../../etc/passwd", "a/b\\c:d*?\"<>|", "...", "CON", "-rf", ""}) {
            const QString name
                = safeFileName(QLatin1String(title), "commons", "key", "../sh");
            QVERIFY2(!name.contains(QLatin1Char('/')) && !name.contains(QLatin1Char('\\'))
                    && !name.startsWith(QLatin1Char('.')) && !name.startsWith(QLatin1Char('-'))
                    && name.endsWith(QLatin1String(".bin")),
                qPrintable(name));
        }
        QVERIFY(safeFileName(QString(500, QChar(0x44F)), "commons", "k", "mp3").toUtf8().size() < 200);
        QVERIFY(safeFileName("a", "commons", "1", "mp3") != safeFileName("a", "commons", "2", "mp3"));
        QCOMPARE(licenceIdFrom("CC-BY-SA-3.0-de"), QStringLiteral("cc-by-sa"));
        QCOMPARE(licenceIdFrom("by-nc-nd"), QStringLiteral("cc-by-nc-nd"));
        QCOMPARE(licenceIdFrom("PDM"), QStringLiteral("pd"));
        QCOMPARE(licenceIdFrom("cc0"), QStringLiteral("cc0"));

        OnlineCredit c;
        c.service = "openverse";
        c.title = "Song";
        c.author = "Ann";
        c.sourceUrl = "https://example.org/1";
        c.licenceId = "cc-by-nc-nd";
        c.licence = "CC BY-NC-ND 4.0";
        c.licenceUrl = "https://creativecommons.org/licenses/by-nc-nd/4.0/";
        QVERIFY(!c.commercialAllowed() && !c.changesAllowed());
        QCOMPARE(licenceWarnings(c).size(), 2);
        const QString text = creditsText({c, c});
        QCOMPARE(text.count("Song"), 1);
        QVERIFY(text.contains("Ann") && text.contains(c.sourceUrl) && text.contains(c.licenceUrl)
            && text.contains("CC BY-NC-ND 4.0"));
        QVERIFY(creditsText({}).isEmpty());
    }

    void onlyHttpsAndOwnHosts()
    {
        const Provider* commons = provider("commons");
        QVERIFY(commons->allows(QUrl("https://upload.wikimedia.org/a")));
        QVERIFY(!commons->allows(QUrl("http://upload.wikimedia.org/a")));
        QVERIFY(!commons->allows(QUrl("https://api.pexels.com/a")));
        Query q;
        q.text = "a&b + c";
        q.page = 3;
        for (const Provider* p : providers()) {
            const QUrl url = p->searchUrl(q);
            QVERIFY(p->allows(url));
            QVERIFY(url.query(QUrl::FullyEncoded).contains("a%26b%20%2B%20c"));
        }
        QVERIFY(commons->searchUrl(q).query().contains("gsroffset=40"));
        Transfer t(*commons);
        t.get(QUrl("https://evil.example/"));
        QVERIFY(wait(t).contains("evil.example"));
    }

    void searchErrorsTimeoutCancelAndKey()
    {
        Server server;
        setTestServer(server.url());
        server.answer = [](const QByteArray& path, const QByteArray&) {
            Server::Reply r;
            if (path == "/slow")
                r.silent = true;
            else if (path == "/limit")
                r = {429, "no", {"Retry-After: 61247"}};
            else if (path == "/broken")
                r.status = 500;
            else
                r.body = "{}";
            return r;
        };
        const Provider* pexels = provider("pexels");
        Transfer t(*pexels);
        t.setKey("secret");
        t.get(server.url("/ok"));
        QCOMPARE(wait(t), QString());
        QCOMPARE(t.data(), QByteArray("{}"));
        // Qt 6.8 sends header names in lower case.
        QVERIFY(server.requests.last().toLower().contains("authorization: secret"));
        QVERIFY(server.requests.last().toLower().contains("user-agent: kinoklip/"));
        QVERIFY(!server.requests.last().toLower().contains("cookie:"));
        t.get(server.url("/broken"));
        QVERIFY(wait(t).contains("500"));
        t.get(server.url("/limit"));
        QVERIFY(wait(t).contains("18")); // hours
        t.setTimeoutMs(300);
        t.get(server.url("/slow"));
        QVERIFY(!wait(t).isEmpty());
        t.setTimeoutMs(20000);
        QSignalSpy spy(&t, &Transfer::finished);
        t.get(server.url("/slow"));
        t.cancel();
        QCOMPARE(spy.size(), 1);
        QVERIFY(t.cancelled());
    }

    void downloadsResumeAndRefuse()
    {
        Server server;
        setTestServer(server.url());
        const QByteArray file(5000, 'x');
        bool shortFirst = true;
        server.answer = [&](const QByteArray& path, const QByteArray& request) {
            Server::Reply r;
            r.body = file;
            if (path == "/away")
                r = {302, {}, {"Location: https://evil.example/a.mp3"}};
            else if (path == "/moved")
                r = {302, {}, {"Location: /a"}};
            else if (path == "/cut" && shortFirst) {
                shortFirst = false;
                r.claimed = file.size();
                r.body = file.left(2000);
            } else if (request.toLower().contains("range: bytes=2000-")) {
                r = {206, file.mid(2000), {"Content-Range: bytes 2000-4999/5000"}};
            }
            return r;
        };
        QTemporaryDir dir;
        Transfer t(*provider("commons"));
        t.download(server.url("/moved"), dir.filePath("a.mp3"), file.size());
        QCOMPARE(wait(t), QString());
        QCOMPARE(QFileInfo(dir.filePath("a.mp3")).size(), qint64(5000));
        t.download(server.url("/away"), dir.filePath("b.mp3"));
        QVERIFY(wait(t).contains("evil.example"));
        QVERIFY(!QFile::exists(dir.filePath("b.mp3")));
        t.download(server.url("/a"), dir.filePath("c.mp3"), 4000);
        QVERIFY(!wait(t).isEmpty()); // not the stated size
        QVERIFY(!QFile::exists(dir.filePath("c.mp3")));
        t.download(server.url("/cut"), dir.filePath("d.mp3"));
        QVERIFY(!wait(t).isEmpty());
        QCOMPARE(QFileInfo(dir.filePath("d.mp3.part")).size(), qint64(2000));
        t.download(server.url("/cut"), dir.filePath("d.mp3"));
        QCOMPARE(wait(t), QString());
        QFile d(dir.filePath("d.mp3"));
        QVERIFY(d.open(QIODevice::ReadOnly));
        QCOMPARE(d.readAll(), file);
        t.setMaxBytes(100);
        t.download(server.url("/a"), dir.filePath("e.mp3"));
        QVERIFY(!wait(t).isEmpty());
    }

    void importKeepsTheCreditAndCopiesIt()
    {
        Server server;
        setTestServer(server.url());
        server.answer = [](const QByteArray&, const QByteArray&) {
            return Server::Reply {200, wav()};
        };
        QTemporaryDir dir;
        QSettings().setValue(QLatin1String(prefs::kOnlineFolder), dir.path());
        Project project;
        SelectionModel selection;
        ActionRegistry actions;
        AppContext ctx;
        ctx.project = &project;
        ctx.selection = &selection;
        ctx.actions = &actions;
        QWidget window;
        Result r;
        r.provider = "commons";
        r.kind = Kind::Audio;
        r.title = "Rain";
        r.author = "Ann";
        r.licenceId = "cc-by";
        r.licence = "CC BY 4.0";
        r.sourceUrl = QUrl("https://commons.wikimedia.org/wiki/File:Rain.wav");
        r.downloadUrl = server.url("/rain.wav");
        r.extension = "wav";
        QStringList ids;
        importResult(ctx, r, &window, [&ids](const QStringList& got) { ids = got; });
        QTRY_COMPARE(ids.size(), 1);
        const MediaItem* item = project.mediaPool()->item(ids.first());
        QVERIFY(item);
        QCOMPARE(item->online.author, QStringLiteral("Ann"));
        QVERIFY(item->online.downloadedMs > 0);
        QVERIFY(item->metadata.description.contains("CC BY 4.0"));
        QCOMPARE(QFileInfo(item->path).absolutePath(), dir.path());

        const QString saved = dir.filePath("p.kkproj");
        QVERIFY(project.save(saved));
        Project loaded;
        QVERIFY(loaded.load(saved));
        QCOMPARE(loaded.mediaPool()->items().last().online, item->online);

        // Only what the timeline uses is credited.
        QVERIFY(creditsOfTimeline(project).isEmpty());
        // One undo step: the item and its credit go together and come back together.
        project.undoStack()->undo();
        QVERIFY(!project.mediaPool()->item(ids.first()));
        project.undoStack()->redo();
        QCOMPARE(project.mediaPool()->item(ids.first())->online.author, QStringLiteral("Ann"));
    }

    void keyStaysOutOfExports()
    {
        QSettings().setValue(QLatin1String(prefs::kPexelsKey), "my-secret-key");
        QSettings().setValue("ui/menuLayout", "resolve");
        const QByteArray doc = settingstransfer::exportDocument({}, {});
        QVERIFY(doc.contains("menuLayout"));
        QVERIFY(!doc.contains("my-secret-key"));
    }

    void panelSendsNothingBeforeTheSearch()
    {
        Server server;
        setTestServer(server.url());
        QByteArray answer = fixture("commons_video.json");
        // The fixture's files, moved to the test server.
        const QByteArray base = server.url().toString().toUtf8();
        for (const char* host : {"https://upload.wikimedia.org", "https://thumb.wikimedia.org"})
            answer.replace(host, base);
        server.answer = [&](const QByteArray& path, const QByteArray&) {
            return Server::Reply {200, path.startsWith("/w/api.php") ? answer : QByteArray("x")};
        };
        Project project;
        SelectionModel selection;
        ActionRegistry actions;
        AppContext ctx;
        ctx.project = &project;
        ctx.selection = &selection;
        ctx.actions = &actions;
        OnlineResourcesPanel panel(ctx);
        panel.resize(360, 700);
        panel.show();
        auto* search = panel.findChild<QLineEdit*>("OnlineSearch");
        auto* notice = panel.findChild<QLabel*>("OnlineNotice");
        search->setText("waves");
        QTest::qWait(200);
        QVERIFY(server.requests.isEmpty());
        QVERIFY(notice->isVisible());
        QVERIFY(notice->text().contains("Wikimedia Commons"));
        QTest::keyClick(search, Qt::Key_Return);
        QTRY_VERIFY(!panel.results().isEmpty());
        QVERIFY(server.requests.first().startsWith("GET /w/api.php"));
        QVERIFY(notice->isVisible());
        QTest::keyClick(search, Qt::Key_Return); // told once: the sentence goes
        QTRY_VERIFY(!panel.results().isEmpty());
        QVERIFY(!notice->isVisible());
        auto* list = panel.findChild<QListWidget*>("OnlineResults");
        list->setCurrentRow(0);
        QVERIFY(panel.findChild<QLabel*>("OnlineDetails")->text().contains("CC BY-SA"));
        QVERIFY(panel.findChild<QLabel*>("OnlineSourceLink")->text().contains("commons.wikimedia.org"));
    }

    void svgIsSearchedShownAndImported()
    {
        Server server;
        setTestServer(server.url());
        const QByteArray svg = "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"64\" height=\"64\" "
                               "viewBox=\"0 0 8 8\"><path fill=\"#ffffff\" d=\"M0 0h8v8H0z\"/></svg>";
        server.answer = [&](const QByteArray& path, const QByteArray&) {
            return Server::Reply {200, path.startsWith("/search") ? fixture("iconify_svg.json") : svg};
        };
        QTemporaryDir dir;
        QSettings().setValue(QLatin1String(prefs::kOnlineFolder), dir.path());
        Project project;
        SelectionModel selection;
        ActionRegistry actions;
        AppContext ctx;
        ctx.project = &project;
        ctx.selection = &selection;
        ctx.actions = &actions;
        OnlineResourcesPanel panel(ctx);
        panel.resize(360, 700);
        panel.show();
        panel.findChild<QTabBar*>("OnlineTabs")->setCurrentIndex(int(Kind::Vector));
        QCOMPARE(panel.findChild<QComboBox*>("OnlineService")->currentData().toString(),
            QStringLiteral("iconify"));
        auto* search = panel.findChild<QLineEdit*>("OnlineSearch");
        search->setText("gentoo");
        QTest::keyClick(search, Qt::Key_Return);
        QTRY_COMPARE(panel.results().size(), 4);
        auto* list = panel.findChild<QListWidget*>("OnlineResults");
        // The white square on grey checks: the thumbnail's middle is white, its corner is not.
        const auto thumb = [list] { return list->item(0)->icon().pixmap(120, 80).toImage(); };
        QTRY_VERIFY(thumb().width() == 120
            && thumb().pixelColor(60, 40) == QColor(Qt::white));
        QVERIFY(thumb().pixelColor(2, 2).lightness() < 200);
        list->setCurrentRow(0);
        QVERIFY(!panel.findChild<QPushButton*>("OnlinePlay")->isVisible());
        QVERIFY(!panel.findChild<QLabel*>("OnlineWarning")->isVisible());
        QTRY_VERIFY(!panel.findChild<QLabel*>("OnlinePreview")->pixmap().isNull());
        panel.findChild<QPushButton*>("OnlineImport")->click();
        // The pool's first item is the project's timeline.
        const auto imported = [&project] {
            for (const MediaItem& item : project.mediaPool()->items())
                if (item.path.endsWith(QLatin1String(".svg")))
                    return item;
            return MediaItem();
        };
        QTRY_VERIFY(!imported().path.isEmpty());
        const MediaItem item = imported();
        QCOMPARE(item.online.licence, QStringLiteral("MIT"));
    }

    void overloadedSearchIsAskedAgain()
    {
        Server server;
        setTestServer(server.url());
        QByteArray answer = fixture("commons_video.json");
        const QByteArray base = server.url().toString().toUtf8();
        for (const char* host : {"https://upload.wikimedia.org", "https://thumb.wikimedia.org"})
            answer.replace(host, base);
        int searches = 0;
        int busyAnswers = 2;
        server.answer = [&](const QByteArray& path, const QByteArray&) {
            if (!path.startsWith("/w/api.php"))
                return Server::Reply {200, "x"};
            return Server::Reply {200,
                ++searches <= busyAnswers
                    ? QByteArray("{\"error\":{\"code\":\"cirrussearch-too-busy-error\",\"info\":\"x\"}}")
                    : answer};
        };
        Project project;
        SelectionModel selection;
        ActionRegistry actions;
        AppContext ctx;
        ctx.project = &project;
        ctx.selection = &selection;
        ctx.actions = &actions;
        OnlineResourcesPanel panel(ctx);
        panel.resize(360, 700);
        panel.show();
        auto* search = panel.findChild<QLineEdit*>("OnlineSearch");
        search->setText("waves");
        QTest::keyClick(search, Qt::Key_Return);
        QTRY_VERIFY_WITH_TIMEOUT(!panel.results().isEmpty(), 15000);
        QCOMPARE(searches, 3);
        // Other words in the pause: only they are asked for from then on.
        searches = 0;
        busyAnswers = 1;
        QTest::keyClick(search, Qt::Key_Return);
        QTRY_COMPARE(searches, 1);
        QTest::qWait(100);
        search->setText("clouds");
        QTest::keyClick(search, Qt::Key_Return);
        QTRY_VERIFY_WITH_TIMEOUT(!panel.results().isEmpty(), 5000);
        QTest::qWait(1500);
        QCOMPARE(searches, 2);
    }
};

QTEST_MAIN(TestOnline)
#include "test_online.moc"
