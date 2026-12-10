// SPDX-License-Identifier: GPL-3.0-or-later
// MainThread — singletons that answer through queued calls must live in the main thread.
#pragma once

#include <QCoreApplication>
#include <QObject>
#include <QThread>

namespace kk {

/// Gives @p object the thread of the QApplication. A singleton is made by whoever asks for it
/// first, and a QObject belongs to the thread that made it: when that was the render thread (the
/// renderer asks the OpenFX registry for its generation before the window's first paint has
/// started the plugin scan), the scan's queued "finished" call went to a thread without an event
/// loop and never ran. The plugin list then stayed empty and "Looking at new plugins in the
/// background..." never went away (GitHub issue 36, 1.16.x, on machines with a working GPU).
/// Call from the constructor: the object is still in the calling thread, which may move it.
inline void adoptMainThread(QObject* object)
{
    const QCoreApplication* app = QCoreApplication::instance();
    if (app && object->thread() != app->thread())
        object->moveToThread(app->thread());
}

} // namespace kk
