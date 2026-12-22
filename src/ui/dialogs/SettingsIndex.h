// SPDX-License-Identifier: GPL-3.0-or-later
// SettingsIndex — the settings of the Preferences pages by name, for the command palette
// (spec 335). Nothing is listed by hand: the switches, choices and numbers are read from the
// pages themselves, one page per turn of the event loop, the first time they are asked for.
#pragma once

#include "ui/common/SettingsPages.h"

#include <QObject>
#include <QString>
#include <QTimer>
#include <QVector>

class QWidget;

namespace kk {

/// One switch, choice or number on a preferences page.
struct SettingControl
{
    QString id; ///< object name, else the label; unique on its page
    QString label; ///< as shown ("Standard still duration", "Ripple delete: Close the gap...")
    QWidget* widget = nullptr; ///< the control
    QWidget* labelWidget = nullptr; ///< the form label before it, if any
};

/// The settings on @p page, top to bottom.
[[nodiscard]] QVector<SettingControl> settingControls(QWidget* page);

class SettingsIndex : public QObject
{
    Q_OBJECT
public:
    struct Entry
    {
        QString key; ///< "pageId/controlId", for PreferencesDialog::showSetting()
        QString label;
        QString section; ///< the title of the section (page) in Preferences
    };

    /// @p registry must outlive this; @p window tells when the language changes.
    SettingsIndex(const SettingsPageRegistry& registry, QWidget* window, QObject* parent = nullptr);
    ~SettingsIndex() override;

    [[nodiscard]] bool complete() const { return m_complete; }
    [[nodiscard]] const QVector<Entry>& entries() const { return m_entries; }
    /// Starts collecting if it has not happened yet; ready() follows.
    void collect();

signals:
    void ready();

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    void step();
    void clear();

    const SettingsPageRegistry& m_registry;
    QWidget* m_window = nullptr;
    QWidget* m_holder = nullptr; ///< parent of the page being read (never shown)
    QTimer m_timer;
    QVector<QPair<QString, SettingsPageInfo>> m_queue; ///< section title, page
    QVector<Entry> m_entries;
    bool m_complete = false;
};

} // namespace kk
