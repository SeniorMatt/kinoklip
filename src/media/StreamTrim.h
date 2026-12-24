// SPDX-License-Identifier: GPL-3.0-or-later
// StreamTrim — cuts a media file down to a time range without recoding: the packets are copied,
// the picture starts at the key frame at or before the wanted time, every audio stream is kept
// and the timecode moves with the cut. Used by the project archive, single-file projects and
// Media Management ("used media only, trimmed").
#pragma once

#include <QString>

#include <cstdint>
#include <functional>

namespace kk::media {

struct TrimResult
{
    enum class Status {
        Trimmed, ///< the target holds the wanted range
        WholeFile, ///< it cannot be cut without recoding, or nothing would be saved: copy it
        Failed, ///< the target could not be written (no target file is left)
        Cancelled
    };
    Status status = Status::Failed;
    QString reason; ///< WholeFile / Failed: why
    /// Time of the source (microseconds, as the decoders count it) that is time 0 of the
    /// target: target time = source time - offsetUs. Timestamps are kept, so this is exact for
    /// variable frame rates too.
    int64_t offsetUs = 0;
};

/// True if files with this name can be cut by trimFile() (by container format).
[[nodiscard]] bool canTrimSuffix(const QString& fileName);

/// Copies [@p fromUs, @p toUs] of @p source (a plain or embedded path) into the new file
/// @p target, which must have the suffix of the source. @p progress gets 0 ... 1; false
/// cancels. An existing @p target is never overwritten.
TrimResult trimFile(const QString& source, const QString& target, int64_t fromUs, int64_t toUs,
    const std::function<bool(double)>& progress = {});

} // namespace kk::media
