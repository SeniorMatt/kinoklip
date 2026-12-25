// SPDX-License-Identifier: GPL-3.0-or-later
#include "media/AscMhl.h"

#include <QCoreApplication>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QMap>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSysInfo>
#include <QTimeZone>
#include <QXmlStreamReader>
#include <QXmlStreamWriter>

#include <algorithm>

namespace kk::mhl {

namespace {

const QString kFolder = QStringLiteral("ascmhl");
const QString kChain = QStringLiteral("ascmhl_chain.xml");
const QString kNamespace = QStringLiteral("urn:ASC:MHL:v2.0");
const QString kChainNamespace = QStringLiteral("urn:ASC:MHL:DIRECTORY:v2.0");
/// The order of the schema.
const QStringList kFormats {QStringLiteral("c4"), QStringLiteral("md5"), QStringLiteral("sha1"),
    QStringLiteral("xxh128"), QStringLiteral("xxh3"), QStringLiteral("xxh64")};

QString isoTime(const QDateTime& t)
{
    return t.toUTC().toString(QStringLiteral("yyyy-MM-ddTHH:mm:ss+00:00"));
}

/// Paths come from a file somebody else wrote: they must stay inside the folder.
bool safeRelative(const QString& path)
{
    if (path.isEmpty() || QDir::isAbsolutePath(path))
        return false;
    const QString clean = QDir::cleanPath(path);
    return clean != QLatin1String("..") && !clean.startsWith(QLatin1String("../"));
}

struct Link
{
    int number = 0;
    QString file;
    QString c4;
};

QList<Link> readChain(const QString& path, QString* error)
{
    QList<Link> links;
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        *error = QStringLiteral("%1 is missing or cannot be read").arg(kChain);
        return links;
    }
    QXmlStreamReader xml(&f);
    while (!xml.atEnd()) {
        if (xml.readNext() != QXmlStreamReader::StartElement)
            continue;
        if (xml.name() == QLatin1String("hashlist"))
            links.append(
                {xml.attributes().value(QLatin1String("sequencenr")).toInt(), {}, {}});
        else if (xml.name() == QLatin1String("path") && !links.isEmpty())
            links.last().file = xml.readElementText();
        else if (xml.name() == QLatin1String("c4") && !links.isEmpty())
            links.last().c4 = xml.readElementText().trimmed();
    }
    if (xml.hasError())
        *error = QStringLiteral("%1: %2").arg(kChain, xml.errorString());
    std::sort(links.begin(), links.end(),
        [](const Link& a, const Link& b) { return a.number < b.number; });
    return links;
}

bool readManifest(const QByteArray& data, History& history, QString* error)
{
    QXmlStreamReader xml(data);
    QStringList ignore;
    Entry entry;
    bool inHash = false;
    while (!xml.atEnd()) {
        const auto token = xml.readNext();
        const auto name = xml.name();
        if (token == QXmlStreamReader::StartElement) {
            // Directory hashes and references are optional parts that are not checked.
            if (name == QLatin1String("directoryhash") || name == QLatin1String("roothash")
                || name == QLatin1String("metadata") || name == QLatin1String("references")) {
                xml.skipCurrentElement();
            } else if (name == QLatin1String("pattern")) {
                ignore << xml.readElementText();
            } else if (name == QLatin1String("hash")) {
                entry = {};
                inHash = true;
            } else if (inHash && name == QLatin1String("path")) {
                const auto a = xml.attributes();
                entry.size = a.value(QLatin1String("size")).toLongLong();
                entry.modified = QDateTime::fromString(
                    a.value(QLatin1String("lastmodificationdate")).toString(), Qt::ISODate);
                entry.path = xml.readElementText();
            } else if (inHash && name == QLatin1String("previousPath")) {
                entry.previousPath = xml.readElementText();
            } else if (inHash && kFormats.contains(name.toString())) {
                HashValue value;
                value.format = name.toString();
                value.action = xml.attributes().value(QLatin1String("action")).toString();
                value.value = xml.readElementText().trimmed();
                entry.hashes << value;
            }
        } else if (token == QXmlStreamReader::EndElement && name == QLatin1String("hash")) {
            inHash = false;
            if (safeRelative(entry.path)
                && (entry.previousPath.isEmpty() || safeRelative(entry.previousPath)))
                history.entries << entry;
            else
                history.errors << QStringLiteral("unsafe path in a manifest: %1").arg(entry.path);
        }
    }
    if (xml.hasError()) {
        *error = xml.errorString();
        return false;
    }
    history.ignore = ignore;
    return true;
}

/// Regular files under @p folder, relative, sorted; sub-folders with a history of their own are
/// listed in @p nested instead of being entered.
void listFiles(const QString& folder, const QString& under, const QStringList& ignore,
    QStringList& files, QStringList* nested)
{
    const QDir dir(under.isEmpty() ? folder : folder + QLatin1Char('/') + under);
    const auto entries = dir.entryInfoList(
        QDir::Files | QDir::Dirs | QDir::Hidden | QDir::NoDotAndDotDot | QDir::NoSymLinks,
        QDir::Name);
    for (const QFileInfo& info : entries) {
        const QString relative
            = under.isEmpty() ? info.fileName() : under + QLatin1Char('/') + info.fileName();
        if (isIgnored(relative, ignore))
            continue;
        if (!info.isDir())
            files << relative;
        else if (nested && hasHistory(info.absoluteFilePath()))
            *nested << relative;
        else
            listFiles(folder, relative, ignore, files, nested);
    }
}

/// The two hashes of a folder: of its children's content hashes, and of (name + hash) of each.
struct FolderHash
{
    QString content;
    QString structure;
};

QString hashOfList(clone::Checksum type, QStringList texts)
{
    texts.sort();
    clone::Hasher h(type);
    for (const QString& text : std::as_const(texts)) {
        const QByteArray bytes = clone::digestBytes(type, text);
        h.add(bytes.constData(), bytes.size());
    }
    return h.text();
}

/// The hashes of every folder of @p files ("" is the root); @p files maps a path to its hash.
QMap<QString, FolderHash> folderHashes(clone::Checksum type, const QMap<QString, QString>& files)
{
    struct Children
    {
        QStringList content;
        QStringList structure;
    };
    QMap<QString, Children> folders;
    folders[QString()];
    auto parentOf = [](const QString& path) {
        const qsizetype slash = path.lastIndexOf(QLatin1Char('/'));
        return slash < 0 ? QString() : path.left(slash);
    };
    auto child = [&](const QString& path, const QString& content, const QString& structure) {
        const QByteArray bytes = path.section(QLatin1Char('/'), -1).toUtf8()
            + clone::digestBytes(type, structure);
        clone::Hasher h(type);
        h.add(bytes.constData(), bytes.size());
        Children& parent = folders[parentOf(path)];
        parent.content << content;
        parent.structure << h.text();
    };
    for (auto it = files.cbegin(); it != files.cend(); ++it) {
        for (QString folder = parentOf(it.key()); !folder.isEmpty(); folder = parentOf(folder))
            folders[folder];
        child(it.key(), it.value(), it.value());
    }
    QStringList paths = folders.keys();
    // The deepest first: a folder's hashes are its parent's children.
    std::sort(paths.begin(), paths.end(), [](const QString& a, const QString& b) {
        const auto depth = [](const QString& p) {
            return p.isEmpty() ? 0 : p.count(QLatin1Char('/')) + 1;
        };
        return depth(a) > depth(b);
    });
    QMap<QString, FolderHash> out;
    for (const QString& path : std::as_const(paths)) {
        const Children c = folders.value(path);
        const FolderHash hash {hashOfList(type, c.content), hashOfList(type, c.structure)};
        out.insert(path, hash);
        if (!path.isEmpty())
            child(path, hash.content, hash.structure);
    }
    return out;
}

} // namespace

bool hasHistory(const QString& folder)
{
    return QFileInfo(folder + QLatin1Char('/') + kFolder).isDir();
}

bool isIgnored(const QString& relative, const QStringList& patterns)
{
    const QStringList parts = relative.split(QLatin1Char('/'));
    if (parts.contains(kFolder) || parts.last() == QLatin1String(".DS_Store"))
        return true;
    for (QString pattern : patterns) {
        while (pattern.endsWith(QLatin1Char('/')))
            pattern.chop(1);
        if (pattern.isEmpty())
            continue;
        const QRegularExpression re = QRegularExpression::fromWildcard(
            pattern, Qt::CaseSensitive, QRegularExpression::DefaultWildcardConversion);
        if (pattern.contains(QLatin1Char('/'))) {
            if (re.match(relative).hasMatch())
                return true;
            continue;
        }
        for (const QString& part : parts)
            if (re.match(part).hasMatch())
                return true;
    }
    return false;
}

History load(const QString& folder)
{
    History history;
    const QDir dir(folder + QLatin1Char('/') + kFolder);
    if (!dir.exists())
        return history;
    QString error;
    const QList<Link> links = readChain(dir.filePath(kChain), &error);
    if (!error.isEmpty())
        history.errors << error;
    QStringList listed;
    for (const Link& link : links) {
        listed << link.file;
        // A manifest is a file next to the chain, never a path somewhere else.
        if (link.file != QFileInfo(link.file).fileName()) {
            history.errors << QStringLiteral("unsafe manifest name: %1").arg(link.file);
            continue;
        }
        QFile f(dir.filePath(link.file));
        if (!f.open(QIODevice::ReadOnly)) {
            history.errors << QStringLiteral("manifest is missing: %1").arg(link.file);
            continue;
        }
        const QByteArray data = f.readAll();
        clone::Hasher c4(clone::Checksum::C4);
        c4.add(data.constData(), data.size());
        if (c4.text() != link.c4)
            history.errors << QStringLiteral("manifest was changed: %1").arg(link.file);
        if (!readManifest(data, history, &error))
            history.errors << QStringLiteral("%1: %2").arg(link.file, error);
        ++history.generations;
    }
    const QStringList present = dir.entryList({QStringLiteral("*.mhl")}, QDir::Files, QDir::Name);
    for (const QString& file : present)
        if (!listed.contains(file) && !file.startsWith(QLatin1String("._")))
            history.errors << QStringLiteral("manifest is not in the chain: %1").arg(file);
    return history;
}

QList<Entry> History::expected() const
{
    QMap<QString, Entry> files;
    for (const Entry& e : entries) {
        if (!e.previousPath.isEmpty() && files.contains(e.previousPath)) {
            Entry old = files.take(e.previousPath);
            old.path = e.path;
            files.insert(e.path, old);
        }
        auto it = files.find(e.path);
        if (it == files.end()) {
            Entry fresh = e;
            fresh.hashes.clear();
            it = files.insert(e.path, fresh);
        }
        for (const HashValue& h : e.hashes) {
            if (h.action == QLatin1String("failed"))
                continue;
            const bool known = std::any_of(it->hashes.cbegin(), it->hashes.cend(),
                [&h](const HashValue& k) { return k.format == h.format; });
            if (!known)
                it->hashes << h;
        }
    }
    return files.values();
}

bool writeGeneration(const QString& folder, const QList<Entry>& entries, const QString& process,
    QString* error, bool directoryHashes)
{
    auto fail = [error](const QString& text) {
        if (error)
            *error = text;
        return false;
    };
    const QDir dir(folder + QLatin1Char('/') + kFolder);
    QList<Link> links;
    if (dir.exists(kChain)) {
        QString problem;
        links = readChain(dir.filePath(kChain), &problem);
        if (!problem.isEmpty())
            return fail(problem);
    }
    if (!QDir().mkpath(dir.path()))
        return fail(QStringLiteral("cannot create %1").arg(dir.path()));
    const int number = links.isEmpty() ? 1 : links.last().number + 1;
    const QDateTime now = QDateTime::currentDateTimeUtc();
    const QString name = QStringLiteral("%1_%2_%3Z.mhl")
                             .arg(number, 4, 10, QLatin1Char('0'))
                             .arg(QDir(folder).dirName(),
                                 now.toString(QStringLiteral("yyyy-MM-dd_HHmmss")));

    QByteArray data;
    QXmlStreamWriter xml(&data);
    xml.setAutoFormatting(true);
    xml.setAutoFormattingIndent(2);
    xml.writeStartDocument();
    xml.writeStartElement(QStringLiteral("hashlist"));
    xml.writeAttribute(QStringLiteral("version"), QStringLiteral("2.0"));
    xml.writeDefaultNamespace(kNamespace);
    xml.writeStartElement(QStringLiteral("creatorinfo"));
    xml.writeTextElement(QStringLiteral("creationdate"), isoTime(now));
    xml.writeTextElement(QStringLiteral("hostname"), QSysInfo::machineHostName());
    xml.writeStartElement(QStringLiteral("tool"));
    const QString version = QCoreApplication::applicationVersion();
    xml.writeAttribute(
        QStringLiteral("version"), version.isEmpty() ? QStringLiteral("0") : version);
    xml.writeCharacters(QStringLiteral("Kinoklip"));
    xml.writeEndElement();
    xml.writeEndElement();
    xml.writeStartElement(QStringLiteral("processinfo"));
    xml.writeTextElement(QStringLiteral("process"), process);
    // Folder hashes, one set per checksum type that every file has.
    QMap<QString, QMap<QString, FolderHash>> folders; // type name (schema order by name) -> folders
    if (directoryHashes && !entries.isEmpty()) {
        for (const QString& format : kFormats) {
            clone::Checksum type {};
            if (!clone::parseChecksum(format, type))
                continue;
            QMap<QString, QString> files;
            for (const Entry& e : entries)
                for (const HashValue& h : e.hashes)
                    if (h.format == format)
                        files.insert(e.path, h.value);
            if (files.size() == entries.size())
                folders.insert(format, folderHashes(type, files));
        }
    }
    auto writeFolder = [&](const QString& path) {
        for (const char* part : {"content", "structure"}) {
            xml.writeStartElement(QLatin1String(part));
            for (const QString& format : kFormats) {
                if (!folders.contains(format))
                    continue;
                const FolderHash hash = folders.value(format).value(path);
                xml.writeStartElement(format);
                xml.writeAttribute(QStringLiteral("hashdate"), isoTime(now));
                xml.writeCharacters(
                    qstrcmp(part, "content") == 0 ? hash.content : hash.structure);
                xml.writeEndElement();
            }
            xml.writeEndElement();
        }
    };
    if (!folders.isEmpty()) {
        xml.writeStartElement(QStringLiteral("roothash"));
        writeFolder(QString());
        xml.writeEndElement();
    }
    xml.writeStartElement(QStringLiteral("ignore"));
    for (const char* pattern : {".DS_Store", "ascmhl", "ascmhl/"})
        xml.writeTextElement(QStringLiteral("pattern"), QLatin1String(pattern));
    xml.writeEndElement();
    xml.writeEndElement();
    if (!entries.isEmpty()) {
        xml.writeStartElement(QStringLiteral("hashes"));
        // Each folder's own element follows everything inside it.
        QStringList open; // the folders around the file being written, outermost first
        auto closeUpTo = [&](const QString& path) {
            while (!open.isEmpty() && !path.startsWith(open.last() + QLatin1Char('/'))) {
                const QString done = open.takeLast();
                if (folders.isEmpty())
                    continue;
                xml.writeStartElement(QStringLiteral("directoryhash"));
                xml.writeStartElement(QStringLiteral("path"));
                const QDateTime modified = QFileInfo(folder + QLatin1Char('/') + done).lastModified();
                if (modified.isValid())
                    xml.writeAttribute(
                        QStringLiteral("lastmodificationdate"), isoTime(modified));
                xml.writeCharacters(done);
                xml.writeEndElement();
                writeFolder(done);
                xml.writeEndElement();
            }
        };
        QList<Entry> sorted = entries;
        std::sort(sorted.begin(), sorted.end(), [](const Entry& a, const Entry& b) {
            // By name, part by part, so a folder's files stay together.
            return a.path.split(QLatin1Char('/')) < b.path.split(QLatin1Char('/'));
        });
        for (const Entry& e : std::as_const(sorted)) {
            closeUpTo(e.path);
            const QStringList parts = e.path.split(QLatin1Char('/'));
            for (qsizetype i = open.size(); i + 1 < parts.size(); ++i)
                open << parts.mid(0, i + 1).join(QLatin1Char('/'));
            xml.writeStartElement(QStringLiteral("hash"));
            xml.writeStartElement(QStringLiteral("path"));
            xml.writeAttribute(QStringLiteral("size"), QString::number(e.size));
            if (e.modified.isValid())
                xml.writeAttribute(QStringLiteral("lastmodificationdate"), isoTime(e.modified));
            xml.writeCharacters(e.path);
            xml.writeEndElement();
            QList<HashValue> hashes = e.hashes;
            std::sort(hashes.begin(), hashes.end(), [](const HashValue& a, const HashValue& b) {
                return kFormats.indexOf(a.format) < kFormats.indexOf(b.format);
            });
            for (const HashValue& h : std::as_const(hashes)) {
                xml.writeStartElement(h.format);
                xml.writeAttribute(QStringLiteral("action"), h.action);
                xml.writeAttribute(QStringLiteral("hashdate"), isoTime(now));
                xml.writeCharacters(h.value);
                xml.writeEndElement();
            }
            xml.writeEndElement();
        }
        closeUpTo(QString());
        xml.writeEndElement();
    }
    xml.writeEndElement();
    xml.writeEndDocument();

    auto save = [](const QString& path, const QByteArray& bytes) {
        QSaveFile f(path);
        return f.open(QIODevice::WriteOnly) && f.write(bytes) == bytes.size() && f.commit();
    };
    if (QFileInfo::exists(dir.filePath(name)) || !save(dir.filePath(name), data))
        return fail(QStringLiteral("cannot write %1").arg(dir.filePath(name)));
    clone::Hasher c4(clone::Checksum::C4);
    c4.add(data.constData(), data.size());
    links.append({number, name, c4.text()});

    QByteArray chain;
    QXmlStreamWriter out(&chain);
    out.setAutoFormatting(true);
    out.setAutoFormattingIndent(2);
    out.writeStartDocument();
    out.writeStartElement(QStringLiteral("ascmhldirectory"));
    out.writeDefaultNamespace(kChainNamespace);
    for (const Link& link : std::as_const(links)) {
        out.writeStartElement(QStringLiteral("hashlist"));
        out.writeAttribute(QStringLiteral("sequencenr"), QString::number(link.number));
        out.writeTextElement(QStringLiteral("path"), link.file);
        out.writeTextElement(QStringLiteral("c4"), link.c4);
        out.writeEndElement();
    }
    out.writeEndElement();
    out.writeEndDocument();
    if (!save(dir.filePath(kChain), chain))
        return fail(QStringLiteral("cannot write %1").arg(dir.filePath(kChain)));
    return true;
}

Report verify(const QString& folder, const Progress& progress)
{
    Report report;
    if (!hasHistory(folder)) {
        report.failures << QStringLiteral("%1 has no ascmhl folder").arg(folder);
        return report;
    }
    struct Part
    {
        QString prefix; ///< "" or "<sub-folder>/"
        QString folder;
        History history;
        QList<Entry> expected;
        QStringList files;
    };
    // The folder and every sub-folder that has a history of its own.
    QList<Part> parts;
    QStringList pending {QString()};
    qint64 total = 0;
    while (!pending.isEmpty()) {
        const QString relative = pending.takeFirst();
        Part part;
        part.prefix = relative.isEmpty() ? QString() : relative + QLatin1Char('/');
        part.folder = relative.isEmpty() ? folder : folder + QLatin1Char('/') + relative;
        part.history = load(part.folder);
        part.expected = part.history.expected();
        QStringList nested;
        listFiles(part.folder, {}, part.history.ignore, part.files, &nested);
        for (const QString& n : std::as_const(nested))
            pending << part.prefix + n;
        for (const Entry& e : std::as_const(part.expected))
            total += QFileInfo(part.folder + QLatin1Char('/') + e.path).size();
        parts << part;
    }
    qint64 done = 0;
    for (const Part& part : std::as_const(parts)) {
        report.generations += part.history.generations;
        for (const QString& e : part.history.errors)
            report.failures << part.prefix + e;
        QHash<QString, bool> known;
        for (const Entry& e : part.expected) {
            known.insert(e.path, true);
            const QString name = part.prefix + e.path;
            const QString path = part.folder + QLatin1Char('/') + e.path;
            if (!QFileInfo(path).isFile()) {
                // A sub-folder with its own history answers for its files itself.
                const bool below = std::any_of(parts.cbegin(), parts.cend(), [&](const Part& p) {
                    return p.prefix.size() > part.prefix.size() && name.startsWith(p.prefix);
                });
                if (!below)
                    report.failures << QStringLiteral("%1: missing").arg(name);
                continue;
            }
            QList<clone::Checksum> types;
            QStringList wanted;
            for (const HashValue& h : e.hashes) {
                clone::Checksum type {};
                if (clone::parseChecksum(h.format, type)) {
                    types << type;
                    wanted << h.value;
                }
            }
            if (types.isEmpty()) {
                report.failures
                    << QStringLiteral("%1: no checksum that can be checked").arg(name);
                continue;
            }
            const QStringList sums = clone::fileChecksums(path, types, [&](qint64 n) {
                done += n;
                if (progress && !progress(done, std::max<qint64>(total, 1)))
                    report.cancelled = true;
                return !report.cancelled;
            });
            if (report.cancelled)
                return report;
            if (sums.isEmpty() && QFileInfo(path).size() > 0) {
                report.failures << QStringLiteral("%1: cannot be read").arg(name);
                continue;
            }
            bool same = sums.size() == wanted.size();
            for (int i = 0; same && i < sums.size(); ++i)
                same = types.at(i) == clone::Checksum::C4
                    ? sums.at(i) == wanted.at(i)
                    : sums.at(i).compare(wanted.at(i), Qt::CaseInsensitive) == 0;
            if (same)
                ++report.checked;
            else
                report.failures << QStringLiteral("%1: changed (checksum differs)").arg(name);
        }
        for (const QString& f : part.files)
            if (!known.contains(f))
                report.newFiles << part.prefix + f;
    }
    report.ok = report.failures.isEmpty();
    return report;
}

} // namespace kk::mhl
