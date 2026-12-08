// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/common/FontPicker.h"

#include "ui/common/Metrics.h"

#include <QFontDatabase>
#include <QGuiApplication>
#include <QCoreApplication>
#include <QKeyEvent>
#include <QLineEdit>
#include <QListWidget>
#include <QSet>
#include <QVBoxLayout>

namespace kk {

namespace {
constexpr int kPreviewPoints = 13;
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
        f.setPointSize(kPreviewPoints);
        item->setFont(f); // the name is its own preview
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
        if (!m_list->item(i)->isHidden())
            out << m_list->item(i)->text();
    return out;
}

void FontPickerPopup::applyFilter(const QString& text)
{
    QStringList all;
    for (int i = 0; i < m_list->count(); ++i)
        all << m_list->item(i)->text();
    const QStringList shown = FontPicker::matching(all, text);
    QListWidgetItem* first = nullptr;
    // Order is kept (alphabetical); only the visibility changes, so rows keep their fonts.
    const QSet<QString> set(shown.begin(), shown.end());
    for (int i = 0; i < m_list->count(); ++i) {
        QListWidgetItem* item = m_list->item(i);
        const bool show = set.contains(item->text());
        item->setHidden(!show);
        if (show && !first)
            first = item;
    }
    if (first && !text.trimmed().isEmpty()) {
        // The best match: the first name that begins with the text, else the first shown.
        for (int i = 0; i < m_list->count(); ++i) {
            QListWidgetItem* item = m_list->item(i);
            if (!item->isHidden() && item->text().startsWith(text.trimmed(), Qt::CaseInsensitive)) {
                first = item;
                break;
            }
        }
    }
    if (first)
        m_list->setCurrentItem(first);
    else
        m_list->setCurrentItem(nullptr);
}

void FontPickerPopup::accept()
{
    const QListWidgetItem* item = m_list->currentItem();
    if (!item || item->isHidden())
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
