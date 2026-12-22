// SPDX-License-Identifier: GPL-3.0-or-later
// Transcripts — the spoken words of a media item (edit by text). A transcript belongs to the media,
// not to the timeline: word times are source times, so every clip of the media shows its words,
// whatever was trimmed, copied or retimed. Stored on MediaItem and saved with the project.
#pragma once

#include <QJsonArray>
#include <QString>
#include <QVector>

#include <cstdint>

namespace kk {

/// One spoken word; times are µs of the source media.
struct TranscriptWord
{
    QString text;
    int64_t startUs = 0;
    int64_t endUs = 0;
    friend bool operator==(const TranscriptWord&, const TranscriptWord&) = default;
};

/// The words of one audio stream of a media item.
struct MediaTranscript
{
    int audioStream = 0; ///< 0-based among the file's audio streams
    QString language; ///< ISO 639-1, may be empty
    qint64 fileModifiedMs = 0; ///< file state when transcribed (0 = unknown)
    int64_t mediaDurationUs = 0;
    QVector<TranscriptWord> words; ///< sorted by startUs
    friend bool operator==(const MediaTranscript&, const MediaTranscript&) = default;
};

namespace transcripts {

/// True when the file behind the transcript changed: @p modifiedMs / @p durationUs are what the
/// media item's file has now (0 = unknown, e.g. offline: not stale).
[[nodiscard]] bool isStale(const MediaTranscript& t, qint64 modifiedMs, int64_t durationUs);

[[nodiscard]] QJsonArray toJson(const QVector<MediaTranscript>& list);
[[nodiscard]] QVector<MediaTranscript> fromJson(const QJsonArray& array);

} // namespace transcripts
} // namespace kk
