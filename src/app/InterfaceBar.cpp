// SPDX-License-Identifier: GPL-3.0-or-later
// InterfaceBar implementation: a 3-column grid keeps the title centred whatever the button widths.
#include "app/InterfaceBar.h"
#include "ui/common/UiFonts.h"

#include "ui/common/Metrics.h"
#include "ui/common/SpringLoad.h"
#include "ui/common/SchemeColors.h"
#include "ui/common/StyleTokens.h"

#include <QAbstractButton>
#include <QAction>
#include <QEvent>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QPainter>
#include <QToolButton>

namespace kk {

namespace {
constexpr int kBarHeight = metrics::kInterfaceBarHeight;
constexpr int kIconSize = metrics::kToolIconSize;
} // namespace

InterfaceBar::InterfaceBar(QWidget* parent)
    : ChromeBar(ChromeBar::Fill::Header, ChromeBar::BottomLine, parent)
{
    setObjectName(QStringLiteral("InterfaceBar"));
    setFixedHeight(kBarHeight);

    auto* grid = new QGridLayout(this);
    grid->setContentsMargins(metrics::kSpaceM, 0, metrics::kSpaceM, 0);
    m_left = new QHBoxLayout;
    m_left->setSpacing(metrics::kSpaceXs);
    m_right = new QHBoxLayout;
    m_right->setSpacing(metrics::kSpaceXs);
    m_title = new QLabel(this);
    m_title->setObjectName(QStringLiteral("ProjectTitle"));
    uifonts::bindLabel(m_title, uifonts::Role::Title);
    m_title->setAlignment(Qt::AlignCenter);
    // The timeline's resolution and frame rate, muted, right of the name (issue 30).
    m_info = new QLabel(this);
    m_info->setObjectName(QStringLiteral("ProjectTitleInfo"));
    m_info->setAlignment(Qt::AlignCenter);
    m_info->hide();
    auto* centre = new QWidget(this);
    auto* centreLayout = new QHBoxLayout(centre);
    centreLayout->setContentsMargins(0, 0, 0, 0);
    centreLayout->setSpacing(metrics::kSpaceM);
    centreLayout->addWidget(m_title);
    centreLayout->addWidget(m_info);

    m_remote = new QLabel(tr("Assistant connected"), this);
    m_remote->setObjectName(QStringLiteral("RemoteControlIndicator"));
    m_remote->setToolTip(tr("A local tool (an AI assistant through MCP) is connected and can "
                            "change this project. Each change is one step in Edit > Undo. Switch "
                            "it off in Preferences > Local Control."));
    m_remote->hide();
    m_right->addWidget(m_remote);

    grid->addLayout(m_left, 0, 0, Qt::AlignLeft | Qt::AlignVCenter);
    grid->addWidget(centre, 0, 1, Qt::AlignCenter);
    grid->addLayout(m_right, 0, 2, Qt::AlignRight | Qt::AlignVCenter);
    grid->setColumnStretch(0, 1);
    grid->setColumnStretch(2, 1);
    applyLook();
}

bool InterfaceBar::event(QEvent* event)
{
    const bool handled = ChromeBar::event(event);
    // The lines between the buttons belong to the bar, not to the buttons: when buttons appear, go or
    // move, the lines of the old places have to be painted over too.
    if (event->type() == QEvent::LayoutRequest)
        update();
    return handled;
}

void InterfaceBar::changeEvent(QEvent* event)
{
    ChromeBar::changeEvent(event);
    if (event->type() == QEvent::StyleChange || event->type() == QEvent::PaletteChange)
        applyLook();
}

/// With the Resolve look the bar is R21's 35 px plus its line; otherwise the compact bar.
void InterfaceBar::applyLook()
{
    const bool kk = style::resolveLook();
    setFixedHeight(kk ? style::kInterfaceBarHeight : kBarHeight);
    m_left->setSpacing(kk ? 1 : metrics::kSpaceXs);
    m_right->setSpacing(kk ? 1 : metrics::kSpaceXs);
    if (auto* grid = qobject_cast<QGridLayout*>(layout()))
        grid->setContentsMargins(kk ? 0 : metrics::kSpaceM, 0, kk ? 0 : metrics::kSpaceM, 0);
    QPalette pal = m_info->palette();
    pal.setColor(QPalette::WindowText,
        style::mix(palette().color(QPalette::WindowText), palette().color(QPalette::Window), 0.45));
    if (pal != m_info->palette())
        m_info->setPalette(pal);
    update();
}

/// R21 draws a thin vertical line between the buttons (and after the last one on the left).
void InterfaceBar::paintEvent(QPaintEvent* event)
{
    ChromeBar::paintEvent(event);
    if (!style::resolveLook())
        return;
    QPainter p(this);
    const QColor line = style::mix(schemeColors().header, schemeColors().text, 0.25);
    const int y = 4;
    const int h = height() - 9;
    for (QHBoxLayout* box : {m_left, m_right}) {
        for (int i = 0; i < box->count(); ++i) {
            QWidget* w = box->itemAt(i)->widget();
            if (!w || !w->isVisible() || !qobject_cast<QToolButton*>(w))
                continue;
            // A line before every button of the right group, after every button of the left one.
            const int x = box == m_left ? w->geometry().right() + 1 : w->geometry().left() - 1;
            p.fillRect(QRect(x, y, 1, h), line);
        }
    }
}

void InterfaceBar::addButton(QHBoxLayout* layout, QAction* action)
{
    if (!action)
        return;
    auto* button = new QToolButton(this);
    button->setDefaultAction(action);
    button->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    button->setIconSize(QSize(kIconSize, kIconSize));
    button->setAutoRaise(true); // flat until hovered/checked: the Breeze toolbar look
    button->setFocusPolicy(Qt::NoFocus);
    button->setProperty("kkFrameless", true); // Kinoklip style: brighter text instead of a frame when on
    button->setProperty("kkBarButton", true); // Kinoklip style: R21 padding (Resolve look only)
    layout->addWidget(button);
    m_buttons.insert(action, button);
}

void InterfaceBar::setActionIconOnly(QAction* action)
{
    if (auto* button = qobject_cast<QToolButton*>(m_buttons.value(action)))
        button->setToolButtonStyle(Qt::ToolButtonIconOnly);
}

void InterfaceBar::setActionShown(QAction* action, bool shown)
{
    if (QWidget* button = m_buttons.value(action))
        button->setVisible(shown);
}

void InterfaceBar::enableSpringLoad(QAction* action)
{
    if (auto* button = qobject_cast<QAbstractButton*>(m_buttons.value(action)))
        new SpringLoad(button);
}

void InterfaceBar::addLeftAction(QAction* action)
{
    addButton(m_left, action);
}

void InterfaceBar::addRightAction(QAction* action)
{
    addButton(m_right, action);
}

void InterfaceBar::setRemoteControlClients(int clients)
{
    m_remote->setVisible(clients > 0);
}

void InterfaceBar::setTitle(const QString& title)
{
    m_title->setText(title);
}

void InterfaceBar::setTitleInfo(const QString& info)
{
    m_info->setText(info);
    m_info->setVisible(!info.isEmpty());
}

} // namespace kk
