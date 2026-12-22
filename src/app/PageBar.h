// SPDX-License-Identifier: GPL-3.0-or-later
// PageBar — the strip of page buttons (Media · Edit · Color · Deliver) at the bottom.
#pragma once

#include <QList>
#include <QPointer>
#include "ui/common/ChromeBar.h"

class QAction;
class QHBoxLayout;
class QToolButton;
class QMenu;
class QContextMenuEvent;

namespace kk {

/// Bottom bar with one button per page. Each button shows a page action (checkable, in an
/// exclusive group owned by MainWindow), so clicking, the View menu and Shift+N shortcuts all
/// stay in sync. Object name "PageBar" for the style sheet.
class PageBar : public ChromeBar
{
    Q_OBJECT
public:
    /// Creates an empty bar.
    explicit PageBar(QWidget* parent = nullptr);
    ~PageBar() override;

    /// Appends a button for @p pageAction (icon + text).
    void addPageAction(QAction* pageAction);

    /// Small buttons at the right end (Project Manager, Project Settings in R21's place): each
    /// triggers @p action and shows the icon @p iconName with the action's text as tooltip.
    void addTrailingAction(QAction* action, const QString& iconName);

    /// Icons only (Resolve: right-click > Show Icons Only): no labels, a much shorter bar.
    void setIconsOnly(bool iconsOnly);
    [[nodiscard]] bool iconsOnly() const { return m_iconsOnly; }
    /// Shows or hides the brand, the page buttons and the project buttons. Without them only the
    /// leading widget (the Vim mode line) is left, in a slim bar.
    void setPagesVisible(bool visible);
    [[nodiscard]] bool pagesVisible() const { return m_pagesVisible; }
    /// Actions of the right-click menu (checkable ones show their state); a null entry is a
    /// separator. The menu opens anywhere on the bar.
    void setContextActions(const QList<QAction*>& actions);

    /// The compact drop-down switcher for the menu bar (the current page's icon and name; the
    /// list shows every page with its icon and shortcut, then the context actions). Made on first
    /// use and owned by the bar until MainWindow puts it into the menu bar; deleted with the bar.
    QToolButton* switcherButton();

    /// Puts @p widget at the left end of the bar (the Vim mode line, spec section 83).
    void setLeadingWidget(QWidget* widget);
    /// A widget laid over the whole bar when shown (the Vim `:` line replaces the mode line).
    /// Not owned by the layout; follows the bar's size.
    void setOverlayWidget(QWidget* widget);
    [[nodiscard]] QWidget* overlayWidget() const { return m_overlay; }

protected:
    void resizeEvent(QResizeEvent* event) override;
    void changeEvent(QEvent* event) override;
    bool event(QEvent* event) override;
    void contextMenuEvent(QContextMenuEvent* event) override;

private:
    void applyLook();
    /// Too narrow for everything: the app's name goes first, then the names of the pages (the icons
    /// stay, with their tool tips). They come back when there is room again.
    void fitWidth();
    [[nodiscard]] int labelledWidth(const QToolButton* button) const;
    QPointer<QWidget> m_leading;
    bool m_tight = false; ///< no room for the page names
    QList<QToolButton*> m_pageButtons;
    QHBoxLayout* m_buttons = nullptr;
    QHBoxLayout* m_root = nullptr;
    QWidget* m_brand = nullptr; ///< app icon and name at the left (Kinoklip style)
    QWidget* m_trailing = nullptr; ///< same width as m_brand, so the pages stay centred
    QHBoxLayout* m_trailingLayout = nullptr;
    QList<QToolButton*> m_trailingButtons;
    QWidget* m_overlay = nullptr;
    QList<QAction*> m_pageActions;
    QList<QAction*> m_contextActions;
    QPointer<QToolButton> m_switcher;
    QMenu* m_switcherMenu = nullptr;
    bool m_iconsOnly = false;
    bool m_pagesVisible = true;
    void updateSwitcher();
    void fillSwitcherMenu();
};

} // namespace kk
