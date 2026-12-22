// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/common/MenuSearch.h"

#include <QActionEvent>
#include <QApplication>
#include <QKeyEvent>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMenuBar>
#include <QPalette>
#include <QSet>
#include <QTimer>
#include <QVBoxLayout>
#include <QWidgetAction>

#include <functional>

namespace kk {

namespace {

constexpr int kVisibleRows = 8;
constexpr int kMaxDepth = 8;
constexpr int kHitRole = Qt::UserRole + 1;

bool isSearchField(const QAction* action)
{
    return action->property("kkMenuSearch").toBool();
}

/// True when every word of @p words is in @p haystack.
bool containsAll(const QString& haystack, const QStringList& words)
{
    for (const QString& word : words) {
        if (!haystack.contains(word, Qt::CaseInsensitive))
            return false;
    }
    return true;
}

struct Walk
{
    const QStringList& words;
    QList<menusearch::Hit>& strong; ///< the item's own text has every word
    QList<menusearch::Hit>& weak;   ///< the words need the menu path as well
    QSet<const QMenu*> seen;

    void menu(const QMenu* menu, QList<QPointer<QAction>> chain, const QStringList& path, int depth)
    {
        if (depth > kMaxDepth || seen.contains(menu))
            return;
        seen.insert(menu);
        for (QAction* action : menu->actions()) {
            if (action->isSeparator() || !action->isVisible() || isSearchField(action))
                continue;
            const QString text = menusearch::plainText(action->text());
            if (text.isEmpty())
                continue;
            QList<QPointer<QAction>> next = chain;
            next.append(action);
            menusearch::Hit hit;
            hit.chain = next;
            hit.path = path;
            hit.text = text;
            hit.enabled = action->isEnabled();
            if (containsAll(text, words))
                strong.append(hit);
            else if (containsAll(path.join(QLatin1Char(' ')) + QLatin1Char(' ') + text, words))
                weak.append(hit);
            if (const QMenu* sub = action->menu())
                this->menu(sub, next, path + QStringList(text), depth + 1);
        }
    }
};

} // namespace

namespace menusearch {

QString plainText(const QString& text)
{
    QString plain = text.section(QLatin1Char('\t'), 0, 0);
    plain.replace(QStringLiteral("&&"), QString(QChar(0x1)));
    plain.remove(QLatin1Char('&'));
    plain.replace(QChar(0x1), QLatin1Char('&'));
    return plain.trimmed();
}

QList<Hit> find(const QMenuBar* bar, const QString& query, int limit)
{
    const QStringList words = query.split(QLatin1Char(' '), Qt::SkipEmptyParts);
    if (words.isEmpty() || !bar)
        return {};
    QList<Hit> strong, weak;
    Walk walk {words, strong, weak, {}};
    for (QAction* top : bar->actions()) {
        const QMenu* menu = top->menu();
        if (!menu || top->isSeparator())
            continue;
        const QString title = plainText(top->text());
        // A top-level menu is a result too ("Retime" matches a menu of that name).
        if (!title.isEmpty() && containsAll(title, words)) {
            Hit hit;
            hit.chain = {top};
            hit.text = title;
            hit.enabled = top->isEnabled();
            strong.append(hit);
        }
        walk.menu(menu, {top}, QStringList(title), 1);
    }
    QList<Hit> all = strong + weak;
    if (all.size() > limit)
        all.erase(all.begin() + limit, all.end());
    return all;
}

void reveal(QMenuBar* bar, const Hit& hit)
{
    if (hit.chain.isEmpty() || !hit.chain.first())
        return;
    bar->setActiveAction(hit.chain.first());
    for (qsizetype i = 1; i < hit.chain.size(); ++i) {
        QAction* parent = hit.chain.at(i - 1);
        QAction* item = hit.chain.at(i);
        if (!parent || !item || !parent->menu())
            return;
        parent->menu()->setActiveAction(item);
    }
}

void refreshDynamicMenus(const QMenuBar* bar)
{
    QSet<const QMenu*> seen;
    const std::function<void(QMenu*, int)> visit = [&](QMenu* menu, int depth) {
        if (depth > kMaxDepth || seen.contains(menu))
            return;
        seen.insert(menu);
        if (menu->property("kkDynamicMenu").toBool())
            emit menu->aboutToShow();
        for (QAction* action : menu->actions()) {
            if (QMenu* sub = action->menu())
                visit(sub, depth + 1);
        }
    };
    for (QAction* top : bar->actions()) {
        if (QMenu* menu = top->menu())
            visit(menu, 0);
    }
}

} // namespace menusearch

MenuSearchBox::MenuSearchBox(QMenuBar* bar, QMenu* host, QWidget* parent)
    : QWidget(parent)
    , m_bar(bar)
    , m_host(host)
    , m_edit(new QLineEdit(this))
    , m_list(new QListWidget(this))
{
    setObjectName(QStringLiteral("MenuSearchBox"));
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(6, 4, 6, 4);
    layout->setSpacing(4);
    m_edit->setObjectName(QStringLiteral("MenuSearchField"));
    m_edit->setClearButtonEnabled(true);
    m_edit->setPlaceholderText(tr("Search menus…"));
    m_edit->setAccessibleName(tr("Search menus"));
    m_edit->installEventFilter(this);
    m_list->setObjectName(QStringLiteral("MenuSearchResults"));
    m_list->setFocusPolicy(Qt::NoFocus);
    m_list->setFrameShape(QFrame::NoFrame);
    m_list->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_list->setSelectionMode(QAbstractItemView::SingleSelection);
    m_list->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_list->setTextElideMode(Qt::ElideMiddle);
    m_list->setAccessibleName(tr("Menu search results"));
    // Collapsed until there is something to list (issue #77); refill() sizes it to the rows.
    m_list->hide();
    layout->addWidget(m_edit);
    layout->addWidget(m_list);
    setMinimumWidth(std::max(300, m_edit->fontMetrics().horizontalAdvance(QLatin1Char('x')) * 40));
    setFocusPolicy(Qt::StrongFocus);
    setFocusProxy(m_edit);
    connect(m_edit, &QLineEdit::textChanged, this, [this] { refill(); });
    connect(m_list, &QListWidget::itemClicked, this, [this] { revealCurrent(); });
}

void MenuSearchBox::setQuery(const QString& query)
{
    m_edit->setText(query);
    refill();
}

menusearch::Hit MenuSearchBox::hitAt(int row) const
{
    return row >= 0 && row < m_hits.size() ? m_hits.at(row) : menusearch::Hit();
}

void MenuSearchBox::refill()
{
    m_hits = menusearch::find(m_bar, m_edit->text());
    m_list->clear();
    const QColor disabled = palette().color(QPalette::Disabled, QPalette::Text);
    for (const menusearch::Hit& hit : std::as_const(m_hits)) {
        QString label = hit.text;
        if (!hit.path.isEmpty())
            label += QStringLiteral("   —   ") + hit.path.join(QStringLiteral(" > "));
        auto* item = new QListWidgetItem(label, m_list);
        item->setToolTip(label);
        if (!hit.enabled)
            item->setForeground(disabled);
    }
    if (m_hits.isEmpty() && !m_edit->text().trimmed().isEmpty()) {
        auto* none = new QListWidgetItem(tr("No matching menu items"), m_list);
        none->setFlags(Qt::NoItemFlags);
    } else if (!m_hits.isEmpty()) {
        m_list->setCurrentRow(0);
    }
    // Show the list only when it has rows, as tall as they need (up to kVisibleRows).
    const int rows = std::min<int>(m_list->count(), kVisibleRows);
    const bool wasHidden = m_list->isHidden();
    if (rows == 0) {
        m_list->hide();
    } else {
        const int rowHeight = m_list->fontMetrics().height() + 8;
        m_list->setFixedHeight(rowHeight * rows + 2 * m_list->frameWidth());
        m_list->show();
    }
    if (wasHidden != m_list->isHidden() || rows > 0)
        relayoutHost();
}

void MenuSearchBox::relayoutHost()
{
    // The new height, now: the layout's cached size would only follow with a later event.
    layout()->invalidate();
    layout()->activate();
    updateGeometry();
    // A QMenu keeps the rectangles of its entries until an action changes: a size request from
    // a widget inside it is ignored, and the list was drawn under the entries below. The action
    // change event makes it measure and place every entry again (issue #77).
    if (m_host && m_action) {
        QActionEvent changed(QEvent::ActionChanged, m_action);
        QCoreApplication::sendEvent(m_host, &changed);
    }
}

void MenuSearchBox::move(int delta)
{
    if (m_hits.isEmpty())
        return;
    const int row = std::clamp(m_list->currentRow() + delta, 0, int(m_hits.size()) - 1);
    m_list->setCurrentRow(row);
}

void MenuSearchBox::revealCurrent()
{
    const menusearch::Hit hit = hitAt(m_list->currentRow());
    if (hit.chain.isEmpty())
        return;
    if (m_host)
        m_host->close();
    QPointer<QMenuBar> bar = m_bar;
    // After the Help menu has gone: the menu bar then opens the chosen menu.
    QTimer::singleShot(0, m_bar, [bar, hit] {
        if (bar)
            menusearch::reveal(bar, hit);
    });
}

void MenuSearchBox::chooseCurrent()
{
    const menusearch::Hit hit = hitAt(m_list->currentRow());
    QAction* action = hit.action();
    if (!action)
        return;
    if (!hit.enabled || action->menu() || action->isSeparator()) {
        revealCurrent();
        return;
    }
    if (m_host)
        m_host->close();
    QPointer<QAction> target = action;
    QTimer::singleShot(0, action, [target] {
        while (QWidget* popup = QApplication::activePopupWidget())
            popup->close();
        if (target)
            target->trigger();
    });
}

bool MenuSearchBox::eventFilter(QObject* watched, QEvent* event)
{
    if (watched == m_edit && event->type() == QEvent::KeyPress) {
        const auto* key = static_cast<QKeyEvent*>(event);
        switch (key->key()) {
        case Qt::Key_Down:
            move(1);
            return true;
        case Qt::Key_Up:
            move(-1);
            return true;
        case Qt::Key_PageDown:
            move(kVisibleRows);
            return true;
        case Qt::Key_PageUp:
            move(-kVisibleRows);
            return true;
        case Qt::Key_Return:
        case Qt::Key_Enter:
            chooseCurrent();
            return true;
        default:
            break;
        }
    }
    return QWidget::eventFilter(watched, event);
}

QAction* MenuSearchBox::install(QMenu* help, QMenuBar* bar)
{
    if (!help || !bar)
        return nullptr;
    auto* box = new MenuSearchBox(bar, help);
    auto* action = new QWidgetAction(help);
    box->m_action = action;
    action->setDefaultWidget(box);
    action->setObjectName(QStringLiteral("action:menu_search"));
    action->setProperty("kkMenuSearch", true);
    QAction* first = help->actions().isEmpty() ? nullptr : help->actions().first();
    help->insertAction(first, action);
    help->insertSeparator(first);
    connect(help, &QMenu::aboutToShow, box, [box, help, action] {
        box->m_edit->clear();
        menusearch::refreshDynamicMenus(box->m_bar);
        QTimer::singleShot(0, box, [box, help, action] {
            if (!help->isVisible())
                return;
            help->setActiveAction(action);
            box->m_edit->setFocus(Qt::PopupFocusReason);
        });
    });
    return action;
}

} // namespace kk
