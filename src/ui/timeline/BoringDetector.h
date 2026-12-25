// SPDX-License-Identifier: GPL-3.0-or-later
// Boring Detector (View menu): marks clips that stay too long and flash-short shots, on the
// Edit and Cut pages. A view setting, kept with the application, not the project.
#pragma once

#include "core/Rational.h"

#include <QColor>

#include <cstdint>

class QWidget;

#include <memory>

class QDialog;

namespace kk::boring {

enum class Mark { None, Long, Short };

struct Limits
{
    bool on = false;
    double longSeconds = 8.0; ///< clips longer than this are boring
    int shortFrames = 15; ///< shots shorter than this are jump cuts
};

/// The mark of a clip of @p frames at @p fps.
[[nodiscard]] Mark markOf(int64_t frames, Rational fps, const Limits& limits);
/// The stored settings (read once, then kept).
[[nodiscard]] Limits limits();
void setLimits(const Limits& limits);
/// Translucent fill over a marked clip.
[[nodiscard]] QColor markColor(Mark mark);
/// The dialog of both limits (accept it, then read "boringLong" and "boringShort").
[[nodiscard]] std::unique_ptr<QDialog> makeLimitsDialog(QWidget* parent);

/// Asks for both limits; false when cancelled.
bool editLimits(QWidget* parent);

} // namespace kk::boring
