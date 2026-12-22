// SPDX-License-Identifier: GPL-3.0-or-later
// One GET from a stock service (spec 295): only the provider's hosts, every redirect checked,
// no cookies, no cache, a generic user agent, a size limit, and for files resume + size check.
#pragma once

#include <QByteArray>
#include <QFile>
#include <QNetworkReply>
#include <QObject>
#include <QPointer>
#include <QUrl>

#include <memory>

class QNetworkAccessManager;

namespace kk::online {

class Provider;

/// The user agent of every request: the app, its version and its public website (Wikimedia
/// asks for a contact address). Nothing about the user or the computer.
[[nodiscard]] QByteArray userAgent();

class Transfer final : public QObject
{
    Q_OBJECT
public:
    explicit Transfer(const Provider& provider, QObject* parent = nullptr);
    ~Transfer() override;

    /// Sent to the provider's API host only, never to file hosts or after a redirect elsewhere.
    void setKey(const QString& key) { m_key = key; }
    void setMaxBytes(qint64 bytes) { m_maxBytes = bytes; }
    /// Without any data for this long the transfer fails.
    void setTimeoutMs(int ms) { m_timeoutMs = ms; }

    /// Fetches into memory (data()).
    void get(const QUrl& url);
    /// Downloads to @p path through "@p path.part", resuming a partial file. An existing
    /// @p path is left alone and reported as done. @p exactSize: what the service states, 0 = none.
    void download(const QUrl& url, const QString& path, qint64 exactSize = 0);
    /// Stops; a partial file stays for the next try. finished() is emitted with cancelled().
    void cancel();

    [[nodiscard]] const QByteArray& data() const { return m_data; }
    [[nodiscard]] bool cancelled() const { return m_cancelled; }
    [[nodiscard]] bool running() const { return m_running; }
    [[nodiscard]] int status() const { return m_status; }

signals:
    void progress(qint64 received, qint64 total);
    /// @p error is empty on success.
    void finished(const QString& error);

private:
    void send(const QUrl& url);
    void onReadyRead();
    void onFinished();
    bool openPart();
    void finish(const QString& error);
    void drop();

    const Provider& m_provider;
    QNetworkAccessManager* m_net = nullptr;
    QPointer<QNetworkReply> m_reply;
    QString m_key;
    QString m_path; ///< empty: into memory
    std::unique_ptr<QFile> m_file;
    QByteArray m_data;
    QString m_failure; ///< why we aborted the reply ourselves
    qint64 m_maxBytes = 8 * 1024 * 1024;
    qint64 m_exactSize = 0;
    qint64 m_offset = 0; ///< bytes already on disk when the request was sent
    qint64 m_total = 0; ///< expected size of the whole file, 0 = unknown
    int m_timeoutMs = 20000;
    int m_redirects = 0;
    int m_status = 0;
    bool m_started = false; ///< the body of the current reply was accepted
    bool m_retried = false;
    bool m_cancelled = false;
    bool m_running = false;
};

} // namespace kk::online
