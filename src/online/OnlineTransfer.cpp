// SPDX-License-Identifier: GPL-3.0-or-later
#include "online/OnlineTransfer.h"

#include "app/AppInfo.h"
#include "online/OnlineProvider.h"

#include <QDir>
#include <QFileInfo>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QRegularExpression>
#include <QTimer>

namespace kk::online {

namespace {
constexpr int kMaxRedirects = 5;
}

QByteArray userAgent()
{
    return QByteArrayLiteral("Kinoklip/") + appinfo::version
        + QByteArrayLiteral(" (https://seniormatt.github.io/kinoklip/)");
}

Transfer::Transfer(const Provider& provider, QObject* parent)
    : QObject(parent)
    , m_provider(provider)
    , m_net(new QNetworkAccessManager(this))
{
}

Transfer::~Transfer()
{
    drop();
}

void Transfer::get(const QUrl& url)
{
    m_path.clear();
    m_exactSize = 0;
    m_data.clear();
    m_cancelled = false;
    m_retried = false;
    m_redirects = 0;
    m_running = true;
    send(url);
}

void Transfer::download(const QUrl& url, const QString& path, qint64 exactSize)
{
    m_path = path;
    m_exactSize = exactSize;
    m_data.clear();
    m_cancelled = false;
    m_retried = false;
    m_redirects = 0;
    m_running = true;
    if (QFileInfo(path).isFile()) {
        QTimer::singleShot(0, this, [this] { finish(QString()); });
        return;
    }
    if (!QDir().mkpath(QFileInfo(path).absolutePath())) {
        QTimer::singleShot(0, this,
            [this] { finish(tr("The download folder could not be created.")); });
        return;
    }
    send(url);
}

void Transfer::send(const QUrl& url)
{
    m_status = 0;
    m_started = false;
    m_failure.clear();
    m_total = 0;
    m_offset = m_path.isEmpty() ? 0 : QFileInfo(m_path + QStringLiteral(".part")).size();
    if (!m_provider.allows(url)) {
        QTimer::singleShot(0, this,
            [this, host = url.host()] {
                finish(tr("Refused an address outside the service: %1").arg(host));
            });
        return;
    }
    QNetworkRequest request(url);
    // Redirects are followed here, one by one, after the allow-list.
    request.setAttribute(
        QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
    request.setAttribute(
        QNetworkRequest::CacheLoadControlAttribute, QNetworkRequest::AlwaysNetwork);
    request.setAttribute(QNetworkRequest::CacheSaveControlAttribute, false);
    request.setAttribute(QNetworkRequest::CookieSaveControlAttribute, QNetworkRequest::Manual);
    request.setAttribute(QNetworkRequest::CookieLoadControlAttribute, QNetworkRequest::Manual);
    request.setHeader(QNetworkRequest::UserAgentHeader, userAgent());
    // Qt would send the system's language otherwise.
    request.setRawHeader("Accept-Language", "en");
    if (!m_key.isEmpty() && url.host() == m_provider.searchUrl({}).host())
        request.setRawHeader("Authorization", m_key.toUtf8());
    if (!m_path.isEmpty()) {
        // Content-Length must count the bytes of the file.
        request.setRawHeader("Accept-Encoding", "identity");
        if (m_offset > 0)
            request.setRawHeader("Range", "bytes=" + QByteArray::number(m_offset) + "-");
    }
    request.setTransferTimeout(m_timeoutMs);
    m_reply = m_net->get(request);
    connect(m_reply, &QNetworkReply::readyRead, this, &Transfer::onReadyRead);
    connect(m_reply, &QNetworkReply::finished, this, &Transfer::onFinished);
}

void Transfer::cancel()
{
    if (!m_running)
        return;
    m_cancelled = true;
    drop();
    finish(tr("Cancelled."));
}

void Transfer::drop()
{
    if (m_reply) {
        m_reply->disconnect(this);
        m_reply->abort();
        m_reply->deleteLater();
        m_reply = nullptr;
    }
    m_file.reset();
}

/// Decides from the status line what the body is: a continuation, a new file or nothing wanted.
bool Transfer::openPart()
{
    qint64 length = m_reply->header(QNetworkRequest::ContentLengthHeader).toLongLong();
    bool append = false;
    if (m_status == 206 && m_offset > 0) {
        static const QRegularExpression range(QStringLiteral("^bytes (\\d+)-(\\d+)/(\\d+)$"));
        const auto match
            = range.match(QString::fromLatin1(m_reply->rawHeader("Content-Range")));
        if (!match.hasMatch() || match.captured(1).toLongLong() != m_offset) {
            m_failure = tr("The service could not continue the download. Try again.");
            QFile::remove(m_path + QStringLiteral(".part"));
            return false;
        }
        m_total = match.captured(3).toLongLong();
        append = true;
    } else {
        m_offset = 0;
        m_total = length > 0 ? length : 0;
    }
    if (m_exactSize > 0 && m_total > 0 && m_total != m_exactSize) {
        m_failure = tr("The file has the wrong size (%1 bytes, expected %2).")
                        .arg(m_total)
                        .arg(m_exactSize);
        QFile::remove(m_path + QStringLiteral(".part"));
        return false;
    }
    if (m_total > m_maxBytes) {
        m_failure = tr("The file is too large.");
        return false;
    }
    m_file = std::make_unique<QFile>(m_path + QStringLiteral(".part"));
    if (!m_file->open(append ? QIODevice::Append : QIODevice::WriteOnly | QIODevice::Truncate)) {
        m_failure = tr("Cannot write the file: %1").arg(m_file->errorString());
        return false;
    }
    return true;
}

void Transfer::onReadyRead()
{
    if (!m_reply || !m_failure.isEmpty())
        return;
    m_status = m_reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    if (m_status != 200 && m_status != 206) {
        m_reply->readAll(); // the body of an error or a redirect
        return;
    }
    if (!m_started) {
        if (!m_path.isEmpty() && !openPart()) {
            m_reply->abort();
            return;
        }
        m_started = true;
    }
    const QByteArray chunk = m_reply->readAll();
    const qint64 have = m_path.isEmpty() ? m_data.size() : m_file->size();
    const qint64 limit = m_total > 0 ? m_total : m_maxBytes;
    if (have + chunk.size() > limit) {
        m_failure = m_total > 0 ? tr("The file has the wrong size.") : tr("The file is too large.");
        if (m_file)
            m_file->remove();
        m_reply->abort();
        return;
    }
    if (m_path.isEmpty()) {
        m_data += chunk;
    } else if (m_file->write(chunk) != chunk.size()) {
        m_failure = tr("Cannot write the file: %1").arg(m_file->errorString());
        m_reply->abort();
        return;
    }
    emit progress(have + chunk.size(), m_total);
}

void Transfer::onFinished()
{
    if (!m_reply)
        return;
    onReadyRead();
    QNetworkReply* reply = m_reply;
    m_reply = nullptr;
    reply->deleteLater();
    m_status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    if (m_file)
        m_file->close();
    m_file.reset();
    if (!m_failure.isEmpty()) {
        finish(m_failure);
        return;
    }
    if (m_status >= 300 && m_status < 400) {
        // Not LocationHeader: it drops relative addresses.
        const QUrl to = reply->url().resolved(QUrl::fromEncoded(reply->rawHeader("Location")));
        if (++m_redirects > kMaxRedirects || !m_provider.allows(to)) {
            finish(tr("Refused a redirect to another address: %1").arg(to.host()));
            return;
        }
        send(to);
        return;
    }
    if (m_status == 416 && !m_path.isEmpty() && !m_retried) {
        m_retried = true; // the partial file does not fit: start again
        QFile::remove(m_path + QStringLiteral(".part"));
        send(reply->url());
        return;
    }
    if (m_status == 401 || m_status == 403) {
        finish(m_key.isEmpty() ? tr("The service refused the request (%1).").arg(m_status)
                               : tr("The service refused the key. Check it in Preferences."));
        return;
    }
    if (m_status == 429) {
        const int seconds = reply->rawHeader("Retry-After").toInt();
        finish(seconds > 3600
                ? tr("The service's limit of free searches is used up. Try again in %1 hours.")
                      .arg((seconds + 3599) / 3600)
                : tr("Too many requests. Try again in a few minutes."));
        return;
    }
    if (reply->error() != QNetworkReply::NoError || (m_status != 200 && m_status != 206)) {
        finish(reply->error() == QNetworkReply::OperationCanceledError
                ? tr("The service did not answer in time.")
                : m_status >= 400 ? tr("The service answered with error %1.").arg(m_status)
                                  : tr("The connection failed: %1").arg(reply->errorString()));
        return;
    }
    if (!m_path.isEmpty()) {
        const QString part = m_path + QStringLiteral(".part");
        const qint64 size = QFileInfo(part).size();
        const qint64 expected = m_total > 0 ? m_total : m_exactSize;
        if (size == 0 || (expected > 0 && size != expected)) {
            // A short file stays and is resumed by the next try.
            if (size == 0 || size > expected)
                QFile::remove(part);
            finish(tr("The download is incomplete. Try again."));
            return;
        }
        if (!QFile::rename(part, m_path)) {
            finish(tr("Cannot write the file: %1").arg(m_path));
            return;
        }
    }
    finish(QString());
}

void Transfer::finish(const QString& error)
{
    if (!m_running)
        return;
    m_running = false;
    emit finished(error);
}

} // namespace kk::online
