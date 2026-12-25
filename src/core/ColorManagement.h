// SPDX-License-Identifier: GPL-3.0-or-later
// ColorManagement — Project Settings > Color Management > Color science "Color managed"
// (docs/behavior-spec.md section 373): every media clip is converted from its input color space
// into the timeline color space when it is read, and the finished timeline picture from the
// timeline color space into the output color space. The maths is the Color Space Transform
// pipeline of core/ColorSpaces.h (the same on the CPU and in the shader); this file only says
// which spaces there are and which numbers go into it.
#pragma once

#include "core/ColorSpaces.h"

#include <QString>
#include <QVector>

#include <optional>

namespace kk::cm {

/// The colour management of a project, mirrored into every TimelineData. Off (the default) =
/// "Kinoklip (unmanaged)": pictures are used as they are.
struct ColorManagement
{
    bool managed = false;
    QString timeline = QStringLiteral("rec709"); ///< a ColorSpace::id with timeline = true
    QString output = QStringLiteral("rec709"); ///< a ColorSpace::id with timeline = true
    bool toneMapping = true; ///< roll bright light off instead of clipping it

    friend bool operator==(const ColorManagement&, const ColorManagement&) = default;
};

struct ColorSpace
{
    const char* id; ///< stored in projects
    const char* label; ///< QT_TRANSLATE_NOOP("kk::ColorManagement", ...)
    Gamut gamut;
    Transfer transfer;
    float peak; ///< brightest value in units of the space's white (PQ and HLG: of 100 nits)
    bool timeline; ///< offered as timeline / output color space (else input only)
};

[[nodiscard]] const QVector<ColorSpace>& colorSpaces();
/// The space of @p id, or null.
[[nodiscard]] const ColorSpace* colorSpace(const QString& id);
/// The translated name of @p space.
[[nodiscard]] QString colorSpaceName(const ColorSpace& space);

/// What a file says about its own light (its transfer and primaries tags).
enum class SourceTag { Sdr, Pq, Hlg, WideGamut,
    CameraRaw ///< developed by Camera Raw: linear Rec.709 behind the sRGB curve
};
/// The input color space "Automatic" stands for: Rec.2100 PQ / HLG, Rec.2020, else Rec.709.
[[nodiscard]] QString automaticSpace(SourceTag tag);

/// The pipeline from @p from to @p to.
[[nodiscard]] CstParams spaceConversion(const ColorSpace& from, const ColorSpace& to, bool toneMapping);
/// Input space of a clip (@p clipSpace; empty or unknown = automatic by @p tag) to the timeline
/// space. Nothing when the project is unmanaged or the two are the same.
[[nodiscard]] std::optional<CstParams> inputTransform(
    const ColorManagement& management, const QString& clipSpace, SourceTag tag);
/// Timeline space to output space. Nothing when unmanaged or the two are the same.
[[nodiscard]] std::optional<CstParams> outputTransform(const ColorManagement& management);

} // namespace kk::cm
