// SPDX-License-Identifier: GPL-3.0-or-later
// GradeMotion — turns a clip grade's Motion Effects (core/Grade.h) into the effects that draw them.
#pragma once

#include "core/TimelineData.h"

#include <functional>

namespace kk::grademotion {

/// The effects @p motion stands for, in drawing order (temporal noise reduction, spatial noise
/// reduction, motion blur); ids from @p allocateId. Empty for default settings.
[[nodiscard]] QVector<EffectInstance> effectsOf(
    const MotionEffects& motion, const std::function<quint64()>& allocateId);

/// True if any clip of @p data has non-default Motion Effects.
[[nodiscard]] bool anyMotion(const TimelineData& data);

/// Puts the Motion Effects of every clip in front of the clip's own effects of @p data (the copy
/// the renderer draws; the edited timeline keeps them in the grade only).
void addMotionEffects(TimelineData& data);

} // namespace kk::grademotion
