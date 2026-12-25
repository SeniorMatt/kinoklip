// SPDX-License-Identifier: GPL-3.0-or-later
// PluginUi — a plugin's own window (CLAP gui extension on X11, LV2 X11UI). It is only used by
// the program kinoklip-plugin-ui (ui_main.cpp): a window that crashes or hangs takes that
// process down, never the editor. Linux only.
#pragma once

#include "audioplug/AudioPluginInfo.h"

#include <QByteArray>
#include <QSize>

#include <functional>
#include <memory>

namespace kk::audioplug {

class PluginUi
{
public:
    /// What the window tells its owner (all on the thread that runs it).
    struct Events
    {
        std::function<void(int index, double value)> param; ///< the user changed parameter @p index
        std::function<void()> gestureEnd; ///< a knob was let go
        std::function<void(QSize)> resize; ///< the window wants this size
        std::function<void()> stateDirty; ///< state() would give something new
        std::function<void()> closed;
    };

    /// Loads @p plugin and prepares its window (not yet shown). Null with @p error when it has
    /// none that can be embedded in an X11 window.
    [[nodiscard]] static std::unique_ptr<PluginUi> create(const PluginInfo& plugin,
        const QString& bundlePath, const QByteArray& state, Events events, QString* error);

    virtual ~PluginUi() = default;
    /// Puts the plugin's window into X11 window @p parent and shows it; returns its size
    /// (invalid = it did not say).
    virtual bool attach(quintptr parent, QSize* size, QString* error) = 0;
    /// Shows the value parameter @p index has in the project.
    virtual void setParam(int index, double value) = 0;
    /// What the plugin saves of itself beyond the parameters (CLAP state; empty for LV2).
    [[nodiscard]] virtual QByteArray state() { return {}; }
    /// Call about 30 times a second.
    virtual void idle() = 0;
};

namespace clap {
[[nodiscard]] std::unique_ptr<PluginUi> createUi(const PluginInfo& plugin, const QString& file,
    const QByteArray& state, PluginUi::Events events, QString* error);
}
namespace lv2 {
[[nodiscard]] std::unique_ptr<PluginUi> createUi(const PluginInfo& plugin, const QString& bundle,
    PluginUi::Events events, QString* error);
}

} // namespace kk::audioplug
