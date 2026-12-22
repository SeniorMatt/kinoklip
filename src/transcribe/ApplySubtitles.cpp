// SPDX-License-Identifier: GPL-3.0-or-later
#include "transcribe/ApplySubtitles.h"

#include "core/EditOps.h"
#include "core/Timeline.h"

namespace kk::transcribe {

quint64 addSubtitleTrackFromTranscript(Project* project, const Transcript& transcript,
    const LayoutOptions& layout, int64_t firstFrame, const QString& label, int* trackIndex)
{
    const TimelineData& before = project->timeline()->data();
    const QVector<Cue> cues = segmentTranscript(transcript, layout);
    const QVector<ClipData> clips = placeCaptions(cues, before.fps, firstFrame, layout.gapFrames);
    if (clips.isEmpty())
        return 0;
    quint64 first = 0;
    int index = -1;
    project->beginEdit(label);
    TimelineData& data = project->timeline()->mutableData();
    index = editops::addTrack(data, TrackType::Subtitle);
    TrackData& track = data.subtitleTracks[size_t(index)];
    track.language = transcript.language;
    for (const ClipData& clip : clips) {
        const quint64 id = editops::overwriteClip(data, TrackRef {TrackType::Subtitle, index}, clip);
        if (!first)
            first = id;
    }
    project->endEdit();
    if (trackIndex)
        *trackIndex = index;
    return first;
}

} // namespace kk::transcribe
