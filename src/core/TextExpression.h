// SPDX-License-Identifier: GPL-3.0-or-later
// TextExpression — expressions whose result is text (issue 32): a text parameter (the Text node's
// Styled Text, a title, a filename) can be connected to a formula such as
//     "Frame: " .. time
//     Text("Angle " .. format("%.1f", Transform1.Angle) .. " deg")
//     timecode()
// The pieces are joined with `..` (Fusion / Lua style). Each piece is a quoted string, a number
// formula of the language of core/Expression.h (variables time, fps, seconds, references such as
// Transform1.Angle or Merge1.Center.X, all the maths functions; a number is shown without
// trailing zeros), or one of the text functions: format / string.format (printf style: %d %i %f
// %e %g %x %s %%, flags - + 0, width, precision), fixed(x, decimals), timecode([frame]) (the
// timeline timecode, HH:MM:SS:FF), clock(seconds) (H:MM:SS.hh), timer(start, "down"|"up") (a
// countdown or a clock, Fusion's Text Timer), upper(text), lower(text). Text(...) around the
// whole formula is allowed (Fusion's way to write a text expression).
//
// Like the number language it reads values and never changes anything, always ends, and reports
// an error instead of a value. The design (a restricted language compiled once, with string
// results for string parameters) follows Natron's string parameter expressions and Blender's
// driver expressions; the code is written for Kinoklip.
#pragma once

#include "core/Animation.h"

#include <QString>
#include <QStringList>

#include <memory>

namespace kk::textexpr {

/// Everything besides parameter values that a text formula can see.
struct Context
{
    double time = 0.0; ///< the composition frame ("time")
    double fps = 25.0; ///< the timeline frame rate
    /// Added to `time` to get the timeline timecode frame: the clip's first frame plus the
    /// timeline's starting timecode.
    double timecodeOffset = 0.0;
};

/// A compiled text formula. Immutable and thread-safe.
class Program
{
public:
    ~Program();
    /// Compiles @p text (cached). Returns nullptr and fills @p error (translated) for an empty
    /// formula, one over 2000 characters, or a syntax error.
    [[nodiscard]] static std::shared_ptr<const Program> compile(
        const QString& text, QString* error = nullptr);
    /// Parameter references in order of first use ("Transform1.Angle").
    [[nodiscard]] const QStringList& references() const { return m_refs; }
    /// The text for @p ctx; @p refs holds the values of references() in order (nullptr: all 0).
    [[nodiscard]] QString evaluate(const Context& ctx, const double* refs) const;

    struct Node;

private:
    Program() = default;
    std::unique_ptr<Node> m_root;
    QStringList m_refs;
    friend class TextParser;
};

/// A number as text: whole numbers without decimals, others with up to 6 decimals, no trailing
/// zeros. "0" for NaN / infinity.
[[nodiscard]] QString formatNumber(double v);
/// Timecode HH:MM:SS:FF of frame @p frame at @p fps (non-drop).
[[nodiscard]] QString formatTimecode(double frame, double fps);
/// Seconds as M:SS.hh, or H:MM:SS.hh from one hour on.
[[nodiscard]] QString formatClock(double seconds);

/// The ParamSet key that stores the formula of text parameter @p key (a static string). It is
/// kept apart from every descriptor key by its "~" prefix, like the modifier controls.
[[nodiscard]] QString expressionKey(const QString& key);
/// True for a key made by expressionKey().
[[nodiscard]] bool isExpressionKey(const QString& key);
/// The parameter an expressionKey() belongs to.
[[nodiscard]] QString parameterOf(const QString& expressionKey);
/// The formula of text parameter @p key, or empty.
[[nodiscard]] QString expressionOf(const ParamSet& params, const QString& key);
/// Sets (or, with an empty @p text, removes) the formula of text parameter @p key. The stored
/// text of the parameter is kept: it is what shows while the formula has an error.
void setExpression(ParamSet& params, const QString& key, const QString& text);
/// True if any parameter of @p params has a text formula.
[[nodiscard]] bool hasExpressions(const ParamSet& params);

} // namespace kk::textexpr
