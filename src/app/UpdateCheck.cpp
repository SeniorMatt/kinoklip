// SPDX-License-Identifier: GPL-3.0-or-later
#include "UpdateCheck.h"

#include "AppInfo.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QProcess>
#include <QRegularExpression>

#include <QSet>

#include <algorithm>
#include <functional>
#include <memory>

namespace kk::update {

namespace {
constexpr const char* kApi = "https://api.github.com/repos/SeniorMatt/kinoklip/releases";

QStringList numbers(const QString& v, QString* suffix)
{
    QString s = v.trimmed();
    if (s.startsWith(QLatin1Char('v')))
        s.remove(0, 1);
    const int dash = s.indexOf(QLatin1Char('-'));
    if (suffix)
        *suffix = dash < 0 ? QString() : s.mid(dash + 1);
    if (dash >= 0)
        s.truncate(dash);
    // "1.17.0 nightly (abc1234)" style display strings: keep the first word only
    const int space = s.indexOf(QLatin1Char(' '));
    if (space >= 0)
        s.truncate(space);
    return s.split(QLatin1Char('.'), Qt::SkipEmptyParts);
}
} // namespace

Channel currentChannel()
{
    return appinfo::nightlyBuildCommit().isEmpty() ? Channel::Stable : Channel::Nightly;
}

int compareVersions(const QString& a, const QString& b)
{
    // 0.18.0 follows 1.17.x: the numbers went back below 1.0 there (docs/releases/readme.md).
    const auto era = [](const QStringList& v) {
        const int major = v.value(0).toInt();
        return major >= 2 ? 3 : major == 1 ? 1 : v.value(1).toInt() >= 18 ? 2 : 0;
    };
    const int ea = era(numbers(a, nullptr)), eb = era(numbers(b, nullptr));
    if (ea != eb)
        return ea < eb ? -1 : 1;
    QString sa, sb;
    const QStringList na = numbers(a, &sa), nb = numbers(b, &sb);
    const int n = qMax(na.size(), nb.size());
    for (int i = 0; i < n; ++i) {
        const int x = i < na.size() ? na[i].toInt() : 0;
        const int y = i < nb.size() ? nb[i].toInt() : 0;
        if (x != y)
            return x < y ? -1 : 1;
    }
    if (sa.isEmpty() != sb.isEmpty())
        return sa.isEmpty() ? 1 : -1; // 1.0.0 is newer than 1.0.0-beta.1
    return 0;
}

bool isNewerStable(const QString& currentVersion, const QString& releaseTag)
{
    return compareVersions(currentVersion, releaseTag) < 0;
}

QString nightlySha(const QString& releaseBody)
{
    static const QRegularExpression re(QStringLiteral("kk-nightly-sha:\\s*([0-9a-f]{40})"));
    const auto m = re.match(releaseBody);
    return m.hasMatch() ? m.captured(1) : QString();
}

bool isNewerNightly(const QString& currentShortCommit, const QString& releaseBody)
{
    const QString sha = nightlySha(releaseBody);
    if (sha.isEmpty() || currentShortCommit.size() < 7)
        return false;
    return !sha.startsWith(currentShortCommit.toLower());
}

ReleaseInfo parseRelease(const QByteArray& json, Channel channel, const QString& currentVersion,
                         const QString& currentCommit)
{
    ReleaseInfo info;
    info.channel = channel;
    const QJsonObject o = QJsonDocument::fromJson(json).object();
    if (o.isEmpty() || o.value(QLatin1String("tag_name")).toString().isEmpty())
        return info;
    const QString tag = o.value(QLatin1String("tag_name")).toString();
    const QString body = o.value(QLatin1String("body")).toString();
    info.pageUrl = o.value(QLatin1String("html_url")).toString();
    if (channel == Channel::Nightly) {
        const QString sha = nightlySha(body);
        if (sha.isEmpty())
            return info;
        info.label = QStringLiteral("nightly ") + sha.left(7);
        info.newer = isNewerNightly(currentCommit, body);
    } else {
        info.label = tag.startsWith(QLatin1Char('v')) ? tag.mid(1) : tag;
        info.newer = isNewerStable(currentVersion, tag);
    }
    const QString prefix = channel == Channel::Nightly ? QStringLiteral("KinoklipNightly") : QStringLiteral("Kinoklip");
    const QString setupName = prefix + QStringLiteral("-windows-x86_64-setup.exe");
    const QString zipName = prefix + QStringLiteral("-windows-x86_64.zip");
    const QJsonArray assets = o.value(QLatin1String("assets")).toArray();
    auto find = [&](const QString& name, Asset& dst) {
        for (const auto& v : assets) {
            const QJsonObject a = v.toObject();
            if (a.value(QLatin1String("name")).toString() == name) {
                dst.name = name;
                dst.url = QUrl(a.value(QLatin1String("browser_download_url")).toString());
            }
        }
    };
    find(setupName, info.setup);
    find(setupName + QStringLiteral(".sha256"), info.setupSha);
    find(zipName, info.zip);
    find(zipName + QStringLiteral(".sha256"), info.zipSha);
    info.valid = true;
    return info;
}

QString parseSha256File(const QByteArray& content)
{
    static const QRegularExpression re(QStringLiteral("(?:^|\\s)([0-9a-fA-F]{64})(?:\\s|$)"));
    const auto m = re.match(QString::fromUtf8(content));
    return m.hasMatch() ? m.captured(1).toLower() : QString();
}

QString sha256OfFile(const QString& path)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        return {};
    QCryptographicHash h(QCryptographicHash::Sha256);
    if (!h.addData(&f))
        return {};
    return QString::fromLatin1(h.result().toHex());
}

QString helperScript()
{
    return QStringLiteral(R"PS(# Kinoklip updater helper: written by the program, run after it exited. Log: -Log.
param([int]$AppPid, [string]$Package, [string]$Mode, [string]$InstallDir, [string]$Exe, [string]$Log)
$ErrorActionPreference = 'Stop'
function Log($m) { Add-Content -LiteralPath $Log -Value ((Get-Date -Format s) + ' ' + $m) }
try {
    Log "waiting for process $AppPid"
    try { Wait-Process -Id $AppPid -Timeout 120 -ErrorAction SilentlyContinue } catch {}
    if (Get-Process -Id $AppPid -ErrorAction SilentlyContinue) { throw 'the program did not exit' }
    if ($Mode -eq 'setup') {
        $p = Start-Process -FilePath $Package -ArgumentList '/VERYSILENT','/SUPPRESSMSGBOXES','/NORESTART' -Wait -PassThru
        if ($p.ExitCode -ne 0) { throw "the installer exited with code $($p.ExitCode)" }
    } else {
        # Fresh names: a folder that is already there is never touched.
        $stamp = Get-Date -Format 'yyyyMMdd-HHmmss'
        $stage = "$InstallDir.kinoklip-new-$stamp"
        $old = "$InstallDir.kinoklip-old-$stamp"
        Expand-Archive -LiteralPath $Package -DestinationPath $stage -Force
        $inner = Get-ChildItem -LiteralPath $stage -Directory | Select-Object -First 1
        if (-not $inner -or -not (Test-Path -LiteralPath (Join-Path $inner.FullName 'bin\kinoklip.exe'))) {
            Remove-Item -LiteralPath $stage -Recurse -Force -ErrorAction SilentlyContinue
            throw 'the package has no bin\kinoklip.exe'
        }
        # The whole folder is swapped, so it must hold nothing but the program.
        $foreign = Get-ChildItem -LiteralPath $InstallDir -Force | Where-Object { -not (Test-Path -LiteralPath (Join-Path $inner.FullName $_.Name)) }
        if ($foreign) {
            Remove-Item -LiteralPath $stage -Recurse -Force -ErrorAction SilentlyContinue
            throw "other files in the program folder: $($foreign.Name -join ', ')"
        }
        Move-Item -LiteralPath $InstallDir -Destination $old
        try { Move-Item -LiteralPath $inner.FullName -Destination $InstallDir }
        catch { Move-Item -LiteralPath $old -Destination $InstallDir; throw }
        Remove-Item -LiteralPath $stage -Recurse -Force -ErrorAction SilentlyContinue
        # The old copy goes to the Recycle Bin, never away for good: somebody may have put a file into it.
        try {
            Add-Type -AssemblyName Microsoft.VisualBasic
            [Microsoft.VisualBasic.FileIO.FileSystem]::DeleteDirectory($old, 'OnlyErrorDialogs', 'SendToRecycleBin')
        } catch { Log "the old copy stays in ${old}: $_" }
    }
    Log 'updated'
} catch {
    Log ('update failed, starting the old copy: ' + $_)
}
Start-Process -FilePath $Exe
)PS");
}

bool launchHelper(const QString& scriptPath, qint64 appPid, const QString& package, bool setupMode,
                  const QString& installDir, const QString& exe, const QString& logPath)
{
#ifdef Q_OS_WIN
    QFile f(scriptPath);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate))
        return false;
    // Windows PowerShell 5 reads a script without a byte order mark as ANSI: write one.
    f.write("\xEF\xBB\xBF");
    f.write(helperScript().toUtf8());
    f.close();
    const QStringList args = {QStringLiteral("-NoProfile"), QStringLiteral("-ExecutionPolicy"), QStringLiteral("Bypass"),
                              QStringLiteral("-WindowStyle"), QStringLiteral("Hidden"), QStringLiteral("-File"), scriptPath,
                              QStringLiteral("-AppPid"), QString::number(appPid), QStringLiteral("-Package"),
                              QDir::toNativeSeparators(package), QStringLiteral("-Mode"),
                              setupMode ? QStringLiteral("setup") : QStringLiteral("zip"), QStringLiteral("-InstallDir"),
                              QDir::toNativeSeparators(installDir), QStringLiteral("-Exe"), QDir::toNativeSeparators(exe),
                              QStringLiteral("-Log"), QDir::toNativeSeparators(logPath)};
    return QProcess::startDetached(QStringLiteral("powershell.exe"), args);
#else
    Q_UNUSED(scriptPath) Q_UNUSED(appPid) Q_UNUSED(package) Q_UNUSED(setupMode) Q_UNUSED(installDir)
    Q_UNUSED(exe) Q_UNUSED(logPath)
    return false; // TODO(macos): a shell helper that swaps the .app bundle, same steps as above
#endif
}

bool folderIsOnlyKinoklip(const QString& installDir)
{
    static const QSet<QString> ours {QStringLiteral("bin"), QStringLiteral("lib"), QStringLiteral("share"),
        QStringLiteral("license.md"), QStringLiteral("attribution.md"),
        QStringLiteral("licence-onnxruntime.txt"), QStringLiteral("third-party-onnxruntime.txt")};
    const QStringList entries
        = QDir(installDir).entryList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot);
    return !entries.isEmpty() && std::all_of(entries.begin(), entries.end(), [](const QString& e) { return ours.contains(e); });
}

bool installedBySetup()
{
    // <install>/bin/kinoklip.exe and <install>/unins000.exe (Inno Setup, packaging/windows/kinoklip.iss)
    return QFileInfo::exists(QDir::cleanPath(QCoreApplication::applicationDirPath() + QStringLiteral("/../unins000.exe")));
}

Updater::Updater(QObject* parent) : QObject(parent) {}

QString Updater::apiBase()
{
    const QString v = qEnvironmentVariable("KINOKLIP_UPDATE_API");
    return v.isEmpty() ? QString::fromLatin1(kApi) : v;
}

void Updater::fetch(const QUrl& url, const std::function<void(const QByteArray&, const QString&)>& done, bool report)
{
    QNetworkRequest req(url);
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    req.setRawHeader("Accept", "application/vnd.github+json");
    req.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("Kinoklip-update-check"));
    QNetworkReply* reply = m_net.get(req);
    if (report)
        connect(reply, &QNetworkReply::downloadProgress, this, &Updater::progress);
    connect(reply, &QNetworkReply::finished, this, [reply, done] {
        const QByteArray data = reply->error() == QNetworkReply::NoError ? reply->readAll() : QByteArray();
        const QString err = reply->error() == QNetworkReply::NoError ? QString() : reply->errorString();
        reply->deleteLater();
        done(data, err);
    });
}

void Updater::check(Channel channel)
{
    const QUrl url(apiBase() + (channel == Channel::Nightly ? QStringLiteral("/tags/nightly") : QStringLiteral("/latest")));
    fetch(
        url,
        [this, channel](const QByteArray& data, const QString& err) {
            if (!err.isEmpty()) {
                emit checked({}, err);
                return;
            }
            const QString ver = QLatin1String(appinfo::version);
            const ReleaseInfo info = parseRelease(data, channel, ver, appinfo::nightlyBuildCommit());
            emit checked(info, info.valid ? QString() : tr("The answer of the update server could not be read."));
        },
        false);
}

void Updater::downloadVerified(const QUrl& file, const QUrl& sha, const QString& destPath)
{
    if (!sha.isValid() || sha.isEmpty()) {
        emit downloaded(QString(), tr("This release has no checksum file, so the download cannot be verified."));
        return;
    }
    fetch(
        sha,
        [this, file, destPath](const QByteArray& shaData, const QString& shaErr) {
            const QString expected = parseSha256File(shaData);
            if (!shaErr.isEmpty() || expected.isEmpty()) {
                emit downloaded(QString(), shaErr.isEmpty() ? tr("The checksum file could not be read.") : shaErr);
                return;
            }
            // The package can be hundreds of MB: stream it to disk and hash while it arrives.
            struct State {
                QFile out;
                QCryptographicHash hash{QCryptographicHash::Sha256};
                bool failed = false;
            };
            auto st = std::make_shared<State>();
            st->out.setFileName(destPath + QStringLiteral(".part"));
            st->failed = !st->out.open(QIODevice::WriteOnly | QIODevice::Truncate);
            QNetworkRequest req(file);
            req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
            req.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("Kinoklip-update-check"));
            QNetworkReply* reply = m_net.get(req);
            auto drain = [reply, st] {
                const QByteArray chunk = reply->readAll();
                if (chunk.isEmpty())
                    return;
                st->hash.addData(chunk);
                if (st->failed || st->out.write(chunk) != chunk.size())
                    st->failed = true;
            };
            connect(reply, &QNetworkReply::downloadProgress, this, &Updater::progress);
            connect(reply, &QNetworkReply::readyRead, reply, drain);
            connect(reply, &QNetworkReply::finished, this, [this, reply, st, drain, destPath, expected] {
                drain();
                st->out.close();
                const bool netOk = reply->error() == QNetworkReply::NoError;
                const QString netErr = reply->errorString();
                reply->deleteLater();
                const QString part = st->out.fileName();
                if (!netOk || st->failed) {
                    QFile::remove(part);
                    emit downloaded(QString(), netOk ? tr("The file could not be saved.") : netErr);
                    return;
                }
                if (QString::fromLatin1(st->hash.result().toHex()) != expected) {
                    QFile::remove(part);
                    emit downloaded(QString(), tr("The download does not match its checksum and was discarded."));
                    return;
                }
                QFile::remove(destPath);
                if (!QFile::rename(part, destPath)) {
                    QFile::remove(part);
                    emit downloaded(QString(), tr("The file could not be saved."));
                    return;
                }
                emit downloaded(destPath, QString());
            });
        },
        false);
}

} // namespace kk::update
