// SPDX-License-Identifier: GPL-3.0-or-later
// Linked into every test on Windows: QSettings use ini files (%APPDATA%\<organisation>\<application>.ini) like the
// program does, not the registry, so a test's settings can be cleared and compared like on Linux.
#include "platform/WindowsStartup.h"

namespace {
struct IniSettings
{
    IniSettings() { kk::winstartup::useIniSettings(); }
} g_iniSettings;
} // namespace
