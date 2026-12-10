// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/viewer/SourceDragHandle.h"

#include <QApplication>
#include <QMouseEvent>

namespace kk {

SourceDragHandle::SourceDragHandle(QWidget* parent)
    : QToolButton(parent)
{
    setAutoRaise(true);
    setFocusPolicy(Qt::NoFocus);
    setCursor(Qt::OpenHandCursor);
}

void SourceDragHandle::mousePressEvent(QMouseEvent* event)
{
    if (event->button() == Qt::LeftButton) {
        m_press = event->position().toPoint();
        m_armed = true;
    }
    event->accept(); // never a click
}

void SourceDragHandle::mouseMoveEvent(QMouseEvent* event)
{
    if (m_armed && (event->buttons() & Qt::LeftButton)
        && (event->position().toPoint() - m_press).manhattanLength()
            >= QApplication::startDragDistance()) {
        m_armed = false;
        Q_EMIT dragRequested();
    }
    event->accept();
}

void SourceDragHandle::mouseReleaseEvent(QMouseEvent* event)
{
    m_armed = false;
    event->accept();
}

} // namespace kk
