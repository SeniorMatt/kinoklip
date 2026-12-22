// SPDX-License-Identifier: GPL-3.0-or-later
// Linked into every test on Windows and macOS: QSettings use ini files like the program does, not the registry or
// the property lists, so a test's settings can be cleared and compared like on Linux. A test that sets
// no organisation or application name of its own gets "kinoklip-tests" and its program's name (without them QSettings
// stores nothing on Windows).
#include "platform/WindowsStartup.h"
#include <QtGlobal>
#ifdef __APPLE__
#include "render/GlApi.h"

#include <QSurfaceFormat>
#endif

#include <QCoreApplication>
#include <QFileInfo>
#include <cstdlib>

#ifdef Q_OS_WIN
#include <windows.h>
#endif

namespace {
struct IniSettings
{
    IniSettings()
    {
        kk::winstartup::useIniSettings();
        QCoreApplication::setOrganizationName(QStringLiteral("kinoklip-tests"));
#ifdef Q_OS_WIN
        wchar_t path[MAX_PATH * 2];
        const DWORD n = GetModuleFileNameW(nullptr, path, DWORD(sizeof(path) / sizeof(path[0])));
        QCoreApplication::setApplicationName(
            n ? QFileInfo(QString::fromWCharArray(path, int(n))).completeBaseName() : QStringLiteral("test"));
#else
        QCoreApplication::setApplicationName(QString::fromUtf8(getprogname()));
#endif
    }
} g_iniSettings;

#ifdef Q_OS_MACOS
// Without asking, macOS gives OpenGL 2.1. Tests that set no format of their own get what the program asks for.
struct CoreProfile
{
    CoreProfile() { QSurfaceFormat::setDefaultFormat(kk::render::glFormat(kk::render::GlApi::Desktop)); }
} g_coreProfile;
#endif
} // namespace
