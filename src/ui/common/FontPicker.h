// SPDX-License-Identifier: GPL-3.0-or-later
// FontPicker — a font field with a searchable list: every family is drawn in its own face, the
// search narrows the list as you type (Resolve's font list; issue 25).
#pragma once

#include <QFrame>
#include <QList>
#include <QStringList>
#include <QToolButton>

class QLineEdit;
class QListWidgetItem;
class QListWidget;

namespace kk {

/// A button that shows the chosen family in its own face and opens a popup with a search field
/// and the list of installed families, each name drawn in that family. Up / Down move through
/// the shown names from the search field, Enter or a click picks one, Escape closes.
///
/// Thread-safety: GUI thread only.
class FontPicker : public QToolButton
{
    Q_OBJECT
public:
    explicit FontPicker(QWidget* parent = nullptr);

    /// The chosen family (it may be one that is not installed: it is shown as it is).
    [[nodiscard]] QString family() const { return m_family; }
    /// Shows @p family without emitting activated().
    void setFamily(const QString& family);
    /// Opens the popup under the button.
    void openPopup();
    /// The names the popup shows for search text @p text (all families when empty), in order.
    [[nodiscard]] static QStringList matching(const QStringList& families, const QString& text);

signals:
    /// A family was picked in the popup.
    void activated(const QString& family);

private:
    QString m_family;
};

/// The popup of a FontPicker (public for tests).
class FontPickerPopup : public QFrame
{
    Q_OBJECT
public:
    FontPickerPopup(const QStringList& families, const QString& current, QWidget* parent = nullptr);
    ~FontPickerPopup() override;

    [[nodiscard]] QLineEdit* search() const { return m_search; }
    [[nodiscard]] QListWidget* list() const { return m_list; }
    /// Names of the rows that are shown now.
    [[nodiscard]] QStringList shownNames() const;

signals:
    void picked(const QString& family);

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    void applyFilter(const QString& text);
    /// Every row in alphabetical order; the rows not in the list at the moment are still owned
    /// here (a search takes them out and puts the matches back, best first).
    QList<QListWidgetItem*> m_items;
    void accept();

    QLineEdit* m_search = nullptr;
    QListWidget* m_list = nullptr;
};

} // namespace kk
