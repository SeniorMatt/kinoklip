// SPDX-License-Identifier: GPL-3.0-or-later
// FolderLinks — keeps the bins linked to a folder (core/FolderLink.h) up to date: watches the
// folders, reads them on a worker thread, waits for files that are still being written and
// imports without undo steps.
#pragma once

#include "core/FolderLink.h"
#include "core/MediaPool.h"

#include <QFileSystemWatcher>
#include <QFutureWatcher>
#include <QHash>
#include <QObject>
#include <QPair>
#include <QTimer>

#include <functional>

namespace kk {

struct AppContext;
class Project;

class FolderLinks : public QObject
{
    Q_OBJECT
public:
    /// The one instance of @p ctx's project (made on first use; a child of the project).
    static FolderLinks* of(const AppContext& ctx);

    /// Looks at the linked folders soon.
    void scheduleSync();
    /// Files the user said no to are asked about again.
    void forgetDeclined() { m_declined.clear(); }

    /// More new files than this at once are only imported after asking.
    static constexpr int kAskAbove = 300;
    /// Subfolder levels followed below a linked folder.
    static constexpr int kMaxDepth = 8;

    /// Tests: how long a file must stay unchanged, and the wait after a folder changed.
    static void setTimingForTests(int settleMs, int debounceMs);
    /// Tests: answers the question about many files instead of the dialog (empty restores).
    static void setConfirmForTests(std::function<bool(int files)> confirm);

private:
    FolderLinks(const AppContext& ctx);

    /// Size, time and when they were first seen like that.
    struct Seen
    {
        qint64 size = 0;
        qint64 modifiedMs = 0;
        qint64 sinceMs = 0;
    };

    void poolChanged();
    void projectReset();
    void startScan();
    void scanned();
    void watch(const QVector<folderlink::Scan>& scans);
    /// True once @p file has not changed for the settle time (it may still be copied).
    bool settled(const folderlink::File& file);
    bool confirmMany(const QVector<folderlink::File>& files);
    /// Probes the new and changed files of m_found (worker threads), then import().
    void probeDone();
    void import(const QList<PreparedMedia>& prepared);
    void finish();
    [[nodiscard]] QStringList probePaths() const;

    Project* m_project;
    class MediaStore* m_store;
    QFileSystemWatcher m_watcher;
    QTimer m_timer; ///< debounce and waiting for files to settle
    QTimer m_poll; ///< only while a folder cannot be watched (always on Windows)
    bool m_polled = false; ///< the running look was started by m_poll
    QVector<folderlink::Scan> m_lastScans;
    QFutureWatcher<QVector<folderlink::Scan>> m_scan;
    QFutureWatcher<QList<PreparedMedia>> m_probe;
    folderlink::Findings m_found; ///< what is being imported
    bool m_waiting = false; ///< a file has not settled yet
    QString m_links; ///< linked bins and folders, to notice a change
    QHash<QString, Seen> m_pending; ///< files waiting to settle
    QHash<QString, QPair<qint64, qint64>> m_failed; ///< unreadable: size and time then
    QSet<QString> m_declined;
    quint64 m_generation = 0; ///< counts projects
    quint64 m_scanGeneration = 0;
    bool m_busy = false; ///< probing or importing
    bool m_again = false; ///< asked to scan while busy
};

} // namespace kk
