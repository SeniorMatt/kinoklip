// SPDX-License-Identifier: GPL-3.0-or-later
// PluginWindows — see PluginWindows.h.
#include "ui/inspector/PluginWindows.h"

#include "core/AppDir.h"
#include "plugins/AudioPluginRegistry.h"

#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QTimer>

#include <cmath>

namespace kk {

namespace {

using plugins::AudioPluginRegistry;

/// The plugin's values (in its own units) as the effect has them.
QJsonObject valuesOf(const audioplug::PluginInfo& info, const ParamSet& set)
{
    QJsonObject out;
    for (const audioplug::ParamInfo& p : info.params) {
        if (!p.hidden && !p.readOnly)
            out.insert(p.key, AudioPluginRegistry::valueFor(p, set));
    }
    return out;
}

/// Writes the plugin value @p value of @p p into @p set, as the Inspector's control would.
void setValue(ParamSet& set, const audioplug::ParamInfo& p, double value)
{
    if (p.enumeration && !p.enumLabels.isEmpty()) {
        const QStringList labels = AudioPluginRegistry::choiceLabels(p);
        qsizetype best = 0;
        for (qsizetype i = 1; i < p.enumValues.size() && i < labels.size(); ++i) {
            if (std::fabs(p.enumValues[i] - value) < std::fabs(p.enumValues[best] - value))
                best = i;
        }
        set.setStatic(p.key, labels.value(best));
    } else if (p.toggle) {
        set.setStatic(p.key, value >= 0.5);
    } else {
        set.setBase(p.key, p.integer ? std::round(value) : value);
    }
}

} // namespace

struct PluginWindows::Window
{
    std::unique_ptr<QProcess> process;
    Access access;
    std::shared_ptr<const plugins::AudioPluginEntry> entry;
    QByteArray buffer;
    QJsonObject sent; ///< the values the window has
    QString state; ///< the state the window has
    bool editing = false;
    bool writing = false;
};

PluginWindows::PluginWindows(QObject* parent)
    : QObject(parent)
{ }

PluginWindows::~PluginWindows()
{
    // The owner is going away: its edits are not touched any more.
    for (const auto& w : std::as_const(m_windows)) {
        w->editing = false;
        w->process->disconnect(this);
        w->process->kill();
        w->process->waitForFinished(1000);
    }
    m_windows.clear();
}

bool PluginWindows::hasWindow(const QString& type)
{
    if (!AudioPluginRegistry::isPluginType(type))
        return false;
    const auto entry = AudioPluginRegistry::instance().plugin(type);
    return entry && entry->info.hasUi;
}

bool PluginWindows::open(quint64 owner, const EffectInstance& effect, Access access)
{
    const quint64 key = (owner << 24) ^ effect.id;
    if (m_windows.contains(key))
        return true;
    auto w = std::make_shared<Window>();
    w->entry = AudioPluginRegistry::instance().plugin(effect.type);
    if (!w->entry)
        return false;
    w->access = std::move(access);
    w->process = std::make_unique<QProcess>();
    w->process->setProcessChannelMode(QProcess::SeparateChannels);
    w->process->setStandardErrorFile(QProcess::nullDevice());
    connect(w->process.get(), &QProcess::readyReadStandardOutput, this,
        [this, key] { readOutput(key); });
    connect(w->process.get(), &QProcess::finished, this,
        [this, key](int code, QProcess::ExitStatus status) {
            readOutput(key);
            const auto it = m_windows.constFind(key);
            if (it == m_windows.constEnd())
                return;
            if (status == QProcess::CrashExit)
                emit failed(tr("The window of “%1” crashed. The effect and the project are fine.")
                                .arg((*it)->entry->info.name));
            Q_UNUSED(code);
            close(key);
        });
    connect(w->process.get(), &QProcess::errorOccurred, this, [this, key](QProcess::ProcessError e) {
        if (e != QProcess::FailedToStart)
            return;
        emit failed(tr("The plugin window program could not be started."));
        close(key);
    });
    const QString program = m_program.isEmpty()
        ? appdir::helperProgram(QStringLiteral("kinoklip-plugin-ui"))
        : m_program;
    m_windows.insert(key, w);
    w->process->start(program,
        {w->entry->info.format, w->entry->bundlePath, w->entry->info.id,
            w->entry->info.name});
    w->sent = valuesOf(w->entry->info, effect.params);
    w->state = effect.params.statics.value(QLatin1String(audioplug::kStateKey)).toString();
    const QJsonObject first {
        {QStringLiteral("params"), w->sent}, {QStringLiteral("state"), w->state}};
    w->process->write(QJsonDocument(first).toJson(QJsonDocument::Compact) + '\n');
    return true;
}

void PluginWindows::readOutput(quint64 key)
{
    const auto found = m_windows.constFind(key);
    if (found == m_windows.constEnd())
        return;
    const std::shared_ptr<Window> w = *found; // writing may close it
    w->buffer += w->process->readAllStandardOutput();
    for (qsizetype end; (end = w->buffer.indexOf('\n')) >= 0;) {
        const QJsonObject o = QJsonDocument::fromJson(w->buffer.left(end)).object();
        w->buffer.remove(0, end + 1);
        if (o.contains(QLatin1String("error"))) {
            emit failed(tr("The window of “%1” could not be opened: %2")
                            .arg(w->entry->info.name, o[QLatin1String("error")].toString()));
            continue;
        }
        const QJsonObject params = o[QLatin1String("params")].toObject();
        const bool hasState = o.contains(QLatin1String("state"));
        if (!params.isEmpty() || hasState) {
            if (!w->editing) {
                w->access.beginEdit();
                w->editing = true;
            }
            const QString state = o[QLatin1String("state")].toString();
            for (auto it = params.begin(); it != params.end(); ++it)
                w->sent.insert(it.key(), it.value());
            if (hasState)
                w->state = state;
            w->writing = true;
            w->access.write([&](EffectInstance& fx) {
                for (const audioplug::ParamInfo& p : w->entry->info.params) {
                    const auto v = params.constFind(p.key);
                    if (v != params.constEnd())
                        setValue(fx.params, p, v->toDouble());
                }
                if (hasState)
                    fx.params.setStatic(QLatin1String(audioplug::kStateKey), state);
            });
            w->writing = false;
        }
        if (o[QLatin1String("end")].toBool() && w->editing) {
            w->editing = false;
            w->access.endEdit();
        }
    }
}

void PluginWindows::send(Window& w, const EffectInstance& effect)
{
    const QJsonObject now = valuesOf(w.entry->info, effect.params);
    QJsonObject changed;
    for (auto it = now.begin(); it != now.end(); ++it) {
        if (std::fabs(w.sent.value(it.key()).toDouble() - it.value().toDouble()) > 1e-6)
            changed.insert(it.key(), it.value());
    }
    if (changed.isEmpty())
        return;
    w.sent = now;
    w.process->write(
        QJsonDocument(QJsonObject {{QStringLiteral("params"), changed}}).toJson(QJsonDocument::Compact)
        + '\n');
}

void PluginWindows::sync()
{
    const QList<quint64> keys = m_windows.keys();
    for (const quint64 key : keys) {
        const auto found = m_windows.constFind(key);
        if (found == m_windows.constEnd() || (*found)->writing)
            continue;
        const std::shared_ptr<Window> w = *found;
        const std::optional<EffectInstance> fx = w->access.read();
        if (!fx || fx->type != w->entry->fullId) {
            close(key);
            continue;
        }
        // An undone state cannot be put back into a running window: close it.
        if (fx->params.statics.value(QLatin1String(audioplug::kStateKey)).toString() != w->state) {
            close(key);
            continue;
        }
        send(*w, *fx);
    }
}

void PluginWindows::finishEdits()
{
    for (const auto& w : std::as_const(m_windows)) {
        if (w->editing) {
            w->editing = false;
            w->access.endEdit();
        }
    }
}

void PluginWindows::close(quint64 key)
{
    const std::shared_ptr<Window> w = m_windows.take(key);
    if (!w)
        return;
    if (w->editing) {
        w->editing = false;
        w->access.endEdit();
    }
    QProcess* process = w->process.release();
    process->disconnect(this);
    if (process->state() == QProcess::NotRunning) {
        process->deleteLater();
        return;
    }
    // Ask it to go; one that hangs is killed.
    process->write("{\"quit\":true}\n");
    process->closeWriteChannel();
    process->setParent(this);
    connect(process, &QProcess::finished, process, &QObject::deleteLater);
    QTimer::singleShot(2000, process, &QProcess::kill);
}

void PluginWindows::closeAll()
{
    const QList<quint64> keys = m_windows.keys();
    for (const quint64 key : keys)
        close(key);
}

} // namespace kk
