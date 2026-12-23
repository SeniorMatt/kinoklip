// SPDX-License-Identifier: GPL-3.0-or-later
#include "render/ProjectFonts.h"

#include "pack/EmbeddedMedia.h"
#include "pack/FontFiles.h"
#include "render/FontReload.h"

#include <QDir>
#include <QFileInfo>
#include <QFontDatabase>
#include <QGuiApplication>
#include <QHash>
#include <QJsonObject>
#include <QReadWriteLock>

#include <atomic>

namespace kk::render::fonts {

namespace {

constexpr qint64 kMaxFontFile = 256LL * 1024 * 1024;

QReadWriteLock g_lock;
QHash<QString, QString> g_families; ///< generic name -> the project's family
std::atomic<bool> g_any {false};

QByteArray readFont(const QString& path)
{
    pack::RangeFile file;
    if (!file.openPath(path) || file.size() <= 0 || file.size() > kMaxFontFile)
        return {};
    QByteArray bytes(qsizetype(file.size()), Qt::Uninitialized);
    qint64 done = 0;
    while (done < bytes.size()) {
        const qint64 n = file.read(done, bytes.data() + done, bytes.size() - done);
        if (n <= 0)
            return {};
        done += n;
    }
    return bytes;
}

} // namespace

bool useProjectFonts(const QJsonArray& records, const QString& projectPath)
{
    if (!qobject_cast<QGuiApplication*>(QCoreApplication::instance()))
        return false;
    QHash<QString, QString> families;
    bool added = false;
    if (!records.isEmpty()) {
        const QDir base = QFileInfo(projectPath).absoluteDir();
        // Before the first one is added: every face of a missing family is wanted.
        const QStringList installed = QFontDatabase::families();
        for (const QJsonValue& v : records) {
            const QJsonObject record = v.toObject();
            const QString family = record.value(QLatin1String("family")).toString();
            const QString as = record.value(QLatin1String("as")).toString();
            const QString real = as.isEmpty() ? family : as;
            if (real.isEmpty())
                continue;
            if (!installed.contains(real, Qt::CaseInsensitive)) {
                const QString path = record.value(QLatin1String("path")).toString();
                const QString relative = record.value(QLatin1String("relativePath")).toString();
                QByteArray bytes = readFont(path);
                if (bytes.isEmpty() && !relative.isEmpty())
                    bytes = readFont(base.absoluteFilePath(relative));
                if (bytes.isEmpty() || QFontDatabase::addApplicationFontFromData(bytes) < 0)
                    continue;
                pack::fontfiles::keepForSession(QFileInfo(path).fileName(), bytes);
                added = true;
            }
            if (!as.isEmpty())
                families.insert(family, as);
        }
    }
    bool changed = added;
    {
        const QWriteLocker lock(&g_lock);
        changed |= families != g_families;
        g_families = families;
        g_any = !families.isEmpty();
    }
    if (changed)
        fontsChanged();
    return changed;
}

QString projectFamily(const QString& family)
{
    if (!g_any)
        return family;
    const QReadLocker lock(&g_lock);
    return g_families.value(family, family);
}

} // namespace kk::render::fonts
