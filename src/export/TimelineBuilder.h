// SPDX-License-Identifier: GPL-3.0-or-later
// TimelineBuilder — what the FCPXML and EDL readers share: they collect clips by lane, and this
// puts them on tracks (no clip overwrites another), adds transitions and markers, asks for the
// media and writes the "left out" report.
#pragma once

#include "export/Otio.h"

#include <QMap>

#include <map>
#include <optional>
#include <vector>

namespace kk::timelinefile {

/// One clip before it has a track. clip.start / duration are timeline frames; clip.mediaId is
/// the key given to addMedia() (empty for generated clips).
struct PlacedItem
{
    TrackType type = TrackType::Video;
    int lane = 0; ///< 0 = the main line; positive above it, negative below
    ClipData clip;
    quint64 link = 0; ///< clips with the same non-zero number are linked
    std::optional<TransitionData> in;
    std::optional<TransitionData> out;
};

class TimelineBuilder
{
public:
    TimelineBuilder(const otio::ImportOptions& options, otio::TimelineImport& result);

    Rational fps {24, 1};

    [[nodiscard]] int64_t frames(double seconds) const;
    /// Counts one thing the file holds that does not come over.
    void skip(const QString& what);
    /// Media of one file (or of one name without a file); uses of the same @p key are merged.
    /// @p timecodeBaseUs >= 0: the clips' source times are timecodes. The file's own start
    /// timecode is taken off them, or this much when it says none or is not there.
    void addMedia(const QString& key, const otio::MediaRef& ref, TrackType usedOn,
        int64_t timecodeBaseUs = -1);
    void addItem(PlacedItem item);
    void addMarker(const Marker& marker);

    /// Builds result.timeline. False (result.error set) when there is nothing to place.
    bool finish(const QString& name, int width, int height, int64_t startTimecode);

private:
    struct Media
    {
        otio::MediaRef ref;
        int64_t timecodeBaseUs = -1;
    };

    const otio::ImportOptions& m_options;
    otio::TimelineImport& m_result;
    std::vector<PlacedItem> m_items;
    std::vector<Marker> m_markers;
    std::map<QString, Media> m_media;
    QMap<QString, int> m_skipped;
};

/// A local path for a file: URL or plain path (relative ones against @p baseDir); empty for
/// remote addresses.
[[nodiscard]] QString localMediaPath(const QString& url, const QString& baseDir);
/// The report lines of a counted map.
[[nodiscard]] QStringList reportLines(const QMap<QString, int>& skipped);

} // namespace kk::timelinefile
