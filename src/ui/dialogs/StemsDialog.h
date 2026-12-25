// SPDX-License-Identifier: GPL-3.0-or-later
// StemsDialog — Separate Stems (spec 390): runs the model (stems/Stems.h) on a worker thread with
// progress and Cancel, then puts the four stems into the media pool and, for timeline clips, on
// new audio tracks in place of the clip.
#pragma once

#include "stems/Stems.h"

#include <QDialog>
#include <QVector>

#include <thread>

class QLabel;
class QProgressBar;

namespace kk {

class Project;

class StemsDialog : public QDialog
{
    Q_OBJECT
public:
    /// Either @p mediaIds (media pool: only the pool gets the stems) or @p clipIds (audio clips
    /// of the timeline).
    StemsDialog(Project* project, const QStringList& mediaIds, const QVector<quint64>& clipIds,
        QWidget* parent = nullptr);
    ~StemsDialog() override;

    /// Nothing with sound was chosen.
    [[nodiscard]] bool isEmpty() const { return m_jobs.isEmpty(); }
    void start();
    void reject() override;
    [[nodiscard]] QString statusText() const;

signals:
    void done_(bool ok);

private:
    struct Job
    {
        QString mediaId;
        stems::Request request;
    };
    void finish(bool ok, const QString& error);
    void apply();

    Project* m_project;
    QVector<Job> m_jobs;
    QVector<quint64> m_clipIds;
    QLabel* m_status = nullptr;
    QProgressBar* m_progress = nullptr;
    std::thread m_worker;
    std::atomic<bool> m_cancel {false};
    bool m_running = false;
    quint64 m_timeline = 0; ///< the one the clips are on
};

} // namespace kk
