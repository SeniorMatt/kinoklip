// SPDX-License-Identifier: GPL-3.0-or-later
#include "online/OnlineMedia.h"

#include "online/OnlineProvider.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QTextDocumentFragment>

#include <algorithm>

namespace kk::online {

namespace {

QString tr(const char* text)
{
    return QCoreApplication::translate("kk::online", text);
}

QUrl webUrl(const QString& text)
{
    QUrl url(text, QUrl::StrictMode);
    if (url.scheme() == QLatin1String("http"))
        url.setScheme(QStringLiteral("https"));
    const bool ok = url.isValid() && url.scheme() == QLatin1String("https") && !url.host().isEmpty()
        && url.userName().isEmpty() && text.size() < 2000;
    return ok ? url : QUrl();
}

} // namespace

OnlineCredit Result::credit(const QDateTime& when) const
{
    OnlineCredit c;
    c.service = provider;
    c.title = title;
    c.author = author;
    c.authorUrl = authorUrl.toString(QUrl::FullyEncoded);
    c.sourceUrl = sourceUrl.toString(QUrl::FullyEncoded);
    c.licenceId = licenceId;
    c.licence = licence;
    c.licenceUrl = licenceUrl.toString(QUrl::FullyEncoded);
    c.downloadedMs = when.toMSecsSinceEpoch();
    return c;
}

QByteArray Result::toJson() const
{
    auto url = [](const QUrl& u) { return u.toString(QUrl::FullyEncoded); };
    const QJsonObject o {{"provider", provider}, {"kind", int(kind)}, {"id", id},
        {"title", title}, {"author", author}, {"authorUrl", url(authorUrl)},
        {"sourceUrl", url(sourceUrl)}, {"licenceId", licenceId}, {"licence", licence},
        {"licenceUrl", url(licenceUrl)}, {"thumbUrl", url(thumbUrl)},
        {"downloadUrl", url(downloadUrl)}, {"extension", extension}, {"size", sizeBytes},
        {"duration", durationMs}, {"width", width}, {"height", height}};
    return QJsonDocument(o).toJson(QJsonDocument::Compact);
}

bool Result::fromJson(const QByteArray& json, Result* out)
{
    if (json.size() > 64 * 1024)
        return false;
    const QJsonObject o = QJsonDocument::fromJson(json).object();
    auto text = [&o](const char* key) { return o.value(QLatin1String(key)).toString(); };
    Result r;
    r.provider = text("provider");
    const Provider* service = online::provider(r.provider);
    const int kind = o.value(QLatin1String("kind")).toInt(-1);
    if (!service || kind < 0 || kind > int(Kind::Vector))
        return false;
    r.kind = Kind(kind);
    r.id = plainText(text("id"));
    r.title = plainText(text("title"));
    r.author = plainText(text("author"));
    r.authorUrl = webUrl(text("authorUrl"));
    r.sourceUrl = webUrl(text("sourceUrl"));
    r.licenceId = licenceIdFrom(text("licenceId"));
    r.licence = plainText(text("licence"), 60);
    r.licenceUrl = webUrl(text("licenceUrl"));
    r.thumbUrl = service->checkedUrl(text("thumbUrl"));
    r.downloadUrl = service->checkedUrl(text("downloadUrl"));
    r.extension = mediaExtension(text("extension"));
    r.sizeBytes = std::max<qint64>(0, o.value(QLatin1String("size")).toInteger());
    r.durationMs = std::max<qint64>(0, o.value(QLatin1String("duration")).toInteger());
    r.width = o.value(QLatin1String("width")).toInt();
    r.height = o.value(QLatin1String("height")).toInt();
    if (r.downloadUrl.isEmpty() || r.extension.isEmpty())
        return false;
    *out = r;
    return true;
}

QString licenceIdFrom(const QString& text)
{
    QString id = text.trimmed().toLower().left(60);
    id.replace(QLatin1Char(' '), QLatin1Char('-'));
    id.replace(QLatin1Char('_'), QLatin1Char('-'));
    if (id == QLatin1String("pexels") || id == QLatin1String("open"))
        return id;
    // Icon sets use free software licences: commercial use and changes are allowed.
    static const QStringList software {"mit", "apache", "isc", "ofl", "bsd", "mpl", "unlicense"};
    if (software.contains(id.section(QLatin1Char('-'), 0, 0)))
        return QStringLiteral("open");
    if (id.startsWith(QLatin1String("cc0")) || id == QLatin1String("zero"))
        return QStringLiteral("cc0");
    if (id == QLatin1String("pdm") || id.startsWith(QLatin1String("pd"))
        || id.startsWith(QLatin1String("public-domain")))
        return QStringLiteral("pd");
    if (id.startsWith(QLatin1String("gfdl")))
        return QStringLiteral("gfdl");
    if (id.startsWith(QLatin1String("cc-")))
        id = id.mid(3);
    // "by-nc-sa-3.0-de" -> "cc-by-nc-sa"
    QStringList parts;
    for (const QString& part : id.split(QLatin1Char('-'))) {
        if (part == QLatin1String("by") || part == QLatin1String("sa") || part == QLatin1String("nc")
            || part == QLatin1String("nd"))
            parts << part;
        else
            break;
    }
    if (parts.value(0) == QLatin1String("by"))
        return QStringLiteral("cc-") + parts.join(QLatin1Char('-'));
    // "sampling+", "nc-sampling+" and anything unheard of.
    return id.startsWith(QLatin1String("nc-")) ? QStringLiteral("other-nc")
        : id.isEmpty()                         ? QString()
                                               : QStringLiteral("other");
}

QString plainText(const QString& text, int maxLength)
{
    QString s = text.left(4000);
    if (s.contains(QLatin1Char('<')) || s.contains(QLatin1Char('&')))
        s = QTextDocumentFragment::fromHtml(s).toPlainText();
    for (QChar& c : s) {
        if (c.category() == QChar::Other_Control || c.category() == QChar::Other_Format
            || c.category() == QChar::Separator_Line || c.category() == QChar::Separator_Paragraph
            || c == QChar::ObjectReplacementCharacter)
            c = QLatin1Char(' ');
    }
    s = s.simplified();
    if (s.size() > maxLength)
        s = s.left(maxLength - 1) + QChar(0x2026);
    return s;
}

QString creditLine(const OnlineCredit& c)
{
    const QString title = c.title.isEmpty() ? tr("Untitled") : c.title;
    const QString author = c.author.isEmpty() ? tr("unknown author") : c.author;
    // Pexels asks for the photographer's name and a link to Pexels.
    if (c.licenceId == QLatin1String("pexels"))
        return tr("\"%1\" by %2 on Pexels: %3").arg(title, author, c.sourceUrl);
    // Creative Commons: title, author, source, licence and its link ("TASL").
    QString line = tr("\"%1\" by %2 (%3)").arg(title, author, c.sourceUrl);
    const QString licence = c.licence.isEmpty() ? tr("licence not stated") : c.licence;
    if (c.licenceId == QLatin1String("pd"))
        line += QStringLiteral(", ") + tr("public domain");
    else
        line += QStringLiteral(", ") + tr("licensed under %1").arg(licence);
    if (!c.licenceUrl.isEmpty())
        line += QStringLiteral(" (%1)").arg(c.licenceUrl);
    return line;
}

QString creditsText(const QVector<OnlineCredit>& credits)
{
    QStringList lines;
    bool adapted = false;
    for (const OnlineCredit& c : credits) {
        const QString line = creditLine(c);
        if (!lines.contains(line))
            lines << line;
        adapted = adapted || c.licenceId.startsWith(QLatin1String("cc-by"));
    }
    // CC BY 4.0 section 3(a)(1)(B): say that the work was changed.
    if (adapted)
        lines << tr("The works above may have been edited (cut, cropped or otherwise changed).");
    return lines.join(QLatin1Char('\n'));
}

QStringList licenceWarnings(const OnlineCredit& c)
{
    QStringList warnings;
    if (!c.commercialAllowed())
        warnings << tr("The licence does not allow commercial use.");
    if (!c.changesAllowed())
        warnings << tr("The licence does not allow changes: do not publish an edited version.");
    if (c.licenceId.isEmpty() || c.licenceId.startsWith(QLatin1String("other")))
        warnings << tr("Check the licence on the source page before using this file.");
    return warnings;
}

QString mediaExtension(const QString& candidate)
{
    QString e = candidate.toLower();
    if (e.startsWith(QLatin1Char('.')))
        e = e.mid(1);
    if (e == QLatin1String("mp32"))
        e = QStringLiteral("mp3"); // Jamendo's name for its MP3 downloads
    static const QStringList known {"mp4", "m4v", "mov", "webm", "ogv", "mkv", "mpg", "mpeg",
        "ogg", "oga", "opus", "mp3", "wav", "flac", "m4a", "aac", "mid", "jpg", "jpeg", "png",
        "gif", "tif", "tiff", "webp", "svg"};
    return known.contains(e) && e != QLatin1String("mid") ? e : QString();
}

QString safeFileName(
    const QString& title, const QString& provider, const QString& uniqueKey, const QString& extension)
{
    QString base;
    for (const QChar c : title.left(80)) {
        if (c.isLetterOrNumber() || c.isMark() || QStringLiteral(" -_,'()").contains(c))
            base += c;
        else
            base += QLatin1Char(' ');
    }
    base = base.simplified();
    while (base.startsWith(QLatin1Char('-')) || base.startsWith(QLatin1Char(' ')))
        base.remove(0, 1);
    // A UTF-8 name is at most 255 bytes on Linux filesystems.
    while (base.toUtf8().size() > 150)
        base.chop(1);
    static const QRegularExpression reserved(
        QStringLiteral("^(con|prn|aux|nul|com[0-9]|lpt[0-9])$"),
        QRegularExpression::CaseInsensitiveOption);
    if (base.isEmpty())
        base = QStringLiteral("media");
    else if (reserved.match(base).hasMatch())
        base.prepend(QLatin1Char('_'));
    QString service;
    for (const QChar c : provider)
        if (c.isLetterOrNumber())
            service += c;
    const QString hash = QString::fromLatin1(
        QCryptographicHash::hash(uniqueKey.toUtf8(), QCryptographicHash::Sha1).toHex().left(8));
    const QString ext = mediaExtension(extension);
    return QStringLiteral("%1 (%2 %3).%4")
        .arg(base, service, hash, ext.isEmpty() ? QStringLiteral("bin") : ext);
}

} // namespace kk::online
