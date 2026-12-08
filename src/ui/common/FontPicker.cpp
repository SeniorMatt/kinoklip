// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/common/FontPicker.h"

#include "ui/common/Metrics.h"

#include <QFontDatabase>
#include <QGuiApplication>
#include <QCoreApplication>
#include <QKeyEvent>
#include <QLineEdit>
#include <QListWidget>
#include <QHash>
#include <QSet>
#include <QVBoxLayout>

namespace kk {

namespace {
const QSize kPopupSize(300, 380);
} // namespace

FontPicker::FontPicker(QWidget* parent)
    : QToolButton(parent)
{
    setObjectName(QStringLiteral("FontPicker"));
    setToolButtonStyle(Qt::ToolButtonTextOnly);
    setPopupMode(QToolButton::InstantPopup);
    setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed); // shrinks with the Inspector
    setToolTip(tr("Click to search the installed fonts"));
    connect(this, &QToolButton::clicked, this, &FontPicker::openPopup);
}

void FontPicker::setFamily(const QString& family)
{
    m_family = family;
    setText(family.isEmpty() ? tr("Default") : family);
    QFont f = font();
    if (!family.isEmpty())
        f.setFamily(family);
    setFont(f);
}

QStringList FontPicker::matching(const QStringList& families, const QString& text)
{
    const QString needle = text.trimmed();
    if (needle.isEmpty())
        return families;
    QStringList starts, contains;
    for (const QString& name : families) {
        if (name.startsWith(needle, Qt::CaseInsensitive))
            starts << name;
        else if (name.contains(needle, Qt::CaseInsensitive))
            contains << name;
    }
    return starts + contains; // names that begin with the text first
}

void FontPicker::openPopup()
{
    auto* popup = new FontPickerPopup(QFontDatabase::families(), m_family, this);
    popup->setAttribute(Qt::WA_DeleteOnClose);
    connect(popup, &FontPickerPopup::picked, this, [this](const QString& family) {
        setFamily(family);
        emit activated(family);
    });
    popup->move(mapToGlobal(QPoint(0, height())));
    popup->show();
    popup->search()->setFocus();
}

FontPickerPopup::FontPickerPopup(
    const QStringList& families, const QString& current, QWidget* parent)
    : QFrame(parent, Qt::Popup)
{
    setObjectName(QStringLiteral("FontPickerPopup"));
    setFrameShape(QFrame::StyledPanel);
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(
        metrics::kSpaceS, metrics::kSpaceS, metrics::kSpaceS, metrics::kSpaceS);
    m_search = new QLineEdit;
    m_search->setObjectName(QStringLiteral("FontSearch"));
    m_search->setPlaceholderText(tr("Search fonts"));
    m_search->setClearButtonEnabled(true);
    layout->addWidget(m_search);
    m_list = new QListWidget;
    m_list->setObjectName(QStringLiteral("FontList"));
    m_list->setUniformItemSizes(true);
    layout->addWidget(m_list, 1);
    for (const QString& family : families) {
        auto* item = new QListWidgetItem(family, m_list);
        QFont f = m_list->font();
        f.setFamily(family);
        item->setFont(f); // the name is its own preview
        m_items.append(item);
        if (family == current)
            m_list->setCurrentItem(item);
    }
    if (m_list->currentItem())
        m_list->scrollToItem(m_list->currentItem(), QAbstractItemView::PositionAtCenter);
    resize(kPopupSize);
    m_search->installEventFilter(this);
    connect(m_search, &QLineEdit::textChanged, this, &FontPickerPopup::applyFilter);
    connect(m_search, &QLineEdit::returnPressed, this, [this] { accept(); });
    connect(m_list, &QListWidget::itemClicked, this, [this] { accept(); });
    connect(m_list, &QListWidget::itemActivated, this, [this] { accept(); });
}

QStringList FontPickerPopup::shownNames() const
{
    QStringList out;
    for (int i = 0; i < m_list->count(); ++i)
        out << m_list->item(i)->text();
    return out;
}

void FontPickerPopup::applyFilter(const QString& text)
{
    QStringList all;
    for (const QListWidgetItem* item : std::as_const(m_items))
        all << item->text();
    // Names that begin with the text first, then the others that contain it (alphabetical in each).
    const QStringList shown = FontPicker::matching(all, text);
    QHash<QString, QListWidgetItem*> byName;
    for (QListWidgetItem* item : std::as_const(m_items))
        byName.insert(item->text(), item);
    const QString keep = m_list->currentItem() ? m_list->currentItem()->text() : QString();
    while (m_list->count() > 0)
        m_list->takeItem(0);
    for (const QString& name : shown)
        m_list->addItem(byName.value(name));
    QListWidgetItem* best = m_list->count() > 0 ? m_list->item(0) : nullptr;
    if (text.trimmed().isEmpty()) {
        for (QListWidgetItem* item : std::as_const(m_items))
            if (item->text() == keep)
                best = item;
    }
    m_list->setCurrentItem(best);
    if (best)
        m_list->scrollToItem(best, QAbstractItemView::PositionAtCenter);
}

FontPickerPopup::~FontPickerPopup()
{
    // Rows a search took out of the list belong to this popup alone.
    for (QListWidgetItem* item : std::as_const(m_items)) {
        if (!item->listWidget())
            delete item;
    }
}

void FontPickerPopup::accept()
{
    const QListWidgetItem* item = m_list->currentItem();
    if (!item)
        return;
    emit picked(item->text());
    close();
}

bool FontPickerPopup::eventFilter(QObject* watched, QEvent* event)
{
    if (watched == m_search && event->type() == QEvent::KeyPress) {
        const int key = static_cast<QKeyEvent*>(event)->key();
        if (key == Qt::Key_Down || key == Qt::Key_Up || key == Qt::Key_PageDown
            || key == Qt::Key_PageUp) {
            QCoreApplication::sendEvent(m_list, event); // the list skips hidden rows itself
            return true;
        }
    }
    return QFrame::eventFilter(watched, event);
}

} // namespace kk
