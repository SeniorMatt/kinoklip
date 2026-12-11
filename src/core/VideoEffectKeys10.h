// SPDX-License-Identifier: GPL-3.0-or-later
// VideoEffectKeys10 — ids and parameter keys of the Shader FX effects (GitHub issue 51,
// docs/behavior-spec.md section 271): Anamorphic Flare, Lens Water Drops and the chromatic
// aberration of Lens Reflections. Included at the end of VideoEffectKeys.h.
#pragma once

#include <QString>

namespace kk {

namespace fxid {
inline constexpr char AnamorphicFlare[] = "anamorphic_flare";
inline constexpr char LensWaterDrops[] = "lens_water_drops";
} // namespace fxid

namespace fxkeys {
inline const QString Aberration = QStringLiteral("aberration"); ///< percent, colour fringes
inline const QString Refraction
    = QStringLiteral("refraction"); ///< percent, how strongly a drop bends the picture
inline const QString SizeVariation = QStringLiteral("sizeVariation"); ///< percent
inline const QString Slide = QStringLiteral("slide"); ///< bool static: drops run down the lens
} // namespace fxkeys

} // namespace kk
