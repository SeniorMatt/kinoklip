// SPDX-License-Identifier: GPL-3.0-or-later
// Linked into every test on Windows: QSettings use ini files (%APPDATA%\<organisation>\<application>.ini) like the
// program does, not the registry, so a test's settings can be cleared and compared like on Linux. A test that sets
// no organisation or application name of its own gets "kinoklip-tests" and its program's name (without them QSettings
// stores nothing on Windows).
#include "platform/WindowsStartup.h"

#include <QCoreApplication>
#include <QFileInfo>

#include <windows.h>

namespace {
struct IniSettings
{
    IniSettings()
    {
        kk::winstartup::useIniSettings();
        wchar_t path[MAX_PATH * 2];
        const DWORD n = GetModuleFileNameW(nullptr, path, DWORD(sizeof(path) / sizeof(path[0])));
        QCoreApplication::setOrganizationName(QStringLiteral("kinoklip-tests"));
        QCoreApplication::setApplicationName(
            n ? QFileInfo(QString::fromWCharArray(path, int(n))).completeBaseName() : QStringLiteral("test"));
    }
} g_iniSettings;
} // namespace
