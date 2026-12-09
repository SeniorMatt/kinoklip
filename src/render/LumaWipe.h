// SPDX-License-Identifier: GPL-3.0-or-later
// LumaWipe — the luma (custom image) wipe transition: a grayscale picture decides the order in
// which the pixels switch from the outgoing to the incoming clip (dark pixels first), with a
// softness and an invert switch. Behaviour as MLT's "luma" transition (the one behind Kdenlive's
// Wipe): mix = smoothstep(luma, luma + softness, progress * (1 + softness)). This file holds what
// the GPU (GlLumaTransition.cpp) and the CPU renderer share: the formula, the pictures and the
// parameter keys.
#pragma once

#include <QImage>
#include <QString>

namespace kk::render::luma {

/// Parameter keys (static) of the transition "luma_wipe" besides softness (%) and invert.
inline const QString kPatternKey = QStringLiteral("lumaPattern");
inline const QString kImageKey = QStringLiteral("lumaImage");
inline constexpr char kTransitionId[] = "luma_wipe";

/// The bundled patterns, by id; "image" takes the file of kImageKey.
[[nodiscard]] QStringList patternIds();
inline constexpr char kImagePattern[] = "image";

/// Size of the procedural patterns (the picture is stretched over the frame, filtered linearly).
inline constexpr int kPatternWidth = 512;
inline constexpr int kPatternHeight = 288;

/// A bundled pattern as a Grayscale8 picture: radial (centre first), clock (a hand sweeping
/// clockwise from the top), diamond (centre first, diamond shaped), bars (eight vertical bars,
/// each filling from its left edge) and noise (random blocks). A null image for another id.
[[nodiscard]] QImage pattern(const QString& id);

/// The picture a transition draws with: the bundled pattern @p patternId, or (id "image") the
/// luma of the picture file @p imagePath, scaled down to at most 1024 px wide. Falls back to the
/// radial pattern when the file cannot be read, so a missing file never breaks a render.
[[nodiscard]] QImage maskFor(const QString& patternId, const QString& imagePath);

/// How much of the incoming picture shows at a pixel of luma @p luma (0..1): 0 at progress 0 and
/// 1 at progress 1 whatever the picture; @p softness 0..1 widens the edge between the two.
[[nodiscard]] float mixAt(float luma, float progress, float softness, bool invert);

} // namespace kk::render::luma
