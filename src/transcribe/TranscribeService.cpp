// SPDX-License-Identifier: GPL-3.0-or-later
#include "transcribe/TranscribeService.h"
#include "transcribe/Segmenter.h"

#include "transcribe/AudioPrep.h"
#include "transcribe/WhisperBackend.h"

#include <QTimer>
#include <QtConcurrent>

#include <algorithm>

namespace kk::transcribe {

TimelineData onlyAudioTracks(const TimelineData& timeline, const QSet<int>& keep)
{
    TimelineData copy = timeline;
    if (keep.isEmpty())
        return copy;
    for (size_t i = 0; i < copy.audioTracks.size(); ++i) {
        TrackData& t = copy.audioTracks[i];
        // The choice in the dialog decides what is heard: a solo on another track must not silence
        // a chosen one, and a chosen track is heard even if its mute is on.
        t.solo = false;
        t.mix.vca = 0;
        if (keep.contains(int(i)))
            t.muted = false;
        else
            t.clips.clear();
    }
    return copy;
}

namespace {

/// True for text that is only a sound tag such as "[Music]", "(applause)" or "♪ ... ♪".
bool isSoundTag(const QString& text)
{
    const QString t = text.trimmed();
    if (t.isEmpty())
        return true;
    const QChar f = t.front(), l = t.back();
    if ((f == QLatin1Char('[') && l == QLatin1Char(']')) || (f == QLatin1Char('(') && l == QLatin1Char(')'))
        || (f == QLatin1Char('*') && l == QLatin1Char('*') && t.size() > 2))
        return true;
    // Only music notes and filler marks.
    for (const QChar c : t)
        if (!QStringLiteral("♪♫ -*").contains(c))
            return false;
    return true;
}

} // namespace

void dropNonSpeech(Transcript* transcript)
{
    QVector<Segment> kept;
    for (const Segment& s : std::as_const(transcript->segments))
        if (!isSoundTag(s.text))
            kept.append(s);
    transcript->segments = kept;
}

Result runRequest(const Request& request, const std::atomic<bool>* cancel,
    const std::function<void(double)>& progress)
{
    Result result;
    auto report = [&](double f) {
        if (progress)
            progress(std::clamp(f, 0.0, 1.0));
    };
    QString error;
    const TimelineData heard = onlyAudioTracks(request.timeline, request.audioTracks);
    const std::vector<float> pcm = renderAudio16k(heard, request.media, request.firstFrame,
        request.endFrame, cancel, [&](double f) { report(f * 0.1); }, &error);
    if (pcm.empty()) {
        result.cancelled = error == QLatin1String("cancelled");
        result.error = result.cancelled ? QString() : error;
        return result;
    }
    std::unique_ptr<Backend> backend = request.factory ? request.factory() : makeWhisperBackend();
    if (!backend) {
        result.error = QStringLiteral("no speech engine");
        return result;
    }
    QString backendError;
    const bool ok = backend->transcribe(pcm, request.options, cancel,
        [&](double f) { report(0.1 + f * 0.9); }, &result.transcript, &backendError);
    if (!ok) {
        if (cancel && cancel->load(std::memory_order_relaxed))
            result.cancelled = true;
        else
            result.error = backendError.isEmpty() ? QStringLiteral("transcription failed")
                                                  : backendError;
        result.transcript = Transcript();
        return result;
    }
    dropNonSpeech(&result.transcript);
    limitWordLengths(&result.transcript);
    result.ok = true;
    report(1.0);
    return result;
}

TranscribeService::TranscribeService(QObject* parent)
    : QObject(parent)
{
    qRegisterMetaType<kk::transcribe::Result>();
    m_permille = std::make_shared<std::atomic<int>>(0);
    connect(&m_watcher, &QFutureWatcher<Result>::finished, this, [this] {
        m_running = false;
        emit progress(1.0);
        emit finished(m_watcher.result());
    });
}

TranscribeService::~TranscribeService()
{
    m_cancel.store(true);
    m_watcher.waitForFinished();
}

bool TranscribeService::start(Request request)
{
    if (m_running)
        return false;
    m_running = true;
    m_cancel.store(false);
    m_permille->store(0);
    auto permille = m_permille;
    const std::atomic<bool>* cancel = &m_cancel;
    m_watcher.setFuture(QtConcurrent::run([req = std::move(request), cancel, permille] {
        return runRequest(req, cancel,
            [permille](double f) { permille->store(int(f * 1000.0), std::memory_order_relaxed); });
    }));
    // Poll the shared counter from the UI thread (cheap, and no queued-signal flood).
    auto* timer = new QTimer(this);
    timer->setInterval(100);
    connect(timer, &QTimer::timeout, this, [this, timer] {
        if (!m_running) {
            timer->deleteLater();
            return;
        }
        emit progress(m_permille->load(std::memory_order_relaxed) / 1000.0);
    });
    timer->start();
    return true;
}

void TranscribeService::cancel()
{
    m_cancel.store(true);
}

} // namespace kk::transcribe
