// SPDX-License-Identifier: GPL-3.0-or-later
// PluginWindows — the own windows of LV2 / CLAP plugin effects (spec 389). Each window is a
// kinoklip-plugin-ui process (audioplug/ui_main.cpp), so a plugin window that crashes or hangs
// leaves the project alone. This class sends it the effect's values and writes what the user
// turns there back into the effect, one undo step per gesture. GUI thread only.
#pragma once

#include "core/TimelineData.h"

#include <QHash>
#include <QObject>
#include <QString>

#include <functional>
#include <memory>
#include <optional>

class QProcess;

namespace kk {

class PluginWindows : public QObject
{
    Q_OBJECT
public:
    /// How a window reaches its effect.
    struct Access
    {
        std::function<std::optional<EffectInstance>()> read; ///< nullopt: the effect is gone
        std::function<void(const std::function<void(EffectInstance&)>&)> write;
        std::function<void()> beginEdit;
        std::function<void()> endEdit;
    };

    explicit PluginWindows(QObject* parent = nullptr);
    ~PluginWindows() override;

    /// True if effect type @p type is a plugin with a window of its own.
    [[nodiscard]] static bool hasWindow(const QString& type);
    /// Opens the window of @p effect of @p owner (a clip or track), once. False with error().
    bool open(quint64 owner, const EffectInstance& effect, Access access);
    /// The project changed (an edit, undo): sends the new values, closes windows of effects that
    /// are gone.
    void sync();
    /// Ends the edit a window holds open (before saving or closing).
    void finishEdits();
    void closeAll();
    [[nodiscard]] int count() const { return int(m_windows.size()); }
    /// Another program than kinoklip-plugin-ui next to this one (tests).
    void setProgram(const QString& program) { m_program = program; }

Q_SIGNALS:
    void failed(const QString& message);

private:
    struct Window;
    void readOutput(quint64 key);
    void close(quint64 key);
    void send(Window& w, const EffectInstance& effect);

    QHash<quint64, std::shared_ptr<Window>> m_windows; ///< by owner and effect id mixed
    QString m_program;
};

} // namespace kk
