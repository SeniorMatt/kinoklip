// SPDX-License-Identifier: GPL-3.0-or-later
// TranscribeService — runs Create Subtitles from Audio off the UI thread: mixes the timeline audio
// (all tracks, chosen tracks, or an In/Out range), converts it to 16 kHz mono, hands it to a
// Backend and reports progress. Cancel stops it within about a second.
#pragma once

#include "core/TimelineData.h"
#include "render/RenderTypes.h"
#include "transcribe/TranscribeTypes.h"

#include <QFutureWatcher>
#include <QObject>
#include <QSet>

#include <atomic>
#include <memory>

namespace kk::transcribe {

struct Request
{
    TimelineData timeline; ///< a snapshot: the service never touches the live project
    std::shared_ptr<const MediaPathMap> media;
    int64_t firstFrame = 0; ///< timeline range [firstFrame, endFrame)
    int64_t endFrame = 0;
    /// Audio tracks (indices into timeline.audioTracks) to listen to; empty = every audio track.
    QSet<int> audioTracks;
    BackendOptions options;
    BackendFactory factory; ///< empty = the whisper.cpp backend
};

struct Result
{
    bool ok = false;
    bool cancelled = false;
    QString error;
    Transcript transcript; ///< times in µs from request.firstFrame
};

/// Synchronous core (used by the service and by tests).
[[nodiscard]] Result runRequest(const Request& request, const std::atomic<bool>* cancel,
    const std::function<void(double)>& progress);

/// A copy of @p timeline in which only the audio tracks in @p keep make sound (empty = all).
/// Removes the segments that are only a sound tag ("[Music]", "(applause)", "♪"): the engine
/// writes these for music and noise, they are not speech.
void dropNonSpeech(Transcript* transcript);

[[nodiscard]] TimelineData onlyAudioTracks(const TimelineData& timeline, const QSet<int>& keep);

class TranscribeService : public QObject
{
    Q_OBJECT
public:
    explicit TranscribeService(QObject* parent = nullptr);
    ~TranscribeService() override;

    /// Starts a run; false when one is already running.
    bool start(Request request);
    [[nodiscard]] bool running() const { return m_running; }
    /// Asks the run to stop; finished() follows with cancelled = true.
    void cancel();

signals:
    /// 0..1 of the whole job: the audio takes the first 10 %, the engine the rest.
    void progress(double fraction);
    void finished(const kk::transcribe::Result& result);

private:
    QFutureWatcher<Result> m_watcher;
    std::atomic<bool> m_cancel {false};
    std::shared_ptr<std::atomic<int>> m_permille;
    bool m_running = false;
};

} // namespace kk::transcribe

Q_DECLARE_METATYPE(kk::transcribe::Result)
