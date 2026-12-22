// SPDX-License-Identifier: GPL-3.0-or-later
// Renaming in item views (issue #107): an item does not paint its name while its editor is open,
// and the editor has an opaque background (a frameless line edit has none of its own).
#pragma once

#include <QAbstractItemView>
#include <QStyledItemDelegate>

namespace kk {

/// True while @p index of the view painting @p option has an open editor.
[[nodiscard]] inline bool isBeingRenamed(const QStyleOptionViewItem& option, const QModelIndex& index)
{
    const auto* view = qobject_cast<const QAbstractItemView*>(option.widget);
    return view && view->indexWidget(index);
}

/// The default item look with the rename behaviour above.
class RenameDelegate : public QStyledItemDelegate
{
public:
    using QStyledItemDelegate::QStyledItemDelegate;

    QWidget* createEditor(
        QWidget* parent, const QStyleOptionViewItem& option, const QModelIndex& index) const override
    {
        QWidget* editor = QStyledItemDelegate::createEditor(parent, option, index);
        if (editor)
            editor->setAutoFillBackground(true);
        return editor;
    }

protected:
    void initStyleOption(QStyleOptionViewItem* option, const QModelIndex& index) const override
    {
        QStyledItemDelegate::initStyleOption(option, index);
        // Only the painting: the editor is placed by the text, so its geometry keeps it.
        if (m_painting && isBeingRenamed(*option, index))
            option->text.clear();
    }

public:
    void paint(QPainter* painter, const QStyleOptionViewItem& option,
        const QModelIndex& index) const override
    {
        m_painting = true;
        QStyledItemDelegate::paint(painter, option, index);
        m_painting = false;
    }

private:
    mutable bool m_painting = false;
};

} // namespace kk
