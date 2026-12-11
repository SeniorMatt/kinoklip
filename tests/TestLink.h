// SPDX-License-Identifier: GPL-3.0-or-later
// linkOrCopy: a symbolic link on Linux (QFile::link); on Windows QFile::link makes a .lnk shortcut that
// nothing but Explorer follows, so a folder is copied (recursively) and a file copied instead.
#pragma once

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QString>

namespace kktest {

#ifdef Q_OS_WIN
inline bool copyTree(const QString& from, const QString& to)
{
    if (QFileInfo(from).isDir()) {
        if (!QDir().mkpath(to))
            return false;
        const QDir dir(from);
        for (const QFileInfo& e : dir.entryInfoList(QDir::AllEntries | QDir::NoDotAndDotDot)) {
            if (!copyTree(e.absoluteFilePath(), QDir(to).filePath(e.fileName())))
                return false;
        }
        return true;
    }
    return QFile::copy(from, to);
}
#endif

inline bool linkOrCopy(const QString& target, const QString& linkPath)
{
#ifdef Q_OS_WIN
    return copyTree(target, linkPath);
#else
    return QFile::link(target, linkPath);
#endif
}

} // namespace kktest
