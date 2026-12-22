// SPDX-License-Identifier: GPL-3.0-or-later
// TimelineFile — picks the reader for a timeline file.
#include "export/TimelineFile.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>

namespace kk::timelinefile {

namespace {

/// Text timelines (XML, EDL) are read whole; anything bigger is not one.
constexpr qint64 kMaxTextBytes = 512LL * 1024 * 1024;

QString said(const char* text)
{
    return QCoreApplication::translate("kk::TimelineFile", text);
}

} // namespace

Format formatOf(const QString& path)
{
    // A trailing slash comes with a dropped or completed folder name.
    const QString suffix = QFileInfo(QDir::cleanPath(path)).suffix().toLower();
    if (suffix == QLatin1String("otio"))
        return Format::Otio;
    if (suffix == QLatin1String("fcpxml") || suffix == QLatin1String("fcpxmld"))
        return Format::Fcpxml;
    if (suffix == QLatin1String("edl"))
        return Format::Edl;
    if (suffix == QLatin1String("drp") || suffix == QLatin1String("drt"))
        return Format::ResolveProject;
    return Format::Unknown;
}

bool isTimelineFile(const QString& path)
{
    return formatOf(path) != Format::Unknown;
}

QString resolveProjectMessage()
{
    return said("Kinoklip cannot read DaVinci Resolve project files (.drp, .drt). In Resolve, "
              "open the timeline and choose File > Export > Timeline, save it as FCPXML or "
              "OpenTimelineIO (.otio), and import that file here.");
}

otio::TimelineImport read(const QString& path, otio::ImportOptions options)
{
    otio::TimelineImport result;
    const Format format = formatOf(path);
    if (format == Format::ResolveProject) {
        result.error = resolveProjectMessage();
        return result;
    }
    const QString clean = QDir::cleanPath(path);
    QString file = clean;
    const bool bundle = QFileInfo(clean).isDir();
    if (bundle)
        file = QDir(clean).filePath(QStringLiteral("Info.fcpxml"));
    if (options.baseDir.isEmpty()) {
        // Info.fcpxml picked inside a bundle: relative media paths are the bundle's.
        options.baseDir = bundle ? clean : QFileInfo(file).absolutePath();
    }
    if (options.fallbackName.isEmpty()) {
        const QFileInfo info(file);
        options.fallbackName = info.fileName() == QLatin1String("Info.fcpxml")
            ? QFileInfo(info.absolutePath()).completeBaseName()
            : info.completeBaseName();
    }
    QFile in(file);
    if (!in.open(QIODevice::ReadOnly)) {
        result.error = said("Cannot read %1: %2").arg(file, in.errorString());
        return result;
    }
    if (format == Format::Otio)
        return otio::importOtio(in, options);
    if (in.size() > kMaxTextBytes) {
        result.error = said("%1 is too large to be a timeline.").arg(file);
        return result;
    }
    const QByteArray bytes = in.readAll();
    if (format == Format::Edl)
        return readEdl(bytes, options);
    if (format == Format::Fcpxml)
        return readFcpxml(bytes, options);
    // An unknown name: go by the content.
    const QByteArray head = bytes.left(512).trimmed();
    if (head.startsWith('<'))
        return readFcpxml(bytes, options);
    if (head.startsWith('{'))
        return otio::importOtio(bytes, options);
    return readEdl(bytes, options);
}

} // namespace kk::timelinefile
