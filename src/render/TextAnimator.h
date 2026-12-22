// SPDX-License-Identifier: GPL-3.0-or-later
// TextAnimator: the ready-made In and Out animations of a title (Inspector > Title > Animation).
// It turns "Rise, by word, 1 s" into the per-character transforms TextPlus draws. A character is a
// grapheme cluster, counted as in Write On and TextPlus (line breaks do not count).
#pragma once

#include "core/TimelineData.h"
#include "render/TitleRenderer.h"

#include <QString>

#include <cstdint>
#include <vector>

namespace kk::render {

enum class TextMove {
    None,
    Type, ///< appears at once
    Fade,
    Rise, ///< comes up from below
    Fall, ///< comes down from above
    Slide, ///< comes from the left
    Pop, ///< grows a little too far, then settles
    Bounce, ///< drops in and bounces
    Spin ///< turns into place
};
enum class TextUnit { Letter, Word, Line };
enum class TextOrder { Forward, Backward, Centre, Random };

struct TextAnimation
{
    TextMove in = TextMove::None;
    TextMove out = TextMove::None;
    double inSeconds = 1.0;
    double outSeconds = 1.0;
    TextUnit unit = TextUnit::Letter;
    TextOrder order = TextOrder::Forward;
};

[[nodiscard]] TextAnimation textAnimation(const ParamSet& params);

/// The unit (letter, word or line number, from 0) of every character of @p text. White space
/// belongs to the word before it.
[[nodiscard]] std::vector<int> textUnits(const QString& text, TextUnit unit);

/// Writes the state at @p localFrame of a clip of @p duration frames into @p style. Between the In
/// and the Out animation the style is left alone, so a title at rest is drawn once and cached. In
/// and Out share a clip that is too short for both. The first frame of In and the last of Out
/// show nothing.
void applyTextAnimation(TitleStyle& style, const TextAnimation& animation, int64_t localFrame,
    int64_t duration, double fps);

} // namespace kk::render
