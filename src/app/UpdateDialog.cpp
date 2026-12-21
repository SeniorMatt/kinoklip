// SPDX-License-Identifier: GPL-3.0-or-later
#include "app/UpdateDialog.h"

#include "app/AppInfo.h"

#include <QCheckBox>
#include <QCoreApplication>
#include <QDateTime>
#include <QDesktopServices>
#include <QDir>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QLabel>
#include <QProgressBar>
#include <QPushButton>
#include <QSettings>
#include <QStandardPaths>
#include <QTimer>
#include <QVBoxLayout>

namespace kk::update {

namespace {
constexpr const char* kAutoKey = "updates/autoCheck";
constexpr const char* kLastKey = "updates/lastCheck";
} // namespace

bool autoCheckEnabled()
{
    return QSettings().value(QLatin1String(kAutoKey), false).toBool();
}

void setAutoCheckEnabled(bool on)
{
    QSettings().setValue(QLatin1String(kAutoKey), on);
}

bool autoCheckDue()
{
    if (!autoCheckEnabled())
        return false;
    const qint64 last = QSettings().value(QLatin1String(kLastKey), 0).toLongLong();
    return QDateTime::currentSecsSinceEpoch() - last > 24 * 3600;
}

UpdateDialog::UpdateDialog(QWidget* parent) : QDialog(parent)
{
    setWindowTitle(tr("Check for Updates"));
    setMinimumWidth(420);
    auto* lay = new QVBoxLayout(this);
    m_status = new QLabel(this);
    m_status->setWordWrap(true);
    m_status->setTextFormat(Qt::PlainText);
    lay->addWidget(m_status);
    m_bar = new QProgressBar(this);
    m_bar->setRange(0, 0);
    lay->addWidget(m_bar);
    m_auto = new QCheckBox(tr("Check for updates automatically"), this);
    m_auto->setToolTip(tr("Off by default. When on, Kinoklip asks GitHub once a day, a few seconds after start."));
    m_auto->setChecked(autoCheckEnabled());
    connect(m_auto, &QCheckBox::toggled, this, [](bool on) { setAutoCheckEnabled(on); });
    lay->addWidget(m_auto);

    auto* row = new QHBoxLayout;
    row->addStretch(1);
    m_install = new QPushButton(tr("Update and Restart"), this);
    m_page = new QPushButton(tr("Open Release Page"), this);
    m_close = new QPushButton(tr("Close"), this);
    row->addWidget(m_install);
    row->addWidget(m_page);
    row->addWidget(m_close);
    lay->addLayout(row);
    m_install->hide();
    m_page->hide();
    connect(m_close, &QPushButton::clicked, this, &QDialog::reject);
    connect(m_page, &QPushButton::clicked, this, [this] { QDesktopServices::openUrl(QUrl(m_info.pageUrl)); });
    connect(m_install, &QPushButton::clicked, this, &UpdateDialog::startInstall);
    connect(&m_updater, &Updater::checked, this, &UpdateDialog::onChecked);
    connect(&m_updater, &Updater::downloaded, this, &UpdateDialog::onDownloaded);
    connect(&m_updater, &Updater::progress, this, [this](qint64 got, qint64 total) {
        m_bar->setRange(0, total > 0 ? 1000 : 0);
        if (total > 0)
            m_bar->setValue(int(got * 1000 / total));
    });
    QTimer::singleShot(0, this, &UpdateDialog::startCheck);
}

void UpdateDialog::setBusy(bool busy)
{
    m_bar->setVisible(busy);
    m_install->setEnabled(!busy);
    m_page->setEnabled(!busy);
}

void UpdateDialog::startCheck()
{
    setBusy(true);
    m_bar->setRange(0, 0);
    m_install->hide();
    m_page->hide();
    m_status->setText(tr("Checking for a newer version…"));
    QSettings().setValue(QLatin1String(kLastKey), QDateTime::currentSecsSinceEpoch());
    m_updater.check(currentChannel());
}

void UpdateDialog::onChecked(const ReleaseInfo& info, const QString& error)
{
    m_info = info;
    setBusy(false);
    if (!error.isEmpty() || !info.valid) {
        m_status->setText(tr("Could not check for updates: %1").arg(error.isEmpty() ? tr("no release found") : error));
        return;
    }
    if (!info.newer) {
        m_status->setText(tr("Kinoklip is up to date (%1).").arg(appinfo::displayVersion()));
        return;
    }
    QString text = tr("A newer version is available: %1.").arg(info.label);
    m_page->show();
#ifdef Q_OS_WIN
    m_setupMode = installedBySetup() && !info.setup.name.isEmpty();
    const bool haveFile = m_setupMode ? !info.setupSha.name.isEmpty() : (!info.zip.name.isEmpty() && !info.zipSha.name.isEmpty());
    const bool folderSafe = m_setupMode
        || folderIsOnlyKinoklip(QDir::cleanPath(QCoreApplication::applicationDirPath() + QStringLiteral("/..")));
    if (haveFile && !folderSafe)
        text += QLatin1Char('\n') + tr("Your own files are in Kinoklip's folder, so it is not updated from here. Move them out, or download the new version from the release page.");
    else if (haveFile)
        m_install->show();
    else
        text += QLatin1Char('\n') + tr("This release has no checksummed package, so it cannot be installed from here.");
#else
    text += QLatin1Char('\n') + tr("On Linux, update the AppImage with Gear Lever or AppImageUpdate; other systems: open the release page.");
#endif
    m_status->setText(text);
}

void UpdateDialog::startInstall()
{
    const Asset& file = m_setupMode ? m_info.setup : m_info.zip;
    const Asset& sha = m_setupMode ? m_info.setupSha : m_info.zipSha;
    QDir dir(QStandardPaths::writableLocation(QStandardPaths::TempLocation) + QStringLiteral("/kinoklip-update"));
    dir.removeRecursively();
    dir.mkpath(QStringLiteral("."));
    setBusy(true);
    m_install->hide();
    m_page->hide();
    m_status->setText(tr("Downloading %1…").arg(file.name));
    m_updater.downloadVerified(file.url, sha.url, dir.filePath(file.name));
}

void UpdateDialog::onDownloaded(const QString& path, const QString& error)
{
    if (!error.isEmpty()) {
        setBusy(false);
        m_page->show();
        m_status->setText(tr("The update was not installed: %1").arg(error));
        return;
    }
    // Close the main window first: when the user cancels a "save changes?" question, stop here.
    QWidget* win = parentWidget() ? parentWidget()->window() : nullptr;
    if (win) {
        win->close();
        if (win->isVisible()) {
            setBusy(false);
            m_status->setText(tr("Update cancelled. The downloaded file is checked and ready; run Update and Restart again."));
            m_install->show();
            return;
        }
    }
    const QString script = QFileInfo(path).absolutePath() + QStringLiteral("/kinoklip-update.ps1");
    const QString appDir = QCoreApplication::applicationDirPath();
    const bool started = launchHelper(script, QCoreApplication::applicationPid(), path, m_setupMode,
                                               QDir::cleanPath(appDir + QStringLiteral("/..")),
                                               QCoreApplication::applicationFilePath(),
                                               QFileInfo(path).absolutePath() + QStringLiteral("/update.log"));
    if (!started) {
        setBusy(false);
        m_page->show();
        m_status->setText(tr("Could not start the update helper. Install the downloaded file by hand: %1").arg(QDir::toNativeSeparators(path)));
        return;
    }
    QCoreApplication::quit();
}

void runAutoCheck(QWidget* parent)
{
    if (!autoCheckDue())
        return;
    auto* up = new Updater(parent);
    QObject::connect(up, &Updater::checked, parent, [up, parent](const ReleaseInfo& info, const QString& err) {
        up->deleteLater();
        if (!err.isEmpty() || !info.valid || !info.newer)
            return;
        auto* dlg = new UpdateDialog(parent);
        dlg->setAttribute(Qt::WA_DeleteOnClose);
        dlg->open();
    });
    QSettings().setValue(QLatin1String(kLastKey), QDateTime::currentSecsSinceEpoch());
    up->check(currentChannel());
}

} // namespace kk::update
