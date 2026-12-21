// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Help > Check for Updates: asks the release server (only after this window was opened, or at start
// when the user switched on "Check for updates automatically"), shows what it found and, on
// Windows, offers "Update and Restart" (see UpdateCheck.h for the download, checksum and helper).
#include "app/UpdateCheck.h"

#include <QDialog>

class QCheckBox;
class QDialogButtonBox;
class QLabel;
class QProgressBar;
class QPushButton;

namespace kk::update {

/// Stored choice; off until the user turns it on.
bool autoCheckEnabled();
void setAutoCheckEnabled(bool on);
/// True when the opted-in start-up check is due (enabled and not done within the last day).
bool autoCheckDue();

class UpdateDialog : public QDialog
{
    Q_OBJECT
public:
    explicit UpdateDialog(QWidget* parent = nullptr);
    /// Starts the check (the dialog calls this itself when shown for the first time).
    void startCheck();

private:
    void onChecked(const ReleaseInfo& info, const QString& error);
    void startInstall();
    void onDownloaded(const QString& path, const QString& error);
    void setBusy(bool busy);

    Updater m_updater;
    ReleaseInfo m_info;
    bool m_setupMode = false;
    QLabel* m_status = nullptr;
    QProgressBar* m_bar = nullptr;
    QCheckBox* m_auto = nullptr;
    QPushButton* m_install = nullptr;
    QPushButton* m_page = nullptr;
    QPushButton* m_close = nullptr;
};

/// Quiet start-up check for users who opted in: shows the dialog only when a newer build exists.
void runAutoCheck(QWidget* parent);

} // namespace kk::update
