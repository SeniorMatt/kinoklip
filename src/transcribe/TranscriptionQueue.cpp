// SPDX-License-Identifier: GPL-3.0-or-later
#include "transcribe/TranscriptionQueue.h"

#include "core/MediaPool.h"
#include "core/Project.h"
#include "render/RenderTypes.h"
#include "transcribe/Segmenter.h"

#include <QTimer>

#include <algorithm>
#include <cmath>

namespace kk {

TranscriptionQueue::TranscriptionQueue(Project* project, QObject* parent)
    : QObject(parent)
    , m_project(project)
{
    connect(&m_service, &transcribe::TranscribeService::progress, this, [this](double f) {
        m_progress = f;
        emit changed();
    });
    connect(&m_service, &transcribe::TranscribeService::finished, this,
        &TranscriptionQueue::finish);
    connect(project, &Project::projectReset, this, [this] {
        ++m_generation;
        cancel();
    });
}

bool TranscriptionQueue::isQueued(const QString& mediaId, int stream) const
{
    return std::any_of(m_jobs.cbegin(), m_jobs.cend(),
        [&](const Job& j) { return j.mediaId == mediaId && j.stream == stream; });
}

QString TranscriptionQueue::currentName() const
{
    return m_jobs.isEmpty() ? QString() : m_jobs.first().name;
}

bool TranscriptionQueue::enqueue(
    const QString& mediaId, int stream, const transcribe::BackendOptions& options)
{
    if (!m_project || isQueued(mediaId, stream))
        return false;
    const MediaItem* item = m_project->mediaPool()->item(mediaId);
    if (!item || item->kind != MediaItemKind::File || !item->info.hasAudio
        || item->info.durationUs <= 0)
        return false;
    m_jobs.append(Job {mediaId, item->name, std::max(0, stream), options});
    if (m_jobs.size() == 1)
        startNext();
    emit changed();
    return true;
}

void TranscriptionQueue::cancel()
{
    if (m_jobs.isEmpty())
        return;
    m_jobs.resize(1);
    m_cancelled = true;
    if (m_service.running())
        m_service.cancel();
    else
        m_jobs.clear();
    emit changed();
}

void TranscriptionQueue::startNext()
{
    m_progress = 0.0;
    while (!m_jobs.isEmpty()) {
        const Job& job = m_jobs.first();
        const MediaItem* item = m_project ? m_project->mediaPool()->item(job.mediaId) : nullptr;
        if (!item) {
            m_jobs.removeFirst();
            continue;
        }
        // The whole file as the only clip of a scratch timeline: frame 0 is source time 0.
        transcribe::Request request;
        const Rational fps {25, 1};
        request.timeline = makeDefaultTimeline(QStringLiteral("transcribe"), fps);
        ClipData clip;
        clip.id = 1;
        clip.kind = ClipKind::Media;
        clip.mediaId = item->id;
        clip.duration = std::max<int64_t>(
            1, int64_t(std::ceil(double(item->info.durationUs) * 25.0 / 1e6)));
        clip.sourceDurationUs = item->info.durationUs;
        clip.audioStream = job.stream;
        clip.attributes = item->attributes;
        request.timeline.audioTracks.front().clips = {clip};
        request.timeline.nextId = 1000;
        request.media = makeMediaPathMap(m_project->mediaPool()->state());
        request.firstFrame = 0;
        request.endFrame = clip.duration;
        request.options = job.options;
        request.factory = m_factory;
        m_pending = MediaTranscript();
        m_pending.audioStream = job.stream;
        m_pending.mediaDurationUs = item->info.durationUs;
        m_pending.fileModifiedMs = MediaPool::modifiedMsOf(item->path);
        m_cancelled = false;
        m_service.start(std::move(request));
        return;
    }
}

void TranscriptionQueue::finish(const transcribe::Result& result)
{
    if (m_jobs.isEmpty())
        return;
    const Job job = m_jobs.takeFirst();
    if (!m_cancelled && !result.cancelled) {
        // No sound at all is a finished transcript without words, not an error.
        if (result.ok || result.error == QLatin1String("no audible audio")) {
            MediaTranscript t = m_pending;
            t.language = result.transcript.language;
            for (const transcribe::Segment& s : result.transcript.segments) {
                const QVector<transcribe::Word> words
                    = s.words.isEmpty() ? transcribe::spreadWords(s) : s.words;
                for (const transcribe::Word& w : words) {
                    const QString text = w.text.trimmed();
                    if (!text.isEmpty())
                        t.words.append({text, w.startUs, std::max(w.startUs, w.endUs)});
                }
            }
            std::stable_sort(t.words.begin(), t.words.end(),
                [](const TranscriptWord& a, const TranscriptWord& b) {
                    return a.startUs < b.startUs;
                });
            store(job, t);
        } else {
            emit failed(job.name, result.error);
        }
    }
    startNext();
    emit changed();
}

void TranscriptionQueue::store(const Job& job, const MediaTranscript& transcript)
{
    if (!m_project)
        return;
    // Not inside somebody else's edit (a drag in progress): that would share its undo step.
    if (m_project->isEditing()) {
        const int generation = m_generation;
        QTimer::singleShot(200, this, [this, job, transcript, generation] {
            if (generation == m_generation)
                store(job, transcript);
        });
        return;
    }
    m_project->beginEdit(tr("Transcribe"));
    m_project->markEditKeepsPlaying();
    m_project->mediaPool()->setTranscript(job.mediaId, transcript);
    m_project->endEdit();
}

} // namespace kk
