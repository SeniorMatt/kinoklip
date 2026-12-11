// SPDX-License-Identifier: GPL-3.0-or-later
// AppDir — the folder of the program's executable, also when the AppImage launcher starts it
// through the bundled glibc's loader.
#pragma once

#include <QByteArray>
#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QString>

namespace kk::appdir {

/// Like QCoreApplication::applicationDirPath(), but right when the launcher
/// (packaging/linux/apprun.sh) runs the binary through the loader of the bundled glibc (a host
/// with an older glibc, such as Ubuntu 22.04): then /proc/self/exe is the loader, and
/// applicationDirPath() is the loader's folder, so everything found relative to it (bundled
/// plugins, the probe programs, translations) was missing. The launcher exports
/// KINOKLIP_APPDIR (the bundle's root); the binary is in its usr/bin.
[[nodiscard]] inline QString path()
{
    const QString root = QString::fromLocal8Bit(qgetenv("KINOKLIP_APPDIR"));
    if (!root.isEmpty()) {
        const QString bin = QDir::cleanPath(root + QStringLiteral("/usr/bin"));
        if (QFileInfo(bin).isDir())
            return bin;
    }
    return QCoreApplication::applicationDirPath();
}

/// The full path of one of Kinoklip's helper programs next to the executable (kinoklip-ofx-probe,
/// kinoklip-audio-probe, kinoklip-hwenc-probe); on Windows with the .exe suffix.
[[nodiscard]] inline QString helperProgram(const QString& name)
{
#ifdef Q_OS_WIN
    return path() + QLatin1Char('/') + name + QStringLiteral(".exe");
#else
    return path() + QLatin1Char('/') + name;
#endif
}

} // namespace kk::appdir
