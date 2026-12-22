// SPDX-License-Identifier: GPL-3.0-or-later
#include "platform/WindowsStartup.h"

#include <QSettings>

#ifdef Q_OS_WIN
#include <QDir>
#include <QFileInfo>
#include <cstdio>
#include <windows.h>
#endif

namespace kk::winstartup {

#ifdef Q_OS_WIN
namespace {
bool handleUsable(DWORD which)
{
    const HANDLE h = GetStdHandle(which);
    return h != nullptr && h != INVALID_HANDLE_VALUE && GetFileType(h) != FILE_TYPE_UNKNOWN;
}
} // namespace
#endif

void attachParentConsole()
{
#ifdef Q_OS_WIN
    const bool haveOut = handleUsable(STD_OUTPUT_HANDLE);
    const bool haveErr = handleUsable(STD_ERROR_HANDLE);
    const bool haveIn = handleUsable(STD_INPUT_HANDLE);
    if (haveOut && haveErr && haveIn)
        return;
    if (!AttachConsole(ATTACH_PARENT_PROCESS))
        return; // started from the Start menu or Explorer: no console, nothing to print to
    if (!haveOut)
        std::freopen("CONOUT$", "w", stdout);
    if (!haveErr)
        std::freopen("CONOUT$", "w", stderr);
    if (!haveIn)
        std::freopen("CONIN$", "r", stdin);
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::setvbuf(stderr, nullptr, _IONBF, 0);
#endif
}

void useIniSettings()
{
#if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
    // Windows: %APPDATA%\<organisation>\<application>.ini. macOS: ~/.config/<organisation>/, not
    // the property lists, whose allKeys() also returns every system-wide preference of the user.
    QSettings::setDefaultFormat(QSettings::IniFormat);
#endif
}

void setLibheifPluginPath()
{
#ifdef Q_OS_WIN
    if (!qEnvironmentVariableIsEmpty("LIBHEIF_PLUGIN_PATH"))
        return;
    wchar_t path[MAX_PATH * 4];
    const DWORD n = GetModuleFileNameW(nullptr, path, DWORD(sizeof(path) / sizeof(path[0])));
    if (n == 0 || n >= sizeof(path) / sizeof(path[0]))
        return;
    const QString dir = QFileInfo(QString::fromWCharArray(path, int(n))).absolutePath() + QStringLiteral("/libheif");
    if (QFileInfo(dir).isDir())
        qputenv("LIBHEIF_PLUGIN_PATH", QDir::toNativeSeparators(dir).toLocal8Bit());
#endif
}

} // namespace kk::winstartup
