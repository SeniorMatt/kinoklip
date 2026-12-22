// SPDX-License-Identifier: GPL-3.0-or-later
// RenderParts — chunk files and manifest of a resumable render.
#include "export/RenderParts.h"

#include <QCoreApplication>
#include <QDataStream>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLockFile>
#include <QRegularExpression>
#include <QSaveFile>
#include <QStorageInfo>

#include <algorithm>
#include <cstring>

#ifdef Q_OS_WIN
#include <qt_windows.h>
#endif

namespace kk::exporter {

namespace {

constexpr quint32 kChunkMagic = 0x4b4b4348; // "KKCH"
constexpr quint32 kChunkVersion = 1;
const char* const kManifestName = "manifest.json";
const char* const kKeysName = "frames.keys";
const char* const kLockName = "lock";
const char* const kMagic = "kinoklip-render-parts";

/// Names this class writes (QSaveFile adds ".XXXXXX" to its temporary files).
bool isOurFile(const QString& name)
{
    static const QRegularExpression re(QStringLiteral(
        "^(chunk-\\d{5,}\\.kkc|manifest\\.json|frames\\.keys)(\\.[A-Za-z0-9]{4,})?$|^lock$"));
    return re.match(name).hasMatch();
}

QStringList entries(const QString& folder)
{
    return QDir(folder).entryList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot);
}

QJsonObject readManifestJson(const QString& folder)
{
    QFile file(folder + QLatin1Char('/') + QLatin1String(kManifestName));
    if (!file.open(QIODevice::ReadOnly))
        return {};
    const QJsonObject o = QJsonDocument::fromJson(file.readAll()).object();
    return o.value(QLatin1String("magic")).toString() == QLatin1String(kMagic) ? o : QJsonObject {};
}

bool save(const QString& path, const QByteArray& data)
{
    QSaveFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(data) == data.size() && file.commit();
}

struct ChunkHeader
{
    qint64 first = 0;
    qint64 count = 0;
    qint64 lastDts = 0;
    qint32 tbNum = 1;
    qint32 tbDen = 25;
    QByteArray extradata;
};

bool readHeader(QDataStream& in, ChunkHeader* h)
{
    quint32 magic = 0, version = 0;
    in >> magic >> version;
    if (magic != kChunkMagic || version != kChunkVersion)
        return false;
    in >> h->first >> h->count >> h->lastDts >> h->tbNum >> h->tbDen >> h->extradata;
    return in.status() == QDataStream::Ok && h->count > 0;
}

/// Deletes our files and the folder (kept if anything else is in it). The lock stays.
void removeContent(const QString& folder)
{
    for (const QString& name : entries(folder)) {
        if (name != QLatin1String(kLockName) && isOurFile(name))
            QFile::remove(folder + QLatin1Char('/') + name);
    }
}

} // namespace

RenderParts::RenderParts() = default;
RenderParts::~RenderParts() = default;

QString RenderParts::folderFor(const QString& outputPath)
{
    const QFileInfo info(outputPath);
    return info.absolutePath() + QStringLiteral("/.") + info.fileName() + QStringLiteral(".kkparts");
}

int64_t RenderParts::freeBytes(const QString& path)
{
    const QStorageInfo storage(QFileInfo(path).absolutePath());
    return storage.isValid() ? int64_t(storage.bytesAvailable()) : -1;
}

bool RenderParts::open(const QString& outputPath)
{
    const QString folder = folderFor(outputPath);
    const QFileInfo info(folder);
    if (info.exists() || info.isSymLink()) {
        if (!info.isDir() || info.isSymLink())
            return false;
        // Ours: a manifest of ours, or nothing but files we write (a crash before the first one).
        const QStringList names = entries(folder);
        if (readManifestJson(folder).isEmpty()
            && !std::all_of(names.begin(), names.end(), isOurFile))
            return false;
    } else if (!QDir().mkdir(folder)) {
        return false;
    }
#ifdef Q_OS_WIN
    SetFileAttributesW(reinterpret_cast<const wchar_t*>(QDir::toNativeSeparators(folder).utf16()),
        FILE_ATTRIBUTE_HIDDEN);
#endif
    auto lock = std::make_unique<QLockFile>(folder + QLatin1Char('/') + QLatin1String(kLockName));
    lock->setStaleLockTime(0); // stale only when its process is gone
    if (!lock->tryLock(0))
        return false;
    m_lock = std::move(lock);
    m_folder = folder;
    return true;
}

PartsManifest RenderParts::manifest() const
{
    PartsManifest m;
    const QJsonObject o = readManifestJson(m_folder);
    QFile keys(m_folder + QLatin1Char('/') + QLatin1String(kKeysName));
    if (o.isEmpty() || !keys.open(QIODevice::ReadOnly))
        return m;
    const QByteArray all = keys.readAll();
    for (qsizetype i = 0; i + 40 <= all.size(); i += 40)
        m.keys.push_back(all.mid(i, 40));
    m.token = o.value(QLatin1String("token")).toString();
    m.settings = o.value(QLatin1String("settings")).toObject();
    m.encoder = o.value(QLatin1String("encoder")).toString();
    m.extradata
        = QByteArray::fromBase64(o.value(QLatin1String("extradata")).toString().toLatin1());
    m.tbNum = o.value(QLatin1String("tbNum")).toInt();
    m.tbDen = o.value(QLatin1String("tbDen")).toInt();
    m.width = o.value(QLatin1String("width")).toInt();
    m.height = o.value(QLatin1String("height")).toInt();
    m.pictureWidth = o.value(QLatin1String("pictureWidth")).toInt();
    m.pictureHeight = o.value(QLatin1String("pictureHeight")).toInt();
    m.first = o.value(QLatin1String("first")).toInteger();
    m.proxies = o.value(QLatin1String("proxies")).toBool();
    return m;
}

bool RenderParts::writeManifest(const PartsManifest& m)
{
    QByteArray keys;
    keys.reserve(qsizetype(m.keys.size()) * 40);
    for (const QByteArray& k : m.keys)
        keys += k.leftJustified(40, '0', true);
    const QJsonObject o {
        {QStringLiteral("magic"), QLatin1String(kMagic)},
        {QStringLiteral("token"), m.token},
        {QStringLiteral("settings"), m.settings},
        {QStringLiteral("encoder"), m.encoder},
        {QStringLiteral("extradata"), QString::fromLatin1(m.extradata.toBase64())},
        {QStringLiteral("tbNum"), m.tbNum},
        {QStringLiteral("tbDen"), m.tbDen},
        {QStringLiteral("width"), m.width},
        {QStringLiteral("height"), m.height},
        {QStringLiteral("pictureWidth"), m.pictureWidth},
        {QStringLiteral("pictureHeight"), m.pictureHeight},
        {QStringLiteral("first"), qint64(m.first)},
        {QStringLiteral("proxies"), m.proxies},
    };
    return save(m_folder + QLatin1Char('/') + QLatin1String(kKeysName), keys)
        && save(m_folder + QLatin1Char('/') + QLatin1String(kManifestName),
            QJsonDocument(o).toJson(QJsonDocument::Compact));
}

QString RenderParts::chunkFile(int index) const
{
    return m_folder + QStringLiteral("/chunk-%1.kkc").arg(index, 5, 10, QLatin1Char('0'));
}

std::vector<PartChunk> RenderParts::chunks() const
{
    std::vector<PartChunk> out;
    int64_t next = 0;
    for (int i = 0;; ++i) {
        QFile file(chunkFile(i));
        if (!file.open(QIODevice::ReadOnly))
            break;
        QDataStream in(&file);
        ChunkHeader h;
        if (!readHeader(in, &h) || h.first != next)
            break;
        out.push_back({h.first, h.count, h.lastDts, file.fileName()});
        next += h.count;
    }
    return out;
}

void RenderParts::truncate(int64_t before)
{
    const std::vector<PartChunk> all = chunks();
    int keep = 0;
    while (keep < int(all.size()) && all[size_t(keep)].first + all[size_t(keep)].count <= before)
        ++keep;
    static const QRegularExpression re(QStringLiteral("^chunk-(\\d{5,})\\.kkc"));
    for (const QString& name : entries(m_folder)) {
        const auto match = re.match(name);
        if (match.hasMatch() && isOurFile(name)
            && (match.captured(1).toInt() >= keep || !name.endsWith(QLatin1String(".kkc"))))
            QFile::remove(m_folder + QLatin1Char('/') + name);
    }
}

void RenderParts::discard()
{
    if (m_folder.isEmpty())
        return;
    removeContent(m_folder);
    m_lock.reset(); // removes the lock file
    QDir().rmdir(m_folder); // only if empty
    m_folder.clear();
}

void RenderParts::discard(const QString& folder, const QString& token)
{
    if (folder.isEmpty() || token.isEmpty() || QFileInfo(folder).isSymLink()
        || readManifestJson(folder).value(QLatin1String("token")).toString() != token)
        return;
    QLockFile lock(folder + QLatin1Char('/') + QLatin1String(kLockName));
    lock.setStaleLockTime(0);
    if (!lock.tryLock(0))
        return;
    removeContent(folder);
    lock.unlock();
    QDir().rmdir(folder);
}

void RenderParts::beginWriting(int64_t minFrames, AVRational timeBase, const QByteArray& extradata)
{
    const std::vector<PartChunk> kept = chunks();
    m_nextIndex = int(kept.size());
    m_stored = kept.empty() ? 0 : kept.back().first + kept.back().count;
    m_lastDts = kept.empty() ? INT64_MIN : kept.back().lastDts;
    m_minFrames = std::max<int64_t>(1, minFrames);
    m_timeBase = timeBase;
    m_extradata = extradata;
    m_pending.clear();
    m_pendingMaxPts = -1;
    m_joinBroken = false;
}

bool RenderParts::add(const AVPacket* p, QString* error)
{
    const bool key = (p->flags & AV_PKT_FLAG_KEY) != 0;
    // A key frame closes the chunk only if every earlier frame has come out already.
    if (key && int64_t(m_pending.size()) >= m_minFrames && p->pts == m_stored + int64_t(m_pending.size())
        && m_pendingMaxPts + 1 == p->pts) {
        if (!commit(error))
            return false;
    }
    const bool startsChunk = m_pending.empty();
    if ((startsChunk && (!key || p->pts != m_stored)) || p->pts < m_stored || p->dts <= m_lastDts
        || p->dts > p->pts) {
        m_joinBroken = true;
        if (error)
            *error = QStringLiteral("the encoded video cannot be joined at frame %1").arg(m_stored);
        return false;
    }
    m_lastDts = p->dts;
    m_pendingMaxPts = std::max(m_pendingMaxPts, int64_t(p->pts));
    m_pending.push_back({p->pts, p->dts, p->duration, p->flags,
        QByteArray(reinterpret_cast<const char*>(p->data), p->size)});
    return true;
}

bool RenderParts::commit(QString* error)
{
    if (m_pending.empty())
        return true;
    const qint64 count = qint64(m_pending.size());
    if (m_pendingMaxPts + 1 != m_stored + count) { // a frame is missing or doubled
        m_joinBroken = true;
        if (error)
            *error = QStringLiteral("the encoded video cannot be joined at frame %1").arg(m_stored);
        return false;
    }
    QSaveFile file(chunkFile(m_nextIndex));
    bool ok = file.open(QIODevice::WriteOnly);
    if (ok) {
        QDataStream out(&file);
        out << kChunkMagic << kChunkVersion << qint64(m_stored) << count << qint64(m_lastDts)
            << qint32(m_timeBase.num) << qint32(m_timeBase.den) << m_extradata;
        for (const Packet& k : m_pending)
            out << qint64(k.pts) << qint64(k.dts) << qint64(k.duration) << k.flags << k.data;
        ok = out.status() == QDataStream::Ok && file.commit();
    }
    if (!ok) {
        if (error)
            *error = QStringLiteral("cannot write %1: %2").arg(file.fileName(), file.errorString());
        return false;
    }
    ++m_nextIndex;
    m_stored += count;
    m_pending.clear();
    m_pendingMaxPts = -1;
    return true;
}

bool RenderParts::finishWriting(QString* error)
{
    return commit(error);
}

bool RenderParts::forEachPacket(
    const std::function<bool(AVPacket* packet, int64_t index)>& fn, QString* error) const
{
    PacketPtr packet(av_packet_alloc());
    int64_t index = 0;
    for (const PartChunk& chunk : chunks()) {
        QFile file(chunk.file);
        ChunkHeader h;
        QDataStream in(&file);
        bool ok = file.open(QIODevice::ReadOnly) && readHeader(in, &h);
        for (qint64 i = 0; ok && i < h.count; ++i) {
            qint64 pts = 0, dts = 0, duration = 0;
            qint32 flags = 0;
            QByteArray data;
            in >> pts >> dts >> duration >> flags >> data;
            ok = in.status() == QDataStream::Ok && !data.isEmpty()
                && av_new_packet(packet.get(), int(data.size())) >= 0;
            if (!ok)
                break;
            std::memcpy(packet->data, data.constData(), size_t(data.size()));
            packet->pts = pts;
            packet->dts = dts;
            packet->duration = duration;
            packet->flags = flags;
            const bool written = fn(packet.get(), index++);
            av_packet_unref(packet.get());
            if (!written)
                return false; // fn has set the error
        }
        if (!ok) {
            if (error)
                *error = QStringLiteral("cannot read %1").arg(chunk.file);
            return false;
        }
    }
    return true;
}

} // namespace kk::exporter
