// SPDX-License-Identifier: GPL-3.0-or-later
// ColorApply — the CPU side of colour management (core/ColorManagement.h): a colour pipeline
// run over an 8-bit picture, and the source tag of a decoded file.
#pragma once

#include "core/ColorManagement.h"
#include "media/HdrToSdr.h"

#include <QImage>

namespace kk::media {

/// @p params over an ARGB32_Premultiplied @p image (other formats are converted first).
void applyColorTransform(const cm::CstParams& params, QImage& image);
/// What "Automatic" input color space goes by.
[[nodiscard]] cm::SourceTag sourceTag(HdrMapping mapping);

} // namespace kk::media
