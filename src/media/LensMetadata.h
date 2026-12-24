// SPDX-License-Identifier: GPL-3.0-or-later
// LensMetadata — what a file says about its camera and lens: container tags of videos
// (make / model, GoPro firmware) and the EXIF block of JPEG and TIFF based pictures.
#pragma once

#include "core/LensDb.h"

#include <QByteArray>
#include <QString>

namespace kk::media {

/// Reads what is there; everything stays empty / 0 without it. Opens the file.
[[nodiscard]] lens::FileMeta readLensMetadata(const QString& path);

/// The EXIF fields of the first bytes of a JPEG or TIFF file.
[[nodiscard]] lens::FileMeta parseExif(const QByteArray& data);

} // namespace kk::media
