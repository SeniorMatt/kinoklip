// SPDX-License-Identifier: GPL-3.0-or-later
// CloneToolDialog — Media page > Clone Tool (Resolve: Clone Tool): copies camera cards and
// folders to one or more destinations and verifies every copy with a checksum (spec 196).
// Jobs wait in a queue and run one after another, each with its own result; a job can also check
// a folder against its ASC MHL history. The work is media/CloneTool.h and media/AscMhl.h, run on
// a worker thread so the window stays alive.
#pragma once

#include "media/AscMhl.h"
#include "media/CloneTool.h"

#include <QDialog>

#include <atomic>
#include <future>

class QComboBox;
class QCheckBox;
class QLabel;
class QListWidget;
class QPlainTextEdit;
class QProgressBar;
class QPushButton;
class QTimer;
class QTreeWidget;

namespace kk {

/// Not modal: the Media page stays usable while a clone runs. Thread-safety: GUI thread only
/// (the job runs on one worker thread and talks to the dialog through atomics).
class CloneToolDialog : public QDialog
{
    Q_OBJECT
public:
    explicit CloneToolDialog(QWidget* parent = nullptr);
    ~CloneToolDialog() override;

    enum class State {
        Waiting,
        Running,
        Done,
        Failed,
        Cancelled
    };

    void addSource(const QString& path);
    void addDestination(const QString& path);
    /// The job the fields describe.
    [[nodiscard]] clone::Job job() const;

    /// Puts the job of the fields into the queue and empties the sources (the next card).
    /// Returns false when sources or destinations are missing.
    bool addToQueue();
    /// Puts a check of @p folder against its ASC MHL history into the queue and starts it.
    void verifyMhl(const QString& folder);
    /// The Clone button: queues the job of the fields (when complete) and runs the queue.
    /// Returns false when a job is running already or there is nothing to run.
    bool start();
    /// Cancels the running job; the queue goes on with the next one.
    void cancel();
    /// Holds the running job (and with it the queue) or lets it go on.
    void setPaused(bool paused);
    [[nodiscard]] bool paused() const { return m_paused.load(); }
    [[nodiscard]] bool running() const { return m_future.valid(); }
    [[nodiscard]] int queueSize() const { return int(m_queue.size()); }
    [[nodiscard]] State jobState(int index) const { return m_queue.at(index).state; }
    /// Takes a job that is not running out of the queue.
    void removeJob(int index);
    /// The result of the last clone job; cloneFinished() is emitted when a job is in.
    [[nodiscard]] const clone::Result& result() const { return m_result; }
    [[nodiscard]] const mhl::Report& report() const { return m_report; }

signals:
    void cloneFinished(bool ok);

private:
    struct Entry
    {
        clone::Job job;
        QString checkFolder; ///< set for an ASC MHL check
        State state = State::Waiting;
        QString log;
    };
    struct Outcome
    {
        clone::Result result;
        mhl::Report report;
    };

    [[nodiscard]] bool formComplete() const;
    bool runNext();
    void pollJob();
    void updateQueue();
    void updateButtons();
    void showLog();

    QListWidget* m_sources = nullptr;
    QListWidget* m_destinations = nullptr;
    QComboBox* m_checksum = nullptr;
    QCheckBox* m_verify = nullptr;
    QCheckBox* m_mhl = nullptr;
    QTreeWidget* m_jobs = nullptr;
    QPushButton* m_add = nullptr;
    QPushButton* m_remove = nullptr;
    QPushButton* m_clone = nullptr;
    QPushButton* m_pause = nullptr;
    QPushButton* m_cancel = nullptr;
    QProgressBar* m_progress = nullptr;
    QPlainTextEdit* m_log = nullptr;
    QTimer* m_poll = nullptr;

    QList<Entry> m_queue;
    int m_current = -1;
    std::future<Outcome> m_future;
    std::atomic<qint64> m_done {0};
    std::atomic<qint64> m_total {0};
    std::atomic<bool> m_cancelled {false};
    std::atomic<bool> m_paused {false};
    clone::Result m_result;
    mhl::Report m_report;
};

} // namespace kk
