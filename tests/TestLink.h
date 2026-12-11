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
// windows.h is left out on purpose: it breaks QUuid when it comes before the Qt headers of a test.
extern "C" __declspec(dllimport) unsigned char __stdcall CreateSymbolicLinkW(
    const wchar_t* link, const wchar_t* target, unsigned long flags);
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
    // A real symbolic link when the account may make one (an administrator, or Developer Mode), so a plug-in
    // DLL reached through it is the same module as through its own path; otherwise a copy.
    // an earlier link or copy of the same name goes first (rmdir takes a directory link away without
    // touching what it points to; QDir::removeRecursively would not on Windows)
    if (QFileInfo(linkPath).isSymLink() || QFileInfo::exists(linkPath)) {
        if (!QDir().rmdir(linkPath))
            QDir(linkPath).removeRecursively();
    }
    const std::wstring to = QDir::toNativeSeparators(QFileInfo(target).absoluteFilePath()).toStdWString();
    const std::wstring from = QDir::toNativeSeparators(QFileInfo(linkPath).absoluteFilePath()).toStdWString();
    const unsigned long dir = QFileInfo(target).isDir() ? 0x1UL /* DIRECTORY */ : 0UL;
    if (CreateSymbolicLinkW(from.c_str(), to.c_str(), dir | 0x2UL /* ALLOW_UNPRIVILEGED_CREATE */))
        return true;
    return copyTree(target, linkPath);
#else
    return QFile::link(target, linkPath);
#endif
}

/// A real symbolic link or false (no copy fallback: for loops, where a copy would recurse). Windows needs an
/// administrator or Developer Mode for it; tests QSKIP when it fails.
inline bool symlinkOnly(const QString& target, const QString& linkPath)
{
#ifdef Q_OS_WIN
    const std::wstring to = QDir::toNativeSeparators(QFileInfo(target).absoluteFilePath()).toStdWString();
    const std::wstring from = QDir::toNativeSeparators(QFileInfo(linkPath).absoluteFilePath()).toStdWString();
    const unsigned long dir = QFileInfo(target).isDir() ? 0x1UL : 0UL;
    return CreateSymbolicLinkW(from.c_str(), to.c_str(), dir | 0x2UL);
#else
    return QFile::link(target, linkPath);
#endif
}

} // namespace kktest
