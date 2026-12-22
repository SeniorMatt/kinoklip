// SPDX-License-Identifier: GPL-3.0-or-later
// TimelineFile — the timeline files other editors write: OpenTimelineIO (.otio), Final Cut Pro
// XML (.fcpxml and .fcpxmld bundles, 1.9 to 1.14) and CMX3600 EDL (.edl), spec 346. All three
// readers answer with otio::TimelineImport, so they share the media lookup and the report.
#pragma once

#include "export/Otio.h"

#include <QByteArray>
#include <QString>

class QIODevice;

namespace kk::timelinefile {

enum class Format {
    Unknown,
    Otio,
    Fcpxml,
    Edl,
    ResolveProject ///< .drp / .drt: not read; the user is told how to export from Resolve
};

/// The format of @p path by its name (a .fcpxmld bundle is a folder).
[[nodiscard]] Format formatOf(const QString& path);
/// True for every file File > Import > Timeline takes (including .drp, which gets a message).
[[nodiscard]] bool isTimelineFile(const QString& path);
/// What to tell someone who opens a Resolve project or timeline file.
[[nodiscard]] QString resolveProjectMessage();

/// Reads the timeline file @p path. options.baseDir and fallbackName are filled in from the
/// path when empty.
[[nodiscard]] otio::TimelineImport read(const QString& path, otio::ImportOptions options);

/// FCPXML text (the content of a .fcpxml file or of a bundle's Info.fcpxml).
[[nodiscard]] otio::TimelineImport readFcpxml(
    const QByteArray& xml, const otio::ImportOptions& options);
/// CMX3600 EDL text. The file holds no frame rate: options.defaultFps is used unless its
/// timecodes need a higher one.
[[nodiscard]] otio::TimelineImport readEdl(
    const QByteArray& text, const otio::ImportOptions& options);

} // namespace kk::timelinefile
