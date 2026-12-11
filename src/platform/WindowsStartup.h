// SPDX-License-Identifier: GPL-3.0-or-later
// Start-up steps that only Windows needs; every function does nothing on other systems.
#pragma once

namespace kk::winstartup {

/// kinoklip.exe is a GUI-subsystem program (no console window when started from the Start menu). Started
/// from a terminal it attaches to the parent console, so --version, --help and the command-line commands
/// print as usual. Standard handles the caller already redirected (a pipe, a file) are left alone.
/// First call in main().
void attachParentConsole();

/// Ini files in %APPDATA%\<organisation>\ instead of the registry, for the application's QSettings and the
/// tests'. Needs no QCoreApplication; call before the first QSettings is made.
void useIniSettings();

/// Points LIBHEIF_PLUGIN_PATH at <exe folder>\libheif (the decoder plug-ins of the package) unless set.
void setLibheifPluginPath();

} // namespace kk::winstartup
