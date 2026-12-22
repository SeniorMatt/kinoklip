// SPDX-License-Identifier: GPL-3.0-or-later
// PageBar implementation.
#include "app/PageBar.h"
#include "app/AppInfo.h"

#include "ui/common/Icons.h"
#include "ui/common/Metrics.h"
#include "ui/common/SpringLoad.h"
#include "ui/common/StyleTokens.h"
#include "ui/common/UiFonts.h"

#include <QAction>
#include <algorithm>
#include <functional>
#include <QApplication>
#include <QContextMenuEvent>
#include <QShowEvent>
#include <QMenu>
#include <QMenuBar>
#include <QLabel>
#include <QPixmap>
#include <QEvent>
#include <QTimer>
#include <QHBoxLayout>
#include <QToolButton>

namespace kk {

namespace {
constexpr int kBarHeight = metrics::kPageBarHeight;
constexpr int kIconSize = metrics::kTransportIconSize;
/// Equal button widths keep the seven pages evenly spaced like Resolve's page bar.
constexpr int kButtonMinWidth = 112;
/// Heights of the bar with icons only, and of the slim bar that only carries the Vim mode line.
constexpr int kIconsOnlyHeight = 30;
constexpr int kVimOnlyHeight = 26;
constexpr int kIconsOnlyButtonWidth = 56;
constexpr int kSideWidth = 200; ///< the app name, and as much at the other end: the pages stay centred
constexpr int kLeadingWidth = 260; ///< what the Vim mode line may use
/// The switcher in the menu bar: QMenuBar sizes its row from the corner widget's raw size hint
/// (setFixedHeight does not reach it), so a style whose tool buttons are taller than the menu
/// titles (Breeze) made the whole row taller. The hint is capped by the property kkMaxHeight.
class SwitcherButton final : public QToolButton
{
public:
    using QToolButton::QToolButton;
    [[nodiscard]] QSize sizeHint() const override { return capped(wide(QToolButton::sizeHint())); }
    [[nodiscard]] QSize minimumSizeHint() const override
    {
        return capped(wide(QToolButton::minimumSizeHint()));
    }
    /// What the text of the current page needs, ignoring the width kept for the longest name.
    [[nodiscard]] int ownWidth() const { return QToolButton::sizeHint().width(); }
    /// QMenuBar places its corner widget from sizeHint() (not from the fixed width), so the hint
    /// itself must be as wide as the longest page name: with the hint of "Edit" the wide button
    /// was put at the right edge minus that narrow width and stuck out of the window (issue 23).
    void setKeptWidth(int width)
    {
        m_keptWidth = width;
        setFixedWidth(width);
        updateGeometry();
    }
    [[nodiscard]] int keptWidth() const { return m_keptWidth; }
    /// Called (later) when the font or the style changed: the width the names need is another.
    std::function<void()> onMetricsChanged;

protected:
    void showEvent(QShowEvent* event) override
    {
        QToolButton::showEvent(event);
        if (onMetricsChanged)
            QTimer::singleShot(0, this, [this] { onMetricsChanged(); }); // final font and style are set
    }
    void changeEvent(QEvent* event) override
    {
        QToolButton::changeEvent(event);
        if ((event->type() == QEvent::FontChange || event->type() == QEvent::StyleChange
                || event->type() == QEvent::Polish || event->type() == QEvent::ApplicationFontChange)
            && onMetricsChanged)
            QTimer::singleShot(0, this, [this] { onMetricsChanged(); });
    }

private:
    int m_keptWidth = 0;
    [[nodiscard]] QSize wide(QSize size) const
    {
        size.setWidth(std::max(size.width(), m_keptWidth));
        return size;
    }
    [[nodiscard]] QSize capped(QSize size) const
    {
        const int cap = property("kkMaxHeight").toInt();
        if (cap > 0)
            size.setHeight(std::min(size.height(), cap));
        return size;
    }
};
} // namespace

PageBar::PageBar(QWidget* parent)
    : ChromeBar(ChromeBar::Fill::Header, ChromeBar::TopLine, parent)
{
    setObjectName(QStringLiteral("PageBar"));
    setFixedHeight(kBarHeight);
    m_root = new QHBoxLayout(this);
    m_root->setContentsMargins(metrics::kSpaceM, 0, metrics::kSpaceM, 0);
    // Left: the app icon and name (R21 shows its own name there); right: small project buttons.
    // Both sides get the same width so the page buttons sit in the middle of the window.
    m_brand = new QWidget(this);
    m_brand->setObjectName(QStringLiteral("PageBarBrand"));
    auto* brand = new QHBoxLayout(m_brand);
    brand->setContentsMargins(10, 0, 0, 0);
    brand->setSpacing(6);
    auto* logo = new QLabel(m_brand);
    // The owner's pixel-art icon at its own 16 px size (the nightly build has its own).
    logo->setPixmap(QPixmap(QStringLiteral(":/icons/app/%1-16.png")
            .arg(appinfo::nightlyBuildCommit().isEmpty() ? QStringLiteral("kinoklip")
                                                     : QStringLiteral("kinoklip-nightly"))));
    auto* name = new QLabel(QApplication::applicationDisplayName(), m_brand);
    name->setObjectName(QStringLiteral("PageBarBrandName"));
    name->setFont(uifonts::font(uifonts::Role::SmallEmphasis, name->font()));
    brand->addWidget(logo);
    brand->addWidget(name);
    brand->addStretch(1);
    m_root->addWidget(m_brand);
    m_root->addStretch(1);
    m_buttons = new QHBoxLayout;
    m_buttons->setSpacing(metrics::kSpaceM);
    m_root->addLayout(m_buttons);
    m_root->addStretch(1);
    m_trailing = new QWidget(this);
    m_trailingLayout = new QHBoxLayout(m_trailing);
    m_trailingLayout->setContentsMargins(0, 0, 4, 0);
    m_trailingLayout->setSpacing(14);
    m_trailingLayout->addStretch(1);
    m_root->addWidget(m_trailing);
    m_brand->setFixedWidth(kSideWidth);
    m_trailing->setFixedWidth(kSideWidth);
}

PageBar::~PageBar()
{
    delete m_switcher.data(); // may live in the menu bar by now
}

void PageBar::setIconsOnly(bool iconsOnly)
{
    if (m_iconsOnly == iconsOnly)
        return;
    m_iconsOnly = iconsOnly;
    applyLook();
}

void PageBar::setPagesVisible(bool visible)
{
    m_pagesVisible = visible;
    m_brand->setVisible(visible);
    m_trailing->setVisible(visible);
    for (QToolButton* b : std::as_const(m_pageButtons))
        b->setVisible(visible);
    applyLook();
}

void PageBar::setContextActions(const QList<QAction*>& actions)
{
    m_contextActions = actions;
    if (m_switcher)
        fillSwitcherMenu();
}

void PageBar::contextMenuEvent(QContextMenuEvent* event)
{
    if (m_contextActions.isEmpty())
        return;
    QMenu menu(this);
    for (QAction* action : std::as_const(m_contextActions)) {
        if (action)
            menu.addAction(action);
        else
            menu.addSeparator();
    }
    menu.exec(event->globalPos());
    event->accept();
}

QToolButton* PageBar::switcherButton()
{
    if (m_switcher)
        return m_switcher;
    m_switcher = new SwitcherButton(this);
    m_switcher->setObjectName(QStringLiteral("PageSwitcher"));
    m_switcher->hide();
    m_switcher->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    m_switcher->setPopupMode(QToolButton::InstantPopup);
    m_switcher->setAutoRaise(true);
    m_switcher->setFocusPolicy(Qt::NoFocus);
    m_switcher->setProperty("kkFrameless", true);
    m_switcher->setProperty("kkPageSwitcher", true);
    m_switcher->setToolTip(tr("Switch page"));
    m_switcherMenu = new QMenu(m_switcher);
    m_switcherMenu->setProperty("kkIconChecked", true); // keep the page icon, mark the current page
    m_switcher->setMenu(m_switcherMenu);
    static_cast<SwitcherButton*>(m_switcher.data())->onMetricsChanged = [this] { updateSwitcher(); };
    fillSwitcherMenu();
    updateSwitcher();
    return m_switcher;
}

void PageBar::fillSwitcherMenu()
{
    m_switcherMenu->clear();
    for (QAction* action : std::as_const(m_pageActions))
        m_switcherMenu->addAction(action);
    if (!m_contextActions.isEmpty())
        m_switcherMenu->addSeparator();
    for (QAction* action : std::as_const(m_contextActions)) {
        if (action)
            m_switcherMenu->addAction(action);
        else
            m_switcherMenu->addSeparator();
    }
}

void PageBar::updateSwitcher()
{
    if (!m_switcher)
        return;
    QAction* current = nullptr;
    for (QAction* action : std::as_const(m_pageActions)) {
        if (action->isChecked())
            current = action;
    }
    if (!current && !m_pageActions.isEmpty())
        current = m_pageActions.first();
    if (!current)
        return;
    m_switcher->setIcon(current->icon());
    m_switcher->setIconSize(QSize(14, 14));
    // The button is as wide as the longest page name needs, whichever page it names: it sits in
    // the menu bar's corner, which laid it out once for the name it had then (restarted on Edit,
    // it kept the width of "Edit" and showed "C...g" for Compositing; issue 23).
    auto* button = static_cast<SwitcherButton*>(m_switcher.data());
    int widest = 0;
    for (QAction* action : std::as_const(m_pageActions)) {
        m_switcher->setText(action->iconText());
        widest = std::max(widest, button->ownWidth());
    }
    m_switcher->setText(current->iconText());
    widest = std::max(widest, button->ownWidth());
    const bool wider = button->keptWidth() != widest + 6;
    button->setKeptWidth(widest + 6); // a little air beside the arrow
    m_switcher->updateGeometry();
    // QMenuBar keeps the place it worked out for its corner widget until it is told again.
    if (wider) {
        if (auto* menuBar = qobject_cast<QMenuBar*>(m_switcher->parentWidget())) {
            if (menuBar->cornerWidget(Qt::TopRightCorner) == m_switcher)
                menuBar->setCornerWidget(m_switcher, Qt::TopRightCorner);
        }
    }
    // The menu bar places its corner widget when its own layout runs: ask it to run again.
    if (QWidget* parent = m_switcher->parentWidget()) {
        parent->updateGeometry();
        QCoreApplication::postEvent(parent, new QEvent(QEvent::LayoutRequest));
    }
}

void PageBar::addTrailingAction(QAction* action, const QString& iconName)
{
    auto* button = new QToolButton(m_trailing);
    button->setIcon(kk::icon(iconName));
    button->setIconSize(QSize(14, 14));
    button->setAutoRaise(true);
    button->setFocusPolicy(Qt::NoFocus);
    button->setProperty("kkFrameless", true);
    button->setToolTip(QString(action->text()).remove(QLatin1Char('&')).remove(QChar(0x2026)));
    connect(button, &QToolButton::clicked, action, &QAction::trigger);
    m_trailingLayout->addWidget(button);
    m_trailingButtons.append(button);
}

void PageBar::setLeadingWidget(QWidget* widget)
{
    m_root->insertWidget(0, widget);
    m_leading = widget;
    fitWidth();
}

void PageBar::setOverlayWidget(QWidget* widget)
{
    m_overlay = widget;
    if (m_overlay) {
        m_overlay->setParent(this);
        m_overlay->setGeometry(rect().adjusted(metrics::kSpaceM, 3, -metrics::kSpaceM, -3));
    }
}

int PageBar::labelledWidth(const QToolButton* button) const
{
    const QString name = button->defaultAction() ? button->defaultAction()->iconText() : QString();
    const int text = button->fontMetrics().horizontalAdvance(name);
    return style::kinoklipActive() ? std::max(style::pageButtonWidth(), text + 20)
                                   : std::max(kButtonMinWidth, text + kIconSize + 24);
}

void PageBar::fitWidth()
{
    if (!m_pagesVisible || m_pageButtons.isEmpty())
        return;
    int pages = m_buttons->spacing() * int(m_pageButtons.size() - 1);
    for (const QToolButton* b : std::as_const(m_pageButtons))
        pages += m_iconsOnly ? kIconsOnlyButtonWidth : labelledWidth(b);
    // The mode line keeps a fixed share: its text changes all the time, the bar must not.
    const int leading = m_leading && !m_leading->isHidden() ? kLeadingWidth : 0;
    const bool brand = width() >= leading + 2 * kSideWidth + pages;
    const int buttons = m_trailing->layout()->sizeHint().width();
    const bool tight = width() < leading + (brand ? 2 * kSideWidth : buttons) + pages;
    if (m_brand->isHidden() == brand)
        m_brand->setVisible(brand);
    const int trailing = brand ? kSideWidth : buttons;
    if (m_trailing->minimumWidth() != trailing)
        m_trailing->setFixedWidth(trailing);
    if (tight != m_tight) {
        m_tight = tight;
        applyLook();
    }
}

bool PageBar::event(QEvent* event)
{
    const bool result = QWidget::event(event);
    if (event->type() == QEvent::LayoutRequest)
        fitWidth();
    return result;
}

void PageBar::resizeEvent(QResizeEvent* event)
{
    QWidget::resizeEvent(event);
    fitWidth();
    if (m_overlay)
        m_overlay->setGeometry(rect().adjusted(metrics::kSpaceM, 3, -metrics::kSpaceM, -3));
}

void PageBar::addPageAction(QAction* pageAction)
{
    auto* button = new QToolButton(this);
    button->setDefaultAction(pageAction);
    button->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    button->setIconSize(QSize(kIconSize, kIconSize));
    button->setMinimumWidth(kButtonMinWidth);
    button->setAutoRaise(true); // flat until hovered/checked: the Breeze toolbar look
    button->setFocusPolicy(Qt::NoFocus);
    button->setProperty("kkFrameless", true); // Kinoklip style: white text when current, no frame
    new SpringLoad(button); // hovering a drag over the page switches to it (spec 71)
    m_buttons->addWidget(button);
    m_pageButtons.append(button);
    m_pageActions.append(pageAction);
    // The switcher names the current page; rebuilt lists keep it in step.
    connect(pageAction, &QAction::changed, this, [this] { updateSwitcher(); applyLook(); });
    connect(pageAction, &QAction::toggled, this, [this] { updateSwitcher(); });
    if (m_switcher) {
        fillSwitcherMenu();
        updateSwitcher();
    }
    button->setVisible(m_pagesVisible);
    applyLook();
}

void PageBar::changeEvent(QEvent* event)
{
    ChromeBar::changeEvent(event);
    if (event->type() == QEvent::StyleChange)
        applyLook();
}

/// The Kinoklip style shows Resolve 21's page bar: icon above the label, slim buttons side by
/// side, the current page on near-black with a red underline. Other styles keep the wide
/// icon-beside-text buttons.
void PageBar::applyLook()
{
    const bool kk = style::kinoklipActive();
    const bool iconsOnly = m_iconsOnly || m_tight;
    const int fullHeight = kk ? style::pageBarHeight() : kBarHeight;
    const int barHeight = !m_pagesVisible ? kVimOnlyHeight
        : m_iconsOnly                    ? std::min(fullHeight, kIconsOnlyHeight)
                                         : fullHeight;
    setFixedHeight(barHeight);
    m_buttons->setSpacing(kk ? style::pageButtonGap() : metrics::kSpaceM);
    for (QToolButton* b : std::as_const(m_pageButtons)) {
        b->setProperty("kkPage", kk);
        b->setToolButtonStyle(iconsOnly ? Qt::ToolButtonIconOnly
                : kk                     ? Qt::ToolButtonTextUnderIcon
                                         : Qt::ToolButtonTextBesideIcon);
        const int icon = kk ? style::pageIcon() : kIconSize;
        b->setIconSize(QSize(icon, icon));
        const QString name = b->defaultAction() ? b->defaultAction()->iconText() : QString();
        if (b->defaultAction() && b->defaultAction()->toolTip().isEmpty())
            b->setToolTip(name);
        // Labels under the icons are the 12 px body text, like R21 (cap height 9 px).
        b->setFont(kk ? uifonts::font(style::resolveLook() ? uifonts::Role::Body : uifonts::Role::Tiny, QFont()) : QFont());
        // A longer translation ("Быстрый монтаж") widens its button instead of being elided.
        int pageWidth = style::pageButtonWidth();
        if (kk && !iconsOnly)
            pageWidth = std::max(pageWidth, b->fontMetrics().horizontalAdvance(name) + 20);
        b->setMinimumWidth(iconsOnly ? kIconsOnlyButtonWidth : kk ? pageWidth : kButtonMinWidth);
        b->setMaximumWidth(iconsOnly ? kIconsOnlyButtonWidth : kk ? pageWidth : QWIDGETSIZE_MAX);
        if (kk) {
            b->setFixedHeight(barHeight - 1); // the bar's own top line
        } else {
            b->setMinimumHeight(0);
            b->setMaximumHeight(QWIDGETSIZE_MAX);
        }
        b->update();
    }
}

} // namespace kk
