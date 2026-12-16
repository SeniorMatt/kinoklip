// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

class QWidget;

/// Issue #95: some Windows OpenGL drivers (seen: AMD atio6axx.dll on a hybrid laptop) crash
/// Kinoklip a few seconds after start. When a crash happens inside a known OpenGL driver
/// DLL, a marker file is written; the next start uses the bundled software renderer
/// (QT_OPENGL=software, opengl32sw.dll) instead of closing again, and says why.
/// Everything here does nothing outside Windows.
namespace kk::gpuguard {

/// Before QApplication: installs the crash filter and, if the last run crashed in a
/// graphics driver, switches this run to the software renderer.
void installBeforeApplication();

/// After QApplication: if this run uses the software renderer because of a driver crash,
/// tells the user once and lets them try the GPU again on the next start.
void noticeAfterApplication(QWidget* parent = nullptr);

/// Test hook: true when the module file name (any case, with or without a path) is one
/// of the OpenGL driver DLLs the guard watches.
bool isGlDriverModule(const wchar_t* moduleFileName);

} // namespace kk::gpuguard
