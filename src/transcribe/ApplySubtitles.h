// SPDX-License-Identifier: GPL-3.0-or-later
// ApplySubtitles — puts a transcript on the timeline as a new subtitle track.
#pragma once

#include "core/Project.h"
#include "transcribe/Segmenter.h"

#include <QString>

namespace kk::transcribe {

/// Adds a subtitle track holding the captions of @p transcript (laid out by @p layout, zero of the
/// transcript at timeline frame @p firstFrame) as ONE undo step called @p label. The captions
/// carry their word times. Returns the id of the first caption, 0 when the transcript had no
/// words (nothing is changed then). @p trackIndex, when given, receives the new track's index.
quint64 addSubtitleTrackFromTranscript(Project* project, const Transcript& transcript,
    const LayoutOptions& layout, int64_t firstFrame, const QString& label,
    int* trackIndex = nullptr);

} // namespace kk::transcribe
