// SPDX-License-Identifier: GPL-3.0-or-later
// Easing — the curve shapes of the easing preset library (spec 15.26): built-in and user
// presets, their maths and how they are applied to one keyframe segment.
#pragma once

#include "core/Animation.h"

#include <QJsonObject>
#include <QString>
#include <QVector>

#include <optional>

namespace kk::easing {

/// How a preset is stored on the keys.
///
/// Bezier shapes (ease, back, user presets) need only the two Free handles of the segment's
/// ends, so they stay editable keys and survive in every older project file. Elastic, spring and
/// bounce cross their end value several times and no single cubic Bezier can do that: they are
/// baked as extra keys inside the segment (Hermite knots with exact tangents), so the project
/// file format, the evaluator and the renderer do not change at all.
enum class Shape {
    Linear, ///< both handles Linear
    Bezier, ///< Free handles from (x1, y1, x2, y2)
    ElasticOut,
    ElasticIn,
    Spring,
    BounceOut,
    BounceIn
};

/// One preset: a unit curve f(t), t in [0, 1], f(0) = 0, f(1) = 1 (it may leave [0, 1]).
struct Preset
{
    QString id; ///< "builtin:<name>" or "user:<uuid>"
    QString name; ///< untranslated English for built-ins, free text for user presets
    bool builtin = true;
    Shape shape = Shape::Bezier;
    /// Bezier control points of the unit curve (x in [0, 1]; the curve runs (0,0) -> (1,1)).
    double x1 = 0.0, y1 = 0.0, x2 = 1.0, y2 = 1.0;
    /// True if applying adds keys inside the segment.
    [[nodiscard]] bool baked() const
    {
        return shape != Shape::Linear && shape != Shape::Bezier;
    }
    friend bool operator==(const Preset&, const Preset&) = default;
};

/// A knot of a baked curve: position, value and the slope df/dt on both sides.
struct Knot
{
    double t = 0.0;
    double v = 0.0;
    double slopeIn = 0.0;
    double slopeOut = 0.0;
};

/// The built-in presets in library order (linear, ease in / out / in-out in three strengths,
/// back, elastic, spring, bounce).
[[nodiscard]] QVector<Preset> builtinPresets();
/// The name of a built-in preset in the UI language (user presets: their own name).
[[nodiscard]] QString displayName(const Preset& preset);

/// The curve value f(t) of @p preset, t clamped to [0, 1] (thumbnails and tests).
[[nodiscard]] double value(const Preset& preset, double t);
/// Knots of a baked shape (empty for the others), first t = 0, last t = 1. With @p frames > 0
/// the times sit on the frame grid of a segment that long.
[[nodiscard]] QVector<Knot> knots(Shape shape, int frames = 0);

/// The shape of the segment from key @p index to the next key as a user preset (Bezier, no id /
/// name), or nullopt for a flat or stepped segment, a missing key or a segment of < 1 frame.
[[nodiscard]] std::optional<Preset> fromSegment(const AnimatedValue& value, qsizetype index);

/// Applies @p preset to the segment from key @p index to the next one (hold / step flags of the
/// two keys are cleared). Baked presets insert keys; their frames are appended to @p added.
/// Returns false if there is no such segment. Segments of < 1 frame are left alone.
bool applyToSegment(
    AnimatedValue& value, qsizetype index, const Preset& preset, QVector<int64_t>* added = nullptr);

/// JSON of a user preset (id, name, x1..y2) and back; nullopt for malformed input.
[[nodiscard]] QJsonObject toJson(const Preset& preset);
[[nodiscard]] std::optional<Preset> fromJson(const QJsonObject& object);

} // namespace kk::easing
