// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/common/PopOut.h"

#include "app/AppInfo.h"
#include "ui/common/ActionRegistry.h"
#include "ui/common/Icons.h"
#include "ui/common/PanelFrame.h"
#include "ui/common/PanelSplitter.h"

#include <QAction>
#include <QCloseEvent>
#include <QContextMenuEvent>
#include <QMouseEvent>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QLabel>
#include <QLayout>
#include <QMenu>
#include <QScreen>
#include <QSettings>
#include <QSplitter>
#include <QSplitterHandle>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>

#include <algorithm>
#include <cstdlib>
#include <numeric>

namespace kk {

namespace {

constexpr char kPopOut[] = "kkPopOut";       ///< on the panel: its PopOut
constexpr char kStandsFor[] = "kkStandsFor"; ///< on a placeholder: its panel
const QSize kMinFloatSize(240, 160);
constexpr int kGrabWidth = 100; ///< of a restored window, at least this much of its top is on screen
constexpr int kGrabHeight = 30;
constexpr int kHandleSlack = 16;

bool isWayland()
{
    return QGuiApplication::platformName().startsWith(QLatin1String("wayland"));
}

QList<QRect> availableScreens()
{
    QList<QRect> rects;
    if (QScreen* primary = QGuiApplication::primaryScreen())
        rects << primary->availableGeometry();
    for (QScreen* screen : QGuiApplication::screens()) {
        if (screen != QGuiApplication::primaryScreen())
            rects << screen->availableGeometry();
    }
    return rects;
}

QScreen* screenNamed(const QString& name)
{
    for (QScreen* screen : QGuiApplication::screens()) {
        if (screen->name() == name)
            return screen;
    }
    return nullptr;
}

/// Closed by the program or the user; a widget that was only never shown does not count.
bool closed(const QWidget* widget)
{
    return widget->isHidden() && widget->testAttribute(Qt::WA_WState_ExplicitShowHide);
}

/// Nothing to see in @p widget: every child in it is hidden (placeholders are).
bool isEmptyContainer(const QWidget* widget)
{
    const auto children = widget->findChildren<QWidget*>(Qt::FindDirectChildrenOnly);
    return !children.isEmpty()
        && std::all_of(children.begin(), children.end(), [](const QWidget* child) {
               return child->isWindow() || closed(child)
                   || qobject_cast<const QSplitterHandle*>(child);
           });
}

} // namespace

PopOut::PopOut(QWidget* page, const QString& key, QWidget* panel, const QString& title,
    ActionRegistry* actions, Controls controls)
    : QObject(page)
    , m_page(page)
    , m_panel(panel)
    , m_actions(actions)
    , m_key(key)
    , m_title(title)
    , m_windowName(QStringLiteral("Floating_") + key)
    , m_controls(controls)
{
    setObjectName(QStringLiteral("PopOut_") + key);
    panel->setProperty(kPopOut, QVariant::fromValue<QObject*>(this));
    m_action = new QAction(kk::icon(QStringLiteral("window_float")), tr("Pop Out"), this);
    m_action->setObjectName(QStringLiteral("popout:") + key);
    m_action->setToolTip(tr("Open %1 in its own window").arg(title));
    connect(m_action, &QAction::triggered, this, [this] {
        // From a menu the panel may be closed: popping it out opens it.
        if (!m_floating && closed(m_panel))
            m_panel->show();
        setFloating(!m_floating);
    });
    panel->installEventFilter(this);
    page->installEventFilter(this);
    if (auto* frame = qobject_cast<PanelFrame*>(panel); frame && controls == Controls::Automatic) {
        frame->addTitleBarAction(m_action)->setObjectName(QStringLiteral("PanelPopOutButton"));
        frame->titleBar()->installEventFilter(this);
    }
    connect(qGuiApp, &QGuiApplication::screenRemoved, this, [this] {
        // The window system moves windows of a removed screen; make sure none stays outside.
        QTimer::singleShot(0, this, [this] {
            if (m_floating && m_window && !isWayland())
                m_window->setGeometry(fitToScreens(m_window->geometry(), availableScreens()));
        });
    });
}

PopOut::~PopOut() = default;

QWidget* PopOut::ensureWindow()
{
    if (m_window)
        return m_window;
    // A top-level window owned by the page: transient for the main window, gone with the page.
    m_window = new QWidget(m_page, Qt::Window);
    m_window->setObjectName(m_windowName);
    m_window->setAttribute(Qt::WA_QuitOnClose, false);
    // The app name tells the window apart in the task manager and window switcher.
    m_window->setWindowTitle(tr("%1 — %2").arg(m_title, QString::fromLatin1(appinfo::name)));
    auto* layout = new QVBoxLayout(m_window);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    m_window->installEventFilter(this);
    return m_window;
}

void PopOut::buildHeader()
{
    const auto* frame = qobject_cast<const PanelFrame*>(m_panel.data());
    const bool titled = m_controls == Controls::Own || (frame && !frame->titleBar()->isHidden());
    if (!titled && !m_header) {
        m_header = new QWidget(m_window);
        m_header->setObjectName(QStringLiteral("FloatingHeader"));
        auto* row = new QHBoxLayout(m_header);
        row->setContentsMargins(8, 2, 4, 2);
        row->addWidget(new QLabel(m_title, m_header), 1);
        auto* dock = new QToolButton(m_header);
        dock->setDefaultAction(m_action);
        dock->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
        dock->setAutoRaise(true);
        row->addWidget(dock);
        m_header->installEventFilter(this);
        static_cast<QVBoxLayout*>(m_window->layout())->insertWidget(0, m_header);
    }
    if (m_header)
        m_header->setVisible(!titled);
}

void PopOut::setFloating(bool floating)
{
    if (floating == m_floating || !m_panel || !m_page)
        return;
    m_moving = true;
    if (floating)
        lift();
    else
        land();
    m_moving = false;
    m_action->setText(m_floating ? tr("Dock") : tr("Pop Out"));
    m_action->setIcon(kk::icon(
        m_floating ? QStringLiteral("window_dock") : QStringLiteral("window_float")));
    m_action->setToolTip(m_floating ? tr("Dock %1 back into the page").arg(m_title)
                                    : tr("Open %1 in its own window").arg(m_title));
    emit floatingChanged(m_floating);
}

void PopOut::lift()
{
    QWidget* home = m_panel->parentWidget();
    auto* splitter = qobject_cast<QSplitter*>(home);
    if (!splitter && !(home && home->layout()))
        return;
    const bool hidden = closed(m_panel);
    const QSize size = m_panel->size();
    ensureWindow();
    m_placeholder = new QWidget;
    m_placeholder->setObjectName(QStringLiteral("Placeholder_") + m_key);
    m_placeholder->setProperty(kStandsFor, QVariant::fromValue<QObject*>(m_panel.data()));
    if (splitter) {
        const int index = splitter->indexOf(m_panel);
        const int extent = splitter->sizes().value(index);
        m_sizes.clear();
        if (extent > 0 && splitter->isVisible() && !hidden) {
            m_extent = extent;
            m_sizes = splitter->sizes();
        }
        splitter->replaceWidget(index, m_placeholder);
    } else {
        delete home->layout()->replaceWidget(m_panel, m_placeholder);
    }
    m_placeholder->hide();
    m_window->layout()->addWidget(m_panel);
    m_panel->setVisible(!hidden);
    m_floating = true;
    buildHeader();
    if (m_actions)
        m_window->addActions(m_actions->actions()); // shortcuts work in this window too
    if (m_geometry.isValid()) {
        if (isWayland())
            m_window->resize(m_geometry.size());
        else
            m_window->setGeometry(fitToScreens(m_geometry, availableScreens()));
    } else {
        m_window->resize(
            m_floatSize.isValid() ? m_floatSize : size.expandedTo(kMinFloatSize));
    }
    collapseEmptyParents(m_placeholder->parentWidget());
    syncWindow(m_page->isVisible());
}

void PopOut::land()
{
    if (!m_placeholder)
        return;
    if (m_window->isVisible()) {
        m_geometry = m_window->geometry();
        m_screen = m_window->screen()->name();
    }
    const bool hidden = closed(m_panel);
    for (const QPointer<QWidget>& widget : std::as_const(m_collapsed)) {
        if (widget)
            widget->show();
    }
    m_collapsed.clear();
    QWidget* home = m_placeholder->parentWidget();
    if (auto* splitter = qobject_cast<QSplitter*>(home)) {
        const int index = splitter->indexOf(m_placeholder);
        splitter->replaceWidget(index, m_panel);
        m_panel->setVisible(!hidden);
        QList<int> sizes = splitter->sizes();
        // The sizes it left, if the splitter still holds the same panels in about the same room
        // (handles come and go with the panel, hence the slack).
        const int room = std::accumulate(sizes.cbegin(), sizes.cend(), 0);
        const int before = std::accumulate(m_sizes.cbegin(), m_sizes.cend(), 0);
        if (!hidden && m_sizes.size() == sizes.size() && std::abs(room - before) <= kHandleSlack) {
            PanelSplitter::setOpenSizes(splitter, m_sizes);
        } else if (!hidden && m_extent > 0 && index < sizes.size()) {
            // The old size back, taken from (or given to) the largest neighbour.
            int largest = -1;
            for (int i = 0; i < sizes.size(); ++i) {
                if (i != index && sizes[i] > 0 && (largest < 0 || sizes[i] > sizes[largest]))
                    largest = i;
            }
            if (largest >= 0) {
                const int give = std::min(m_extent - sizes[index], sizes[largest] - 1);
                sizes[index] += give;
                sizes[largest] -= give;
                PanelSplitter::setOpenSizes(splitter, sizes);
            }
        }
    } else if (home && home->layout()) {
        delete home->layout()->replaceWidget(m_placeholder, m_panel);
        m_panel->setVisible(!hidden);
    }
    delete m_placeholder;
    m_floating = false;
    m_window->hide();
}

void PopOut::collapseEmptyParents(QWidget* from)
{
    for (QWidget* w = from; w && w != m_page && isEmptyContainer(w); w = w->parentWidget()) {
        if (closed(w))
            break;
        w->hide();
        m_collapsed << w;
    }
}

void PopOut::syncWindow(bool pageShown)
{
    if (!m_floating || !m_window || !m_panel)
        return;
    const bool show = pageShown && !closed(m_panel);
    if (show && !m_window->isVisible()) {
        if (QScreen* screen = screenNamed(m_screen))
            m_window->setScreen(screen);
        m_window->show();
        m_window->raise();
    } else if (!show && m_window->isVisible()) {
        m_geometry = m_window->geometry();
        m_screen = m_window->screen()->name();
        m_window->hide();
    }
}

void PopOut::floatOn(QScreen* screen, const QRect& geometry)
{
    m_geometry = geometry;
    m_screen = screen ? screen->name() : QString();
    if (m_panel && closed(m_panel))
        m_panel->show();
    setFloating(true);
    if (!m_floating)
        return;
    if (screen)
        m_window->setScreen(screen);
    if (isWayland())
        m_window->resize(geometry.size());
    else
        m_window->setGeometry(fitToScreens(geometry, availableScreens()));
}

void PopOut::moveToScreen(QScreen* to)
{
    if (!m_floating || !m_window || !to || m_window->screen() == to)
        return;
    const QRect from = m_window->screen()->availableGeometry();
    const QRect moved = m_window->geometry().translated(
        to->availableGeometry().topLeft() - from.topLeft());
    floatOn(to, fitToScreens(moved, {to->availableGeometry()}));
}

QRect PopOut::fitToScreens(const QRect& wanted, const QList<QRect>& screens)
{
    if (screens.isEmpty())
        return wanted;
    for (const QRect& screen : screens) {
        const QRect top(wanted.x(), wanted.y(), wanted.width(), kGrabHeight);
        const QRect seen = top.intersected(screen);
        if (seen.width() >= std::min(kGrabWidth, wanted.width()) && seen.height() >= kGrabHeight)
            return wanted;
    }
    const QRect screen = screens.first();
    const QSize size = wanted.size().boundedTo(screen.size());
    return QRect(screen.topLeft()
            + QPoint((screen.width() - size.width()) / 2, (screen.height() - size.height()) / 2),
        size);
}

void PopOut::save(QSettings& settings) const
{
    const QString group = QStringLiteral("popout/") + m_key + u'/';
    QRect geometry = m_geometry;
    QString screen = m_screen;
    if (m_floating && m_window && m_window->isVisible()) {
        geometry = m_window->geometry();
        screen = m_window->screen()->name();
    }
    settings.setValue(group + QStringLiteral("floating"), m_floating);
    settings.setValue(group + QStringLiteral("geometry"), geometry);
    settings.setValue(group + QStringLiteral("screen"), screen);
    settings.setValue(group + QStringLiteral("extent"), m_extent);
}

void PopOut::restore(const QSettings& settings)
{
    const QString group = QStringLiteral("popout/") + m_key + u'/';
    if (!settings.contains(group + QStringLiteral("floating")))
        return;
    m_geometry = settings.value(group + QStringLiteral("geometry")).toRect();
    m_screen = settings.value(group + QStringLiteral("screen")).toString();
    const int extent = settings.value(group + QStringLiteral("extent")).toInt();
    if (settings.value(group + QStringLiteral("floating")).toBool())
        setFloating(true);
    m_extent = extent;
}

void PopOut::showContextMenu(const QPoint& global)
{
    auto* menu = new QMenu(m_panel);
    menu->setAttribute(Qt::WA_DeleteOnClose);
    menu->addAction(m_action);
    menu->popup(global);
}

bool PopOut::eventFilter(QObject* watched, QEvent* event)
{
    const QEvent::Type type = event->type();
    if (watched == m_page) {
        // Another page, a hidden or closed main window: the floating windows go with it. A
        // minimised window (spontaneous) leaves them alone.
        if ((type == QEvent::Show || type == QEvent::Hide) && !event->spontaneous())
            syncWindow(type == QEvent::Show);
    } else if (watched == m_panel) {
        if ((type == QEvent::ShowToParent || type == QEvent::HideToParent) && !m_moving && m_page)
            syncWindow(m_page->isVisible());
    } else if (watched == m_window) {
        if (type == QEvent::Close && m_floating) {
            // Closing docks. Later: when the whole application closes, the main window saves
            // the floating state first and then nothing is left to dock.
            QTimer::singleShot(0, this, [this] {
                if (m_page && m_page->window()->isVisible())
                    setFloating(false);
            });
        }
    } else if (type == QEvent::MouseButtonDblClick && m_floating) {
        if (static_cast<QMouseEvent*>(event)->button() == Qt::LeftButton) {
            // Later: docking deletes or moves the widget that has this event.
            QTimer::singleShot(0, this, [this] { setFloating(false); });
            return true;
        }
    } else if (type == QEvent::ContextMenu) {
        showContextMenu(static_cast<QContextMenuEvent*>(event)->globalPos());
        return true;
    }
    return QObject::eventFilter(watched, event);
}

PopOut* PopOut::of(const QWidget* panel)
{
    return panel ? static_cast<PopOut*>(panel->property(kPopOut).value<QObject*>()) : nullptr;
}

bool PopOut::floating(const QWidget* panel)
{
    const PopOut* popOut = of(panel);
    return popOut && popOut->m_floating;
}

bool PopOut::gone(const QWidget* panel)
{
    return panel->isHidden() || floating(panel);
}

QWidget* PopOut::slot(QWidget* panel)
{
    PopOut* popOut = of(panel);
    return popOut && popOut->m_floating && popOut->m_placeholder ? popOut->m_placeholder.data()
                                                                 : panel;
}

QWidget* PopOut::panelIn(QWidget* widget)
{
    auto* panel = widget
        ? static_cast<QWidget*>(widget->property(kStandsFor).value<QObject*>())
        : nullptr;
    return panel ? panel : widget;
}

bool PopOut::within(const QWidget* ancestor, const QWidget* widget)
{
    for (; widget; widget = widget->parentWidget()) {
        if (widget == ancestor)
            return true;
    }
    return false;
}

} // namespace kk
