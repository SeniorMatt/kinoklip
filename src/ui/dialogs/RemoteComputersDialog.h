// SPDX-License-Identifier: GPL-3.0-or-later
// RemoteComputersDialog — Deliver page > Render on > Set Up Computers: the computers jobs can be
// rendered on over SSH (export/RemoteRender.h). Nothing secret is asked or stored here: the
// login is the user's own ssh setup (config, keys, agent).
#pragma once

#include "export/RemoteRender.h"

#include <QDialog>

#include <future>

class QLabel;
class QLineEdit;
class QListWidget;
class QPushButton;
class QTimer;

namespace kk {

class RemoteComputersDialog : public QDialog
{
    Q_OBJECT
public:
    explicit RemoteComputersDialog(QWidget* parent = nullptr);
    ~RemoteComputersDialog() override;

    /// The list as edited so far.
    [[nodiscard]] QList<remote::Computer> list() const { return m_list; }
    /// Saves the list; false (with a message in the dialog) when an entry is not usable.
    bool save();
    void accept() override;

private:
    void showCurrent();
    void storeCurrent();
    void test();

    QList<remote::Computer> m_list;
    int m_current = -1;
    QListWidget* m_names = nullptr;
    QList<QLineEdit*> m_fields; ///< name, host, program, folder, shared here, shared there
    QPushButton* m_remove = nullptr;
    QPushButton* m_test = nullptr;
    QLabel* m_message = nullptr;
    QTimer* m_poll = nullptr;
    std::future<QString> m_checking;
};

} // namespace kk
