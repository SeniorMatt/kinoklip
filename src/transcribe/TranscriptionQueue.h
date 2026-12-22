// SPDX-License-Identifier: GPL-3.0-or-later
// TranscriptionQueue — transcribes media pool items one after another off the UI thread (edit by
// text) and stores the words on the item, one undo step each. The timeline is never touched.
#pragma once

#include "core/Transcripts.h"
#include "transcribe/TranscribeService.h"

#include <QList>
#include <QObject>
#include <QPointer>

namespace kk {

class Project;

class TranscriptionQueue : public QObject
{
    Q_OBJECT
public:
    explicit TranscriptionQueue(Project* project, QObject* parent = nullptr);

    /// Adds audio stream @p stream of item @p mediaId (nothing when it has no audio or is
    /// queued already). @p options: model file, speech detector and language of the run.
    bool enqueue(const QString& mediaId, int stream, const transcribe::BackendOptions& options);
    /// Drops the waiting jobs and stops the running one.
    void cancel();
    /// Tests pass a fake engine; empty = whisper.cpp.
    void setBackendFactory(transcribe::BackendFactory factory) { m_factory = std::move(factory); }
    [[nodiscard]] bool hasBackendFactory() const { return static_cast<bool>(m_factory); }

    [[nodiscard]] bool busy() const { return !m_jobs.isEmpty(); }
    [[nodiscard]] bool isQueued(const QString& mediaId, int stream) const;
    /// Jobs not finished yet, the running one included.
    [[nodiscard]] int pending() const { return int(m_jobs.size()); }
    /// Name of the item being transcribed.
    [[nodiscard]] QString currentName() const;
    /// 0..1 of the running job.
    [[nodiscard]] double progress() const { return m_progress; }

signals:
    /// busy(), pending(), currentName() or progress() changed.
    void changed();
    /// A job ended without a transcript.
    void failed(const QString& name, const QString& error);

private:
    struct Job
    {
        QString mediaId;
        QString name;
        int stream = 0;
        transcribe::BackendOptions options;
    };
    void startNext();
    void finish(const transcribe::Result& result);
    void store(const Job& job, const MediaTranscript& transcript);

    QPointer<Project> m_project;
    transcribe::TranscribeService m_service;
    transcribe::BackendFactory m_factory;
    QList<Job> m_jobs;
    MediaTranscript m_pending; ///< file state of the running job
    double m_progress = 0.0;
    int m_generation = 0; ///< a new project drops what was asked for the old one
    bool m_cancelled = false;
};

} // namespace kk
