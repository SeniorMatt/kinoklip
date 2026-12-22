// SPDX-License-Identifier: GPL-3.0-or-later
#include "app/HoldTool.h"

#include "core/EditBehaviour.h"
#include "ui/common/ActionRegistry.h"

#include <QAction>
#include <QApplication>
#include <QDialog>
#include <QKeyEvent>
#include <QKeySequence>
#include <QMouseEvent>
#include <QWidget>

namespace kk {

namespace {

constexpr const char* kToolActions[] = {"tool.select", "tool.trim", "tool.blade"};

TimelineTool toolOf(const QString& actionId)
{
    if (actionId == QLatin1String("tool.trim"))
        return TimelineTool::Trim;
    if (actionId == QLatin1String("tool.blade"))
        return TimelineTool::Blade;
    return TimelineTool::Select;
}

} // namespace

HoldTool::HoldTool(QWidget* window, ActionRegistry& actions,
    std::function<TimelineController*()> controller, std::function<bool()> blocked,
    QObject* parent)
    : QObject(parent)
    , m_window(window)
    , m_actions(actions)
    , m_controller(std::move(controller))
    , m_blocked(std::move(blocked))
{
    m_time.start();
    m_clock = [this] { return m_time.elapsed(); };
    for (const char* id : kToolActions) {
        const QString actionId = QLatin1String(id);
        if (!m_actions.contains(actionId))
            continue;
        QAction* a = m_actions.action(actionId);
        a->setAutoRepeat(false); // a held key switches once
        connect(a, &QAction::triggered, this, [this, actionId] { fired(actionId); });
    }
    qApp->installEventFilter(this);
}

bool HoldTool::eventFilter(QObject* watched, QEvent* event)
{
    switch (event->type()) {
    case QEvent::ShortcutOverride: // comes before the shortcut switches the tool
    case QEvent::KeyRelease: {
        auto* key = static_cast<QKeyEvent*>(event);
        if (key->isAutoRepeat())
            break;
        if (event->type() == QEvent::KeyRelease)
            keyReleased(key->key());
        else
            keyPressed(key->key(), key->modifiers() & ~Qt::KeypadModifier);
        break;
    }
    case QEvent::MouseButtonPress:
    case QEvent::MouseButtonDblClick:
        if (m_pending)
            restore(); // the release of the last drag never arrived
        else if (m_key && m_fired)
            m_used = true;
        else
            m_key = 0; // no tool was switched by that key
        break;
    case QEvent::MouseButtonRelease:
        if (m_pending && static_cast<QMouseEvent*>(event)->buttons() == Qt::NoButton) {
            // Queued: the drag ends with the held tool first.
            QMetaObject::invokeMethod(
                this,
                [this] {
                    if (m_pending)
                        restore();
                },
                Qt::QueuedConnection);
        }
        break;
    case QEvent::WindowDeactivate:
    case QEvent::WindowBlocked:
        if (watched == m_window && m_key)
            finish(true);
        break;
    case QEvent::ApplicationDeactivate:
        if (m_key)
            finish(true);
        break;
    case QEvent::Show:
        if (m_key && qobject_cast<QDialog*>(watched))
            finish(true);
        break;
    default:
        break;
    }
    return false;
}

void HoldTool::keyPressed(int key, Qt::KeyboardModifiers modifiers)
{
    if (key == m_key)
        return; // the same press again, on its way up the widgets
    TimelineController* controller = m_controller();
    if (!controller || !EditBehaviour::holdToolKey() || (m_blocked && m_blocked()))
        return;
    const QKeyCombination combination(modifiers, Qt::Key(key));
    for (const char* id : kToolActions) {
        const QString actionId = QLatin1String(id);
        if (!m_actions.contains(actionId))
            continue;
        const QList<QKeySequence> shortcuts = m_actions.action(actionId)->shortcuts();
        for (const QKeySequence& s : shortcuts) {
            if (s.count() != 1 || s[0] != combination)
                continue;
            const qint64 now = m_clock();
            // A second tool key while the first is held: the tool from before both comes back.
            const bool nested = m_key && m_fired && (m_used || now - m_pressedAt >= kHoldMs);
            if (!nested && !m_pending)
                m_previous = controller->tool();
            m_key = key;
            m_action = actionId;
            m_fired = false;
            m_used = QApplication::mouseButtons() != Qt::NoButton;
            m_pending = false;
            m_pressedAt = now;
            return;
        }
    }
}

void HoldTool::fired(const QString& actionId)
{
    if (!m_key || actionId != m_action)
        return;
    m_fired = true;
    m_held = toolOf(actionId);
}

void HoldTool::keyReleased(int key)
{
    if (!m_key || key != m_key)
        return;
    finish(m_used || m_clock() - m_pressedAt >= kHoldMs);
}

void HoldTool::finish(bool back)
{
    m_key = 0;
    if (!back || !m_fired)
        return;
    m_fired = false;
    if (QApplication::mouseButtons() != Qt::NoButton)
        m_pending = true;
    else
        restore();
}

void HoldTool::restore()
{
    m_pending = false;
    TimelineController* controller = m_controller();
    // Another tool was chosen meanwhile (a click on the tool bar): it stays.
    if (controller && controller->tool() == m_held)
        controller->setTool(m_previous);
}

} // namespace kk
