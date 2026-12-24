// SPDX-License-Identifier: GPL-3.0-or-later
// Equality helpers for media pool value types.
#include "core/MediaItem.h"

namespace kk {

bool sameMediaInfo(const media::MediaInfo& a, const media::MediaInfo& b)
{
    return a.valid == b.valid && a.error == b.error && a.path == b.path && a.hasVideo == b.hasVideo
        && a.hasAudio == b.hasAudio && a.isStillImage == b.isStillImage && a.width == b.width
        && a.height == b.height && a.rotation == b.rotation && a.frameRate == b.frameRate
        && a.durationUs == b.durationUs && a.audioChannels == b.audioChannels
        && a.audioSampleRate == b.audioSampleRate && a.videoCodec == b.videoCodec
        && a.audioCodec == b.audioCodec && a.audioStreams == b.audioStreams && a.container == b.container;
}

bool operator==(const MediaItem& a, const MediaItem& b)
{
    return a.id == b.id && a.path == b.path && a.name == b.name && a.binId == b.binId
        && a.kind == b.kind && a.timelineUid == b.timelineUid && a.cues == b.cues
        && a.clipColor == b.clipColor && a.flags == b.flags && a.metadata == b.metadata && a.online == b.online
        && a.addedMs == b.addedMs && a.fileModifiedMs == b.fileModifiedMs
        && a.linkSource == b.linkSource && a.linkSize == b.linkSize
        && a.linkModifiedMs == b.linkModifiedMs
        && a.subInUs == b.subInUs && a.subOutUs == b.subOutUs
        && a.attributes == b.attributes && a.transcripts == b.transcripts && sameMediaInfo(a.info, b.info);
}

} // namespace kk
