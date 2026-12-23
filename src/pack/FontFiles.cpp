// SPDX-License-Identifier: GPL-3.0-or-later
#include "pack/FontFiles.h"

#include "pack/Crc32.h"
#include "pack/EmbeddedMedia.h"
#include "render/FontReload.h"

#include <QDateTime>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QFontInfo>
#include <QGuiApplication>
#include <QHash>
#include <QJsonObject>
#include <QMutex>
#include <QSet>
#include <QStringDecoder>
#include <QTemporaryDir>
#include <QtEndian>

#include <algorithm>
#include <cstdlib>
#include <limits>
#include <memory>

namespace kk::pack::fontfiles {

namespace {

constexpr qint64 kMaxTable = 1024 * 1024;
constexpr quint32 kMaxFaces = 256;

quint16 u16(const QByteArray& b, qsizetype at)
{
    return at >= 0 && at + 2 <= b.size() ? qFromBigEndian<quint16>(b.constData() + at) : quint16(0);
}

quint32 u32(const QByteArray& b, qsizetype at)
{
    return at >= 0 && at + 4 <= b.size() ? qFromBigEndian<quint32>(b.constData() + at) : quint32(0);
}

QByteArray bytesAt(QFile& file, qint64 offset, qint64 size)
{
    if (size <= 0 || size > kMaxTable || !file.seek(offset))
        return {};
    const QByteArray b = file.read(size);
    return b.size() == size ? b : QByteArray();
}

/// Family names: name IDs 1 (family) and 16 (typographic family) in every language.
QStringList familyNames(const QByteArray& name)
{
    QStringList names;
    const int count = u16(name, 2);
    const int storage = u16(name, 4);
    for (int i = 0; i < count; ++i) {
        const int record = 6 + i * 12;
        const int platform = u16(name, record);
        const int id = u16(name, record + 6);
        if (id != 1 && id != 16)
            continue;
        const QByteArray raw = name.mid(storage + u16(name, record + 10), u16(name, record + 8));
        QString text;
        if (platform == 0 || platform == 3)
        {
            QStringDecoder utf16(QStringDecoder::Utf16BE, QStringDecoder::Flag::Stateless);
            const QString decoded = utf16(raw);
            text = decoded;
        }
        else if (platform == 1)
            text = QString::fromLatin1(raw);
        text = text.trimmed();
        if (!text.isEmpty() && !names.contains(text, Qt::CaseInsensitive))
            names.append(text);
    }
    return names;
}

/// The embedding bits (OS/2 fsType): a project is a document that is edited, so "installable" and
/// "editable embedding" are fine; "restricted", "preview and print" and "bitmaps only" are not.
bool mayBeStored(quint16 fsType)
{
    if (fsType & 0x0200)
        return false;
    return (fsType & 0x000f) == 0 || (fsType & 0x0008);
}

bool readFace(QFile& file, qint64 offset, Face* face)
{
    const QByteArray header = bytesAt(file, offset, 12);
    const quint32 tag = u32(header, 0);
    if (tag != 0x00010000 && tag != 0x4f54544f /* OTTO */ && tag != 0x74727565 /* true */)
        return false;
    const int tables = u16(header, 4);
    const QByteArray directory = bytesAt(file, offset + 12, qint64(tables) * 16);
    for (int i = 0; i < tables; ++i) {
        const QByteArray name = directory.mid(i * 16, 4);
        const qint64 at = u32(directory, i * 16 + 8);
        const qint64 size = u32(directory, i * 16 + 12);
        if (name == "name") {
            face->families = familyNames(bytesAt(file, at, size));
        } else if (name == "OS/2") {
            const QByteArray os2 = bytesAt(file, at, size);
            if (os2.size() < 64)
                continue;
            face->weight = u16(os2, 4);
            if (face->weight > 0 && face->weight < 10)
                face->weight *= 100; // old fonts count 1 .. 9
            face->width = u16(os2, 6);
            face->storable = mayBeStored(u16(os2, 8));
            face->italic = u16(os2, 62) & 0x0201; // italic or oblique
        } else if (name == "fvar") {
            face->variable = true;
        }
    }
    return !face->families.isEmpty();
}

/// Font folders: fontconfig's, those a Flatpak sees of the host, and the ones of Windows and macOS.
QStringList searchDirs()
{
    if (const QByteArray env = qgetenv("KK_FONT_DIRS"); !env.isNull())
        return QString::fromLocal8Bit(env).split(QDir::listSeparator(), Qt::SkipEmptyParts);
    QStringList dirs = render::fonts::defaultFontDirs();
#if defined(Q_OS_WIN)
    dirs << qEnvironmentVariable("WINDIR", QStringLiteral("C:/Windows")) + QStringLiteral("/Fonts");
    if (const QString local = qEnvironmentVariable("LOCALAPPDATA"); !local.isEmpty())
        dirs << local + QStringLiteral("/Microsoft/Windows/Fonts");
#elif defined(Q_OS_MACOS)
    dirs << QDir::home().filePath(QStringLiteral("Library/Fonts")) << QStringLiteral("/Library/Fonts")
         << QStringLiteral("/System/Library/Fonts");
#else
    dirs << QStringLiteral("/run/host/fonts") << QStringLiteral("/run/host/local-fonts")
         << QStringLiteral("/run/host/user-fonts");
#endif
    return dirs;
}

struct Known
{
    qint64 size = 0;
    qint64 modifiedMs = 0;
    QVector<Face> faces;
};

struct Index
{
    QMutex mutex;
    QHash<QString, Known> files; ///< by path; read again when size or time changes
    std::unique_ptr<QTemporaryDir> session; ///< keepForSession()
};

Index& index()
{
    static Index i;
    return i;
}

/// "Fira Sans [ADBO]" (Qt's way to tell two foundries apart) -> "Fira Sans".
QString plainFamily(const QString& family)
{
    const qsizetype foundry = family.lastIndexOf(QLatin1String(" ["));
    return (foundry > 0 && family.endsWith(QLatin1Char(']')) ? family.left(foundry) : family).trimmed();
}

bool isGeneric(const QString& family)
{
    return family.compare(QLatin1String("Sans Serif"), Qt::CaseInsensitive) == 0
        || family.compare(QLatin1String("Serif"), Qt::CaseInsensitive) == 0
        || family.compare(QLatin1String("Monospace"), Qt::CaseInsensitive) == 0;
}

void collect(const QJsonValue& value, QSet<QString>& families)
{
    if (value.isArray()) {
        const QJsonArray array = value.toArray();
        for (const QJsonValue& v : array)
            collect(v, families);
        return;
    }
    if (!value.isObject())
        return;
    const QJsonObject o = value.toObject();
    for (auto it = o.begin(); it != o.end(); ++it) {
        if (it.key() == QLatin1String("statics") && it.value().isObject()) {
            // Parameters: the family is the "font" text; a text without one uses the default.
            const QJsonObject statics = it.value().toObject();
            const QString family = statics.value(QLatin1String("font")).toString().trimmed();
            if (!family.isEmpty())
                families.insert(family);
            else if (statics.contains(QLatin1String("text")) && !statics.contains(QLatin1String("font")))
                families.insert(QStringLiteral("Sans Serif"));
        } else {
            collect(it.value(), families);
        }
    }
}

bool fileIsThere(const QString& path)
{
    EntryLocation where;
    return QFileInfo(path).isFile() || (mayBeEmbeddedPath(path) && locateEmbedded(path, &where, nullptr));
}

} // namespace

bool isFontFile(const QString& name)
{
    static const QStringList suffixes {QStringLiteral("ttf"), QStringLiteral("otf"),
        QStringLiteral("ttc"), QStringLiteral("otc")};
    return suffixes.contains(QFileInfo(name).suffix(), Qt::CaseInsensitive);
}

QVector<Face> readFaces(const QString& path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return {};
    QVector<Face> faces;
    const QByteArray start = bytesAt(file, 0, 12);
    if (start.startsWith("ttcf")) {
        const quint32 count = std::min(u32(start, 8), kMaxFaces);
        const QByteArray offsets = bytesAt(file, 12, qint64(count) * 4);
        for (quint32 i = 0; i < count; ++i) {
            Face face;
            if (!offsets.isEmpty() && readFace(file, u32(offsets, qsizetype(i) * 4), &face))
                faces.append(face);
        }
    } else if (Face face; readFace(file, 0, &face)) {
        faces.append(face);
    }
    return faces;
}

Found find(const QString& wantedFamily)
{
    const QString family = plainFamily(wantedFamily);
    Index& i = index();
    const QMutexLocker lock(&i.mutex);
    QStringList dirs = searchDirs();
    if (i.session)
        dirs.append(i.session->path());
    struct Candidate
    {
        QString path;
        Face face;
    };
    QVector<Candidate> candidates;
    QSet<QString> seen;
    for (const QString& dir : std::as_const(dirs)) {
        QDirIterator it(dir, QDir::Files, QDirIterator::Subdirectories | QDirIterator::FollowSymlinks);
        while (it.hasNext()) {
            const QFileInfo info = it.nextFileInfo();
            const QString path = info.absoluteFilePath();
            if (!isFontFile(path) || seen.contains(path))
                continue;
            seen.insert(path);
            const qint64 modified = info.lastModified().toMSecsSinceEpoch();
            Known& known = i.files[path];
            if (known.size != info.size() || known.modifiedMs != modified)
                known = {info.size(), modified, readFaces(path)};
            for (const Face& face : std::as_const(known.faces)) {
                if (face.families.contains(family, Qt::CaseInsensitive))
                    candidates.append({path, face});
            }
        }
    }
    Found found;
    for (const bool italic : {false, true}) {
        for (const bool bold : {false, true}) {
            const Candidate* best = nullptr;
            int bestDistance = std::numeric_limits<int>::max();
            for (const Candidate& c : std::as_const(candidates)) {
                const int distance = (c.face.variable ? 0 : std::abs(c.face.weight - (bold ? 700 : 400)))
                    + std::abs(c.face.width - 5) * 1000 + (c.face.italic != italic ? 20000 : 0);
                if (distance < bestDistance) {
                    best = &c;
                    bestDistance = distance;
                }
            }
            if (!best)
                continue;
            if (!best->face.storable)
                found.restricted = true;
            else if (!found.files.contains(best->path))
                found.files.append(best->path);
        }
    }
    if (!found.files.isEmpty())
        found.restricted = false;
    return found;
}

void keepForSession(const QString& fileName, const QByteArray& bytes)
{
    Index& i = index();
    const QMutexLocker lock(&i.mutex);
    if (!i.session)
        i.session = std::make_unique<QTemporaryDir>();
    if (!i.session->isValid())
        return;
    const QString folder = i.session->filePath(
        QString::number(crc32Update(0, bytes.constData(), size_t(bytes.size())), 16));
    const QString path = folder + QLatin1Char('/') + QFileInfo(fileName).fileName();
    if (QFileInfo::exists(path) || !QDir().mkpath(folder))
        return;
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size())
        file.remove();
}

QStringList usedFamilies(const QJsonObject& document)
{
    QSet<QString> families;
    collect(document, families);
    QStringList sorted(families.cbegin(), families.cend());
    sorted.sort();
    return sorted;
}

QJsonObject withFonts(const QJsonObject& document, const QJsonArray& known, const QDir& baseDir,
    QStringList* restricted)
{
    const QLatin1String kFamily("family");
    const QLatin1String kPath("path");
    QHash<QString, QJsonArray> have;
    for (const QJsonArray& list : {document.value(QLatin1String("fonts")).toArray(), known}) {
        QHash<QString, QJsonArray> here;
        for (const QJsonValue& v : list) {
            QJsonObject record = v.toObject();
            QString path = record.value(kPath).toString();
            if (path.isEmpty())
                continue;
            if (!fileIsThere(path)) {
                const QString relative = record.value(QLatin1String("relativePath")).toString();
                path = relative.isEmpty() ? QString() : QDir::cleanPath(baseDir.absoluteFilePath(relative));
                if (path.isEmpty() || !fileIsThere(path))
                    continue;
                record[kPath] = path;
            }
            here[record.value(kFamily).toString()].append(record);
        }
        for (auto it = here.cbegin(); it != here.cend(); ++it) {
            if (!have.contains(it.key()))
                have.insert(it.key(), it.value());
        }
    }
    QJsonArray fonts;
    const QStringList families = usedFamilies(document);
    for (const QString& family : families) {
        if (const auto it = have.constFind(family); it != have.constEnd()) {
            for (const QJsonValue& v : it.value())
                fonts.append(v);
            continue;
        }
        QString real = family;
        if (isGeneric(family)) {
            if (!qobject_cast<QGuiApplication*>(QCoreApplication::instance()))
                continue; // nobody to ask which font this computer uses
            real = QFontInfo(QFont(family)).family();
        }
        const Found found = find(real);
        if (found.restricted && restricted)
            restricted->append(real);
        for (const QString& file : found.files) {
            QJsonObject record {{kFamily, family}, {kPath, file}};
            if (real != family)
                record[QLatin1String("as")] = real;
            fonts.append(record);
        }
    }
    QJsonObject out = document;
    if (fonts.isEmpty())
        out.remove(QLatin1String("fonts"));
    else
        out[QLatin1String("fonts")] = fonts;
    return out;
}

} // namespace kk::pack::fontfiles
