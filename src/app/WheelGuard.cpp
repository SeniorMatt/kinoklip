// SPDX-License-Identifier: GPL-3.0-or-later
#include "app/WheelGuard.h"

#include <QAbstractScrollArea>
#include <QAbstractSlider>
#include <QAbstractSpinBox>
#include <QApplication>
#include <QComboBox>
#include <QEvent>
#include <QPointer>
#include <QScrollBar>
#include <QWheelEvent>

namespace kk::wheelguard {

namespace {

bool isField(const QObject* object)
{
    return qobject_cast<const QComboBox*>(object) || qobject_cast<const QAbstractSpinBox*>(object)
        || (qobject_cast<const QAbstractSlider*>(object) && !qobject_cast<const QScrollBar*>(object));
}

/// The panel around @p field that has something to scroll, else the nearest one, or nullptr.
QAbstractScrollArea* panelOf(const QWidget* field)
{
    QAbstractScrollArea* nearest = nullptr;
    for (QWidget* w = field->parentWidget(); w; w = w->parentWidget()) {
        if (auto* area = qobject_cast<QAbstractScrollArea*>(w)) {
            const QScrollBar* bar = area->verticalScrollBar();
            if (bar && bar->maximum() > bar->minimum())
                return area;
            if (!nearest)
                nearest = area;
        }
        if (w->isWindow())
            break;
    }
    return nearest;
}

class Filter : public QObject
{
public:
    using QObject::QObject;

protected:
    bool eventFilter(QObject* watched, QEvent* event) override
    {
        if (event->type() == QEvent::Polish) {
            // Qt's default gives such a field the focus by the wheel itself.
            if (isField(watched)) {
                auto* field = static_cast<QWidget*>(watched);
                if (field->focusPolicy() == Qt::WheelFocus)
                    field->setFocusPolicy(Qt::StrongFocus);
            }
        } else if (event->type() == QEvent::Wheel && isField(watched)) {
            const auto* field = static_cast<const QWidget*>(watched);
            QAbstractScrollArea* panel = field->hasFocus() ? nullptr : panelOf(field);
            if (panel) {
                // Straight to the panel: Qt does not pass on an event that a filter ignored.
                const auto* wheel = static_cast<const QWheelEvent*>(event);
                QWidget* viewport = panel->viewport();
                QWheelEvent onward(viewport->mapFromGlobal(wheel->globalPosition()),
                    wheel->globalPosition(), wheel->pixelDelta(), wheel->angleDelta(),
                    wheel->buttons(), wheel->modifiers(), wheel->phase(), wheel->inverted(),
                    wheel->source());
                QCoreApplication::sendEvent(viewport, &onward);
                event->accept();
                return true;
            }
        }
        return false;
    }
};

QPointer<Filter> g_filter;

} // namespace

void install(QApplication& app)
{
    if (g_filter)
        return;
    g_filter = new Filter(&app);
    app.installEventFilter(g_filter);
}

} // namespace kk::wheelguard
