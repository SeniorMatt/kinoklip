// SPDX-License-Identifier: GPL-3.0-or-later
#include "online/OnlineProvider.h"

#include <QCoreApplication>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QUrlQuery>

#include <algorithm>

namespace kk::online {

namespace {

constexpr int kPageSize = 20;
constexpr qsizetype kMaxResults = 100;

QUrl& testServer()
{
    static QUrl base;
    return base;
}

QString tr(const char* text)
{
    return QCoreApplication::translate("kk::online", text);
}

QString str(const QJsonObject& o, const char* key)
{
    return o.value(QLatin1String(key)).toString();
}

qint64 num(const QJsonObject& o, const char* key)
{
    const double d = o.value(QLatin1String(key)).toDouble();
    return d > 0 && d < 1e15 ? qint64(d) : 0;
}

int dim(const QJsonObject& o, const char* key)
{
    return int(std::min<qint64>(num(o, key), 100000));
}

/// Links that are only opened in the browser: http(s), upgraded to https.
QUrl pageUrl(QString text)
{
    if (text.startsWith(QLatin1String("//")))
        text.prepend(QLatin1String("https:"));
    QUrl url(text, QUrl::TolerantMode);
    if (url.scheme() == QLatin1String("http"))
        url.setScheme(QStringLiteral("https"));
    const bool ok = url.isValid() && url.scheme() == QLatin1String("https") && !url.host().isEmpty()
        && url.userName().isEmpty() && text.size() < 2000;
    return ok ? url : QUrl();
}

QString suffixOf(const QUrl& url)
{
    const QString name = url.fileName();
    const qsizetype dot = name.lastIndexOf(QLatin1Char('.'));
    return dot < 0 ? QString() : mediaExtension(name.mid(dot + 1));
}

/// The JSON object of an answer; @p page gets the error for anything else.
QJsonObject document(const QByteArray& json, SearchPage* page)
{
    QJsonParseError error;
    const QJsonDocument doc = QJsonDocument::fromJson(json, &error);
    if (error.error != QJsonParseError::NoError || !doc.isObject())
        page->error = tr("The service sent an answer Kinoklip could not read.");
    return doc.object();
}

Filter filter(const char* id, const QString& label, QVector<QPair<QString, QString>> options)
{
    options.prepend({QString(), tr("Any")});
    return {QLatin1String(id), label, options, {}};
}

/// Adds the chosen filter as @p parameter if its value is one the filter offers.
void addFilter(QUrlQuery& q, const Provider& p, const Query& query, const char* id,
    const char* parameter)
{
    const QString value = query.filters.value(QLatin1String(id));
    for (const Filter& f : p.filters(query.kind)) {
        if (f.id != QLatin1String(id))
            continue;
        for (const auto& option : f.options)
            if (option.first == value && !value.isEmpty())
                q.addQueryItem(QLatin1String(parameter), value);
    }
}

/// The user's words as a query value: QUrlQuery alone would let "+" mean a space.
void addText(QUrlQuery& q, const char* key, const QString& text)
{
    q.addQueryItem(QLatin1String(key),
        QString::fromLatin1(QUrl::toPercentEncoding(text.simplified().left(200))));
}

// ---- Wikimedia Commons ---------------------------------------------------------------

class Commons final : public Provider
{
public:
    QString id() const override { return QStringLiteral("commons"); }
    QString name() const override { return QStringLiteral("Wikimedia Commons"); }
    QUrl homepage() const override { return QUrl(QStringLiteral("https://commons.wikimedia.org")); }
    QVector<Kind> kinds() const override { return {Kind::Video, Kind::Photo, Kind::Audio, Kind::Vector}; }
    QString apiHost() const override { return QStringLiteral("commons.wikimedia.org"); }

    /// The values are search terms of Commons' own search.
    QVector<Filter> filters(Kind kind) const override
    {
        QVector<Filter> all {filter("licence", tr("Licence"),
            {{QStringLiteral("haswbstatement:P6216=Q19652"), tr("Public domain")},
                {QStringLiteral("haswbstatement:P275=Q6938433"), QStringLiteral("CC0")}})};
        if (kind == Kind::Photo)
            all << filter("type", tr("File type"),
                {{QStringLiteral("filemime:png"), QStringLiteral("PNG")},
                    {QStringLiteral("filemime:jpeg"), QStringLiteral("JPEG")}});
        return all;
    }

    QUrl searchUrl(const Query& query) const override
    {
        QString search = query.kind == Kind::Video ? QStringLiteral("filetype:video ")
            : query.kind == Kind::Audio            ? QStringLiteral("filetype:audio ")
            : query.kind == Kind::Vector           ? QStringLiteral("filemime:svg ")
                                                   : QStringLiteral("filetype:bitmap ");
        search += query.text.simplified().left(200);
        for (const Filter& offered : filters(query.kind)) {
            const QString chosen = query.filters.value(offered.id);
            for (const auto& option : offered.options)
                if (option.first == chosen && !chosen.isEmpty())
                    search += QLatin1Char(' ') + chosen;
        }
        QUrlQuery q;
        static const std::pair<const char*, const char*> fixed[] = {{"action", "query"},
            {"format", "json"}, {"formatversion", "2"}, {"generator", "search"},
            {"gsrnamespace", "6"}, {"prop", "videoinfo"}, {"viurlwidth", "320"}};
        for (const auto& [key, value] : fixed)
            q.addQueryItem(QLatin1String(key), QLatin1String(value));
        q.addQueryItem(QStringLiteral("viprop"),
            QStringLiteral("url|size|mime|mediatype|extmetadata|derivatives"));
        q.addQueryItem(QStringLiteral("gsrlimit"), QString::number(kPageSize));
        q.addQueryItem(
            QStringLiteral("gsroffset"), QString::number((std::max(1, query.page) - 1) * kPageSize));
        addText(q, "gsrsearch", search);
        QUrl url = apiUrl(QStringLiteral("/w/api.php"));
        url.setQuery(q);
        return url;
    }

    SearchPage parse(const QByteArray& json, const Query& query) const override
    {
        SearchPage page;
        const QJsonObject root = document(json, &page);
        const QJsonObject error = root.value(QLatin1String("error")).toObject();
        if (!error.isEmpty()) {
            page.busy = str(error, "code") == QLatin1String("cirrussearch-too-busy-error");
            page.error = page.busy
                ? tr("Wikimedia Commons search is busy. Try again in a moment.")
                : tr("Wikimedia Commons answered: %1").arg(plainText(str(error, "info")));
            return page;
        }
        page.hasMore = root.contains(QLatin1String("continue"));
        QVector<QPair<int, Result>> found;
        for (const QJsonValue& v :
            root.value(QLatin1String("query")).toObject().value(QLatin1String("pages")).toArray()) {
            const QJsonObject p = v.toObject();
            const QJsonObject i = p.value(QLatin1String("videoinfo")).toArray().at(0).toObject();
            const QJsonObject meta = i.value(QLatin1String("extmetadata")).toObject();
            auto value = [&meta](const char* key) {
                return str(meta.value(QLatin1String(key)).toObject(), "value");
            };
            Result r;
            r.provider = id();
            r.kind = query.kind;
            r.id = QString::number(num(p, "pageid"));
            r.downloadUrl = checkedUrl(str(i, "url"));
            r.extension = suffixOf(r.downloadUrl);
            if (r.downloadUrl.isEmpty() || r.extension.isEmpty())
                continue;
            r.title = plainText(value("ObjectName"));
            if (r.title.isEmpty()) {
                QString file = str(p, "title").section(QLatin1Char(':'), 1);
                r.title = plainText(file.left(file.lastIndexOf(QLatin1Char('.'))));
            }
            r.author = plainText(value("Artist"), 120);
            r.sourceUrl = pageUrl(str(i, "descriptionurl"));
            r.licence = plainText(value("LicenseShortName"), 60);
            r.licenceId = licenceIdFrom(
                value("License").isEmpty() ? r.licence : value("License"));
            r.licenceUrl = pageUrl(value("LicenseUrl"));
            r.thumbUrl = checkedUrl(str(i, "thumburl"));
            r.sizeBytes = num(i, "size");
            r.durationMs = qint64(
                std::clamp(i.value(QLatin1String("duration")).toDouble(), 0.0, 1e7) * 1000);
            r.width = dim(i, "width");
            r.height = dim(i, "height");
            // Preview: the smallest video transcode, or the MP3 of a sound.
            int smallest = 0;
            for (const QJsonValue& dv : i.value(QLatin1String("derivatives")).toArray()) {
                const QJsonObject d = dv.toObject();
                const QUrl src = checkedUrl(str(d, "src"));
                const bool better = query.kind == Kind::Audio
                    ? suffixOf(src) == QLatin1String("mp3")
                    : dim(d, "width") > 0 && (smallest == 0 || dim(d, "width") < smallest);
                if (!src.isEmpty() && better) {
                    r.previewUrl = src;
                    smallest = dim(d, "width");
                }
            }
            if (query.kind == Kind::Photo || query.kind == Kind::Vector) // of an SVG: a PNG
                r.previewUrl = r.thumbUrl;
            found.append({int(num(p, "index")), r});
            if (found.size() >= kMaxResults)
                break;
        }
        std::stable_sort(found.begin(), found.end(),
            [](const auto& a, const auto& b) { return a.first < b.first; });
        for (const auto& f : std::as_const(found))
            page.results.append(f.second);
        return page;
    }

protected:
    bool allowsHost(const QString& host) const override
    {
        return host == QLatin1String("commons.wikimedia.org")
            || host == QLatin1String("upload.wikimedia.org")
            || host == QLatin1String("thumb.wikimedia.org");
    }
};

// ---- Openverse -----------------------------------------------------------------------

class Openverse final : public Provider
{
public:
    QString id() const override { return QStringLiteral("openverse"); }
    QString name() const override { return QStringLiteral("Openverse"); }
    QUrl homepage() const override { return QUrl(QStringLiteral("https://openverse.org")); }
    QVector<Kind> kinds() const override { return {Kind::Photo, Kind::Audio}; }
    QString apiHost() const override { return QStringLiteral("api.openverse.org"); }

    QVector<Filter> filters(Kind kind) const override
    {
        QVector<Filter> all {filter("licence", tr("Licence"),
            {{QStringLiteral("commercial"), tr("Commercial use allowed")},
                {QStringLiteral("modification"), tr("Changes allowed")},
                {QStringLiteral("commercial,modification"), tr("Commercial use and changes")}})};
        if (kind == Kind::Photo)
            all << filter("orientation", tr("Orientation"),
                {{QStringLiteral("wide"), tr("Landscape")}, {QStringLiteral("tall"), tr("Portrait")},
                    {QStringLiteral("square"), tr("Square")}})
                << filter("type", tr("File type"),
                       {{QStringLiteral("png"), QStringLiteral("PNG")},
                           {QStringLiteral("jpg"), QStringLiteral("JPEG")}});
        else
            all << filter("length", tr("Length"),
                {{QStringLiteral("shortest"), tr("Under 30 seconds")},
                    {QStringLiteral("short"), tr("30 seconds to 2 minutes")},
                    {QStringLiteral("medium"), tr("2 to 10 minutes")},
                    {QStringLiteral("long"), tr("Over 10 minutes")}});
        return all;
    }

    QUrl searchUrl(const Query& query) const override
    {
        const bool audio = query.kind == Kind::Audio;
        QUrlQuery q;
        addText(q, "q", query.text);
        q.addQueryItem(QStringLiteral("page"), QString::number(std::max(1, query.page)));
        q.addQueryItem(QStringLiteral("page_size"), QString::number(kPageSize));
        // Only sources whose file hosts allowsHost() knows.
        q.addQueryItem(QStringLiteral("source"),
            audio ? QStringLiteral("jamendo,freesound,wikimedia_audio")
                  : QStringLiteral("flickr,wikimedia,rawpixel,stocksnap"));
        addFilter(q, *this, query, "licence", "license_type");
        addFilter(q, *this, query, audio ? "length" : "orientation",
            audio ? "length" : "aspect_ratio");
        addFilter(q, *this, query, "type", "extension");
        QUrl url = apiUrl(audio ? QStringLiteral("/v1/audio/") : QStringLiteral("/v1/images/"));
        url.setQuery(q);
        return url;
    }

    SearchPage parse(const QByteArray& json, const Query& query) const override
    {
        SearchPage page;
        const QJsonObject root = document(json, &page);
        if (!page.error.isEmpty())
            return page;
        if (!root.value(QLatin1String("results")).isArray()) {
            const QString detail = plainText(str(root, "detail"));
            page.error = detail.isEmpty() ? tr("The service sent an answer Kinoklip could not read.")
                                          : tr("Openverse answered: %1").arg(detail);
            return page;
        }
        page.hasMore = std::max(1, query.page) < num(root, "page_count");
        for (const QJsonValue& v : root.value(QLatin1String("results")).toArray()) {
            const QJsonObject o = v.toObject();
            Result r;
            r.provider = id();
            r.kind = query.kind;
            r.id = plainText(str(o, "id"));
            r.downloadUrl = checkedUrl(str(o, "url"));
            if (r.downloadUrl.isEmpty())
                continue;
            r.extension = mediaExtension(str(o, "filetype"));
            if (r.extension.isEmpty())
                r.extension = suffixOf(r.downloadUrl);
            if (r.extension.isEmpty()) // FFmpeg reads the content, not the name
                r.extension = query.kind == Kind::Audio ? QStringLiteral("mp3") : QStringLiteral("jpg");
            r.title = plainText(str(o, "title"));
            r.author = plainText(str(o, "creator"), 120);
            r.authorUrl = pageUrl(str(o, "creator_url"));
            r.sourceUrl = pageUrl(str(o, "foreign_landing_url"));
            const QString code = str(o, "license");
            r.licenceId = licenceIdFrom(code);
            const QString version = plainText(str(o, "license_version"), 10);
            r.licence = r.licenceId == QLatin1String("pd") ? tr("Public domain")
                : r.licenceId == QLatin1String("cc0")      ? QStringLiteral("CC0 1.0")
                : code.isEmpty()                           ? QString()
                    : plainText(QStringLiteral("CC ") + code.toUpper() + QLatin1Char(' ') + version, 60);
            r.licenceUrl = pageUrl(str(o, "license_url"));
            r.thumbUrl = checkedUrl(str(o, "thumbnail"));
            r.previewUrl = query.kind == Kind::Audio ? r.downloadUrl : r.thumbUrl;
            r.durationMs = num(o, "duration");
            r.width = dim(o, "width");
            r.height = dim(o, "height");
            page.results.append(r);
            if (page.results.size() >= kMaxResults)
                break;
        }
        return page;
    }

protected:
    bool allowsHost(const QString& host) const override
    {
        static const QStringList hosts {"api.openverse.org", "live.staticflickr.com",
            "upload.wikimedia.org", "thumb.wikimedia.org", "images.rawpixel.com",
            "cdn.stocksnap.io", "cdn.freesound.org"};
        // Jamendo serves its downloads from several of its own host names.
        return hosts.contains(host) || host.endsWith(QLatin1String(".jamendo.com"));
    }
};

// ---- Pexels --------------------------------------------------------------------------

class Pexels final : public Provider
{
public:
    QString id() const override { return QStringLiteral("pexels"); }
    QString name() const override { return QStringLiteral("Pexels"); }
    QUrl homepage() const override { return QUrl(QStringLiteral("https://www.pexels.com")); }
    QVector<Kind> kinds() const override { return {Kind::Video, Kind::Photo}; }
    QString apiHost() const override { return QStringLiteral("api.pexels.com"); }
    bool needsKey() const override { return true; }

    QVector<Filter> filters(Kind) const override
    {
        return {filter("orientation", tr("Orientation"),
                    {{QStringLiteral("landscape"), tr("Landscape")},
                        {QStringLiteral("portrait"), tr("Portrait")},
                        {QStringLiteral("square"), tr("Square")}}),
            filter("size", tr("Size"),
                {{QStringLiteral("large"), tr("Large")}, {QStringLiteral("medium"), tr("Medium")},
                    {QStringLiteral("small"), tr("Small")}})};
    }

    QUrl searchUrl(const Query& query) const override
    {
        QUrlQuery q;
        addText(q, "query", query.text);
        q.addQueryItem(QStringLiteral("page"), QString::number(std::max(1, query.page)));
        q.addQueryItem(QStringLiteral("per_page"), QString::number(kPageSize));
        addFilter(q, *this, query, "orientation", "orientation");
        addFilter(q, *this, query, "size", "size");
        QUrl url = apiUrl(query.kind == Kind::Video ? QStringLiteral("/v1/videos/search")
                                                    : QStringLiteral("/v1/search"));
        url.setQuery(q);
        return url;
    }

    SearchPage parse(const QByteArray& json, const Query& query) const override
    {
        SearchPage page;
        const QJsonObject root = document(json, &page);
        const bool video = query.kind == Kind::Video;
        const QJsonValue list = root.value(QLatin1String(video ? "videos" : "photos"));
        if (page.error.isEmpty() && !list.isArray())
            page.error = tr("The service sent an answer Kinoklip could not read.");
        if (!page.error.isEmpty())
            return page;
        page.hasMore = !str(root, "next_page").isEmpty();
        for (const QJsonValue& v : list.toArray()) {
            const QJsonObject o = v.toObject();
            Result r;
            r.provider = id();
            r.kind = query.kind;
            r.id = QString::number(num(o, "id"));
            r.width = dim(o, "width");
            r.height = dim(o, "height");
            r.sourceUrl = pageUrl(str(o, "url"));
            r.licenceId = QStringLiteral("pexels");
            r.licence = tr("Pexels License");
            r.licenceUrl = QUrl(QStringLiteral("https://www.pexels.com/license/"));
            if (video) {
                const QJsonObject user = o.value(QLatin1String("user")).toObject();
                r.author = plainText(str(user, "name"), 120);
                r.authorUrl = pageUrl(str(user, "url"));
                r.title = tr("Pexels video %1").arg(r.id);
                r.thumbUrl = checkedUrl(str(o, "image"));
                r.durationMs = std::min<qint64>(num(o, "duration"), 10000000) * 1000;
                // The largest MP4 up to 4K is downloaded, the smallest one previews.
                int best = 0;
                int smallest = 0;
                for (const QJsonValue& fv : o.value(QLatin1String("video_files")).toArray()) {
                    const QJsonObject f = fv.toObject();
                    const QUrl link = checkedUrl(str(f, "link"));
                    const int w = std::max(1, dim(f, "width"));
                    if (link.isEmpty() || str(f, "file_type") != QLatin1String("video/mp4"))
                        continue;
                    if (std::max(w, dim(f, "height")) <= 4096 && w > best) {
                        best = w;
                        r.downloadUrl = link;
                        r.width = w;
                        r.height = dim(f, "height");
                        r.sizeBytes = 0;
                    }
                    if (smallest == 0 || w < smallest) {
                        smallest = w;
                        r.previewUrl = link;
                    }
                }
                r.extension = QStringLiteral("mp4");
            } else {
                const QJsonObject src = o.value(QLatin1String("src")).toObject();
                r.author = plainText(str(o, "photographer"), 120);
                r.authorUrl = pageUrl(str(o, "photographer_url"));
                r.title = plainText(str(o, "alt"));
                if (r.title.isEmpty())
                    r.title = tr("Pexels photo %1").arg(r.id);
                r.downloadUrl = checkedUrl(str(src, "original"));
                r.thumbUrl = checkedUrl(str(src, "medium"));
                r.previewUrl = checkedUrl(str(src, "large"));
                r.extension = suffixOf(r.downloadUrl);
                if (r.extension.isEmpty())
                    r.extension = QStringLiteral("jpg");
            }
            if (r.downloadUrl.isEmpty())
                continue;
            page.results.append(r);
            if (page.results.size() >= kMaxResults)
                break;
        }
        return page;
    }

protected:
    bool allowsHost(const QString& host) const override
    {
        return host == QLatin1String("api.pexels.com") || host == QLatin1String("images.pexels.com")
            || host == QLatin1String("videos.pexels.com");
    }
};

// ---- Iconify -------------------------------------------------------------------------

/// Icons and logos of about 300 open icon sets, as SVG. An answer is a list of "set:icon" names
/// and the sets' authors and licences; the files' addresses follow from the names.
class Iconify final : public Provider
{
public:
    QString id() const override { return QStringLiteral("iconify"); }
    QString name() const override { return QStringLiteral("Iconify"); }
    QUrl homepage() const override { return QUrl(QStringLiteral("https://iconify.design")); }
    QVector<Kind> kinds() const override { return {Kind::Vector}; }
    QString apiHost() const override { return QStringLiteral("api.iconify.design"); }

    QVector<Filter> filters(Kind) const override
    {
        // Icons of one colour are made in this one; logos in several colours keep theirs.
        const QString white = tr("One-color icons: White");
        return {{QStringLiteral("color"), tr("Color of one-color icons"),
            {{QString(), white}, {QStringLiteral("black"), tr("One-color icons: Black")}}, white}};
    }

    QUrl searchUrl(const Query& query) const override
    {
        // "limit" is where the answer ends, counted from the first icon, not its length.
        const int page = std::clamp(query.page, 1, kMaxPage);
        QUrlQuery q;
        addText(q, "query", query.text);
        q.addQueryItem(QStringLiteral("limit"), QString::number(page * kIcons));
        q.addQueryItem(QStringLiteral("start"), QString::number((page - 1) * kIcons));
        QUrl url = apiUrl(QStringLiteral("/search"));
        url.setQuery(q);
        return url;
    }

    SearchPage parse(const QByteArray& json, const Query& query) const override
    {
        SearchPage page;
        const QJsonObject root = document(json, &page);
        const QJsonValue icons = root.value(QLatin1String("icons"));
        if (page.error.isEmpty() && !icons.isArray())
            page.error = tr("The service sent an answer Kinoklip could not read.");
        if (!page.error.isEmpty())
            return page;
        const int number = std::clamp(query.page, 1, kMaxPage);
        page.hasMore = number < kMaxPage && num(root, "total") >= qint64(number) * kIcons;
        const QString color = query.filters.value(QStringLiteral("color")) == QLatin1String("black")
            ? QStringLiteral("%23000000")
            : QStringLiteral("%23ffffff");
        static const QRegularExpression valid(
            QStringLiteral("^([a-z0-9]+(?:-[a-z0-9]+)*):([a-z0-9]+(?:-[a-z0-9]+)*)$"));
        const QJsonObject sets = root.value(QLatin1String("collections")).toObject();
        for (const QJsonValue& v : icons.toArray()) {
            const QRegularExpressionMatch match = valid.match(v.toString().left(200));
            if (!match.hasMatch())
                continue;
            const QString set = match.captured(1);
            const QString icon = match.captured(2);
            const QJsonObject about = sets.value(set).toObject();
            const QJsonObject author = about.value(QLatin1String("author")).toObject();
            const QJsonObject licence = about.value(QLatin1String("license")).toObject();
            auto file = [&](int height) {
                QUrl url = apiUrl(QStringLiteral("/%1/%2.svg").arg(set, icon));
                url.setQuery(QStringLiteral("height=%1&color=%2").arg(height).arg(color));
                return url;
            };
            Result r;
            r.provider = id();
            r.kind = Kind::Vector;
            r.id = set + QLatin1Char(':') + icon;
            r.title = QString(icon).replace(QLatin1Char('-'), QLatin1Char(' '));
            const QString setName = plainText(str(about, "name"), 60);
            r.author = plainText(str(author, "name"), 60);
            if (!setName.isEmpty() && setName != r.author)
                r.author = r.author.isEmpty() ? setName
                                              : QStringLiteral("%1 (%2)").arg(r.author, setName);
            r.authorUrl = pageUrl(str(author, "url"));
            r.sourceUrl = QUrl(QStringLiteral("https://icon-sets.iconify.design/%1/%2/").arg(set, icon));
            const QString spdx = str(licence, "spdx");
            r.licence = plainText(str(licence, "title"), 60);
            r.licenceId = licenceIdFrom(spdx.isEmpty() ? r.licence : spdx);
            r.licenceUrl = pageUrl(str(licence, "url"));
            r.thumbUrl = file(128);
            r.previewUrl = r.thumbUrl;
            r.downloadUrl = file(1024);
            r.extension = QStringLiteral("svg");
            page.results.append(r);
            if (page.results.size() >= kMaxResults)
                break;
        }
        return page;
    }

protected:
    bool allowsHost(const QString& host) const override { return host == apiHost(); }

private:
    static constexpr int kIcons = 64; ///< per page (the service's own default)
    static constexpr int kMaxPage = 15; ///< the service gives at most 999 results
};

} // namespace

bool Provider::allows(const QUrl& url) const
{
    if (!url.isValid() || !url.userName().isEmpty() || !url.password().isEmpty())
        return false;
    const QUrl& test = testServer();
    if (!test.isEmpty())
        return url.scheme() == test.scheme() && url.host() == test.host() && url.port() == test.port();
    return url.scheme() == QLatin1String("https") && url.port() == -1
        && allowsHost(url.host().toLower());
}

QUrl Provider::checkedUrl(const QString& text) const
{
    if (text.size() > 2000)
        return {};
    const QUrl url(text, QUrl::TolerantMode);
    return allows(url) ? url : QUrl();
}

QUrl Provider::apiUrl(const QString& path) const
{
    QUrl url = testServer();
    if (url.isEmpty()) {
        url.setScheme(QStringLiteral("https"));
        url.setHost(apiHost());
    }
    url.setPath(path);
    return url;
}

const QVector<const Provider*>& providers()
{
    static const Commons commons;
    static const Openverse openverse;
    static const Pexels pexels;
    static const Iconify iconify; // first: what the SVG tab, its only one, starts with
    static const QVector<const Provider*> all {&iconify, &commons, &openverse, &pexels};
    return all;
}

const Provider* provider(const QString& id)
{
    for (const Provider* p : providers())
        if (p->id() == id)
            return p;
    return nullptr;
}

void setTestServer(const QUrl& base)
{
    testServer() = base;
}

} // namespace kk::online
