// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// In-app update check and, on Windows, the update itself (Help > Check for Updates).
//
// Privacy: nothing here runs, and no network request is made, until the user opens Help > Check
// for Updates or switches on "Check for updates automatically" (off by default).
//
// Design (the approach follows OBS Studio's Windows updater: frontend/utility/AutoUpdateThread.cpp
// asks the release server what is newest, frontend/updater/updater.cpp is a separate program that
// waits for the OBS process id to exit (WaitIfOBS), checks the hash of every downloaded file before
// it touches the installation, and OBS is started again afterwards): here the same steps are done by
// a small PowerShell helper written next to the download (helperScript), because a script needs no
// extra executable in the package and is easy to read and test.
//  1. Two channels. A nightly build (AppInfo::nightlyBuildCommit() not empty) follows the rolling
//     "nightly" GitHub release, every other build follows the newest normal release.
//  2. The release is compared by version (stable) or by the commit in the release text (nightly).
//  3. On Windows the package (installer when the program was installed by it, portable zip
//     otherwise) is downloaded and its SHA-256 compared with the <file>.sha256 published next to it.
//     A mismatch or a missing .sha256 stops the update; the file is deleted.
//  4. The helper waits for this process to exit, installs, and starts the program again; when
//     anything fails it starts the old copy again (the portable swap keeps the old folder until the
//     new one is in place).
// Linux AppImages update through Gear Lever / AppImageUpdate (embedded zsync information), so there
// the dialog only points at the release page. macOS: TODO(macos), see UpdateCheck::platformAsset.
#include <QByteArray>
#include <QNetworkAccessManager>
#include <QObject>
#include <QString>
#include <QUrl>

#include <functional>

class QNetworkReply;

namespace kk::update {

enum class Channel { Stable, Nightly };

/// The channel this build follows: Nightly when the build carries the nightly marker.
Channel currentChannel();

/// Compares "1.17.0" style versions (a leading "v" and a "-beta.1" style suffix are ignored; a
/// suffix sorts before the same version without it). Returns <0, 0, >0.
int compareVersions(const QString& a, const QString& b);

/// True when the release tag ("v1.18.0") is newer than the running version ("1.17.0").
bool isNewerStable(const QString& currentVersion, const QString& releaseTag);

/// The commit in the text of the nightly release ("<!-- kk-nightly-sha: <40 hex> -->"), "" if none.
QString nightlySha(const QString& releaseBody);

/// True when the nightly release's commit differs from this build's short commit.
bool isNewerNightly(const QString& currentShortCommit, const QString& releaseBody);

/// One downloadable file of a release.
struct Asset {
    QString name;
    QUrl url;
};

/// What the newest release on the channel offers.
struct ReleaseInfo {
    bool valid = false;
    bool newer = false;
    Channel channel = Channel::Stable;
    QString label; ///< "1.18.0" or "nightly abc1234"
    QString pageUrl;
    Asset setup;   ///< Windows installer (empty name if the release has none)
    Asset zip;     ///< Windows portable zip
    Asset setupSha, zipSha;
};

/// Reads the GitHub "release" JSON of the channel. `currentVersion` and `currentCommit` are the
/// running build's (displayVersion base, short commit); the result says whether the release is newer.
ReleaseInfo parseRelease(const QByteArray& json, Channel channel, const QString& currentVersion,
                         const QString& currentCommit);

/// First 64-hex-digit token of a "<hex>  <file>" checksum file, lower case; "" if there is none.
QString parseSha256File(const QByteArray& content);

/// SHA-256 of a file as lower-case hex, "" if it cannot be read.
QString sha256OfFile(const QString& path);

/// The PowerShell program that swaps the installation after the app exited (see the header).
/// Parameters: -AppPid -Package -Mode (setup|zip) -InstallDir -Exe -Log.
QString helperScript();

/// Starts the helper detached (Windows only; false elsewhere or when it cannot start).
bool launchHelper(const QString& scriptPath, qint64 appPid, const QString& package, bool setupMode,
                  const QString& installDir, const QString& exe, const QString& logPath);

/// True when a portable copy's folder holds nothing but Kinoklip. The zip update swaps the whole
/// folder, so with anything else in it (projects, footage) the update is not offered.
bool folderIsOnlyKinoklip(const QString& installDir);

/// True when the running program was put there by the installer (unins000.exe next to bin/).
bool installedBySetup();

class Updater : public QObject
{
    Q_OBJECT
public:
    explicit Updater(QObject* parent = nullptr);
    /// API address of the release list; the KINOKLIP_UPDATE_API variable overrides it (tests).
    static QString apiBase();
    /// Asks GitHub for the newest release of the channel. Emits checked().
    void check(Channel channel);
    /// Downloads `file` to `destPath`, then `sha` and compares. Emits downloaded(). A missing or
    /// wrong checksum deletes the file and reports an error.
    void downloadVerified(const QUrl& file, const QUrl& sha, const QString& destPath);
    QNetworkAccessManager* network() { return &m_net; }

signals:
    void checked(const kk::update::ReleaseInfo& info, const QString& error);
    void progress(qint64 received, qint64 total);
    void downloaded(const QString& path, const QString& error);

private:
    void fetch(const QUrl& url, const std::function<void(const QByteArray&, const QString&)>& done,
               bool report);
    QNetworkAccessManager m_net;
};

} // namespace kk::update
Q_DECLARE_METATYPE(kk::update::ReleaseInfo)
