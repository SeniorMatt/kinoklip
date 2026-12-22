// SPDX-License-Identifier: GPL-3.0-or-later
// MenuSearch — the search field at the top of the Help menu (issue #77), as in DaVinci Resolve and
// the macOS Help menu: typing lists every item of every menu of the menu bar (submenus and
// entries added later, such as plugin scripts and layout presets, included) with its menu path;
// Up / Down choose a result, a click opens the menu path and highlights the item, Enter
// triggers it.
#pragma once

#include <QAction>
#include <QList>
#include <QPointer>
#include <QString>
#include <QStringList>
#include <QWidget>

class QLineEdit;
class QListWidget;
class QListWidgetItem;
class QMenu;
class QMenuBar;

namespace kk {

namespace menusearch {

/// One matching menu item: the chain of actions from the menu bar's entry down to the item.
struct Hit
{
    QList<QPointer<QAction>> chain; ///< [0] is in the menu bar, the last one is the item
    QStringList path;               ///< texts of the menus above the item, without mnemonics
    QString text;                   ///< the item's text, without mnemonic and shortcut
    bool enabled = true;            ///< false: shown greyed, opened but never triggered
    [[nodiscard]] QAction* action() const { return chain.isEmpty() ? nullptr : chain.last(); }
};

/// Menu text without mnemonic ("&Retime" -> "Retime") and shortcut part.
[[nodiscard]] QString plainText(const QString& text);

/// Items of @p bar whose text contains every word of @p query (case-insensitive); items whose
/// menu path completes the words come after those that match by their own text. Separators,
/// hidden entries and actions marked with the property "kkMenuSearch" (the field itself) are
/// skipped. At most @p limit hits.
[[nodiscard]] QList<Hit> find(const QMenuBar* bar, const QString& query, int limit = 60);

/// Opens the menu of @p hit in @p bar, then each submenu on the way, and highlights the item.
void reveal(QMenuBar* bar, const Hit& hit);

/// Asks every menu marked "kkDynamicMenu" (recent files, layout presets, scripts) to fill itself.
void refreshDynamicMenus(const QMenuBar* bar);

} // namespace menusearch

/// The widget in the Help menu: a line edit and the list of results.
class MenuSearchBox : public QWidget
{
    Q_OBJECT
public:
    MenuSearchBox(QMenuBar* bar, QMenu* host, QWidget* parent = nullptr);

    [[nodiscard]] QLineEdit* lineEdit() const { return m_edit; }
    [[nodiscard]] QListWidget* results() const { return m_list; }
    /// Sets the query and fills the list.
    void setQuery(const QString& query);
    /// Hit shown in row @p row (an empty one past the end).
    [[nodiscard]] menusearch::Hit hitAt(int row) const;
    /// Closes the Help menu, then opens the menu path of the current row and highlights it.
    void revealCurrent();
    /// Enter: closes the menus and triggers the current row's action (an entry that is
    /// disabled or a submenu is opened instead).
    void chooseCurrent();

    /// Installs the field as the first entry of @p help (a separator follows) and returns its
    /// action. The action has the property "kkMenuSearch".
    static QAction* install(QMenu* help, QMenuBar* bar);

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    void refill();
    void relayoutHost();
    void move(int delta);

    QMenuBar* m_bar;
    QPointer<QMenu> m_host;
    QPointer<QAction> m_action; ///< the menu entry that shows this widget
    QLineEdit* m_edit;
    QListWidget* m_list;
    QList<menusearch::Hit> m_hits;
};

} // namespace kk
