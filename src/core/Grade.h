// SPDX-License-Identifier: GPL-3.0-or-later
// Grade — the colour grade of the Color page (docs/color-page.md): a small node graph of
// corrector nodes (primaries, curves, HSL qualifier, power windows, LUT) and parallel / layer
// mixer nodes. A clip has one (ClipData::grade), a timeline has one applied after every clip
// (TimelineData::grade). Plain value types plus pure graph helpers; the maths lives in
// core/GradeMath.h, rendering in render/GlGrade (GPU) and render/CpuGrade (CPU fallback).
#pragma once

#include "core/Animation.h"
#include "core/EffectInstance.h"

#include <QMap>
#include <QPointF>
#include <QString>
#include <QVector>

#include <array>
#include <cstdint>
#include <utility>
#include <vector>

namespace kk {

/// What a grade node does.
enum class GradeNodeType : quint8 {
    /// A corrector: primaries, curves and LUT, limited by its key (qualifier x windows) and
    /// mixed with its input by the node's Mix. Exactly one input (0 = the grade's input
    /// picture: the clip after its Edit page effects, or the timeline composite).
    Corrector,
    /// Parallel mixer: the equal-weight average of its inputs (usually correctors fed from
    /// the same picture), so corrections made in parallel do not stack.
    Parallel,
    /// Layer mixer: input 0 at the bottom, every further input laid over the result with its
    /// node's key as alpha (1 for nodes without a key, and for mixers); the last input is on
    /// top.
    Layer,
    /// Key Mixer: combines the key outputs of its inputs (nodes that have a key) into one key:
    /// the sum of every input's key times its gain (inverted inputs count 1 - key), clamped to
    /// 0..1. It has no picture; its key output feeds the key input of a node, another Key Mixer
    /// or the Alpha Output. An input of 0 is an unconnected slot and counts nothing.
    KeyMixer,
    /// Splitter: splits its input into three outputs (ports 0, 1, 2 = the red, green and blue
    /// channel, each as a grey picture).
    Splitter,
    /// Combiner: three inputs (red, green, blue); the output takes the red channel of input 0,
    /// the green channel of input 1 and the blue channel of input 2 (the Splitter's inverse).
    Combiner,
    /// Compound node: the nodes whose GradeNode::compound is this node's id, shown as one node.
    /// `inputs[0]` is the picture they read (members read it by naming it themselves), the
    /// output (and key output) is the output of GradeNode::innerOutput. Bypassed it passes its
    /// input. The graph is flat: evaluation resolves the compound to its inner output.
    Compound,
    /// Alpha Output: the key on its key input becomes the alpha of the graded picture (the
    /// clip's alpha in the composite). It has no picture ports and does not need the grade
    /// output to reach it; at most one is used.
    AlphaOutput
};

/// One control point of a curve; x and y in 0..1.
struct CurvePoint
{
    double x = 0.0;
    double y = 0.0;
    friend bool operator==(const CurvePoint&, const CurvePoint&) = default;
};

/// Control points of one curve, sorted by x. Empty = neutral (identity / no change).
using CurvePoints = QVector<CurvePoint>;

/// The curves of a corrector node (Curves palette).
enum class GradeCurve : quint8 {
    Luma, ///< Y (custom curve): applied to R, G and B alike, before the channel curves
    Red,
    Green,
    Blue,
    HueHue, ///< hue vs hue: y 0.5 = no shift, 0 / 1 = -/+ half a turn
    HueSat, ///< hue vs saturation: y 0.5 = unchanged, 0 = grey, 1 = double
    HueLum, ///< hue vs luminance: y 0.5 = unchanged, 0 = luma to 0, 1 = double luma
    LumSat, ///< luma vs saturation: y 0.5 = unchanged, 0 = grey, 1 = double
    SatSat, ///< saturation vs saturation: y 0.5 = unchanged, 0 = grey, 1 = double
    SatLum ///< saturation vs luminance: y 0.5 = unchanged, 0 = luma to 0, 1 = double luma
};
/// Number of GradeCurve values.
inline constexpr int kGradeCurveCount = 10;

/// True for the curves whose x is a hue (periodic: x = 0 and x = 1 are the same hue).
[[nodiscard]] constexpr bool isHueCurve(GradeCurve c)
{
    return c == GradeCurve::HueHue || c == GradeCurve::HueSat || c == GradeCurve::HueLum;
}
/// True for the Y / R / G / B curves (output = input when neutral).
[[nodiscard]] constexpr bool isChannelCurve(GradeCurve c)
{
    return int(c) <= int(GradeCurve::Blue);
}
/// The neutral output of curve @p c: y = x for the Y/R/G/B curves (returned as -1), 0.5 for
/// the hue / luma / saturation curves.
[[nodiscard]] constexpr double curveNeutral(GradeCurve c)
{
    return isChannelCurve(c) ? -1.0 : 0.5;
}

/// The curves of a node. Plain value type.
struct GradeCurves
{
    std::array<CurvePoints, kGradeCurveCount> points;

    [[nodiscard]] const CurvePoints& operator[](GradeCurve c) const { return points[size_t(c)]; }
    [[nodiscard]] CurvePoints& operator[](GradeCurve c) { return points[size_t(c)]; }
    /// True if curve @p c is neutral (no points, or every point on the neutral line).
    [[nodiscard]] bool isIdentity(GradeCurve c) const;
    /// True if every curve is neutral.
    [[nodiscard]] bool isIdentity() const;
    friend bool operator==(const GradeCurves&, const GradeCurves&) = default;
};

/// What the qualifier selects by (the Qualifier palette's mode buttons).
enum class QualifierMode : quint8 {
    Hsl, ///< hue, saturation and lightness ranges
    Rgb, ///< red, green and blue ranges
    Luma, ///< the luma range only (hue and saturation ignored)
    ThreeD ///< picked colours: everything near a picked colour in RGB space
};

/// One colour picked in the 3D qualifier mode: straight RGB (0..1); a subtracted colour
/// (Pick -) takes its neighbourhood out of the selection again.
struct GradeQualifierColor
{
    float r = 0.0f;
    float g = 0.0f;
    float b = 0.0f;
    bool subtract = false;
    friend bool operator==(const GradeQualifierColor&, const GradeQualifierColor&) = default;
};

/// Most colours the 3D qualifier keeps (the GPU pass reads them from a uniform array).
inline constexpr int kMaxQualifierColors = 32;

/// Qualifier of a corrector node: a soft key selecting pixels of the node's INPUT by hue,
/// saturation and lightness (HSL mode), by red, green and blue (RGB), by luma only (Luma) or
/// by picked colours (3D). Ranges are 0..1 (hue in turns, 0 = red, 1/3 = green, 2/3 = blue).
/// Softness widens each edge by a smooth ramp outside the range. The Matte Finesse values
/// clean the key picture afterwards (spec 108). Not keyframeable (a qualifier follows the
/// picture, not the time).
struct GradeQualifier
{
    bool enabled = false;
    bool invert = false;
    bool useHue = true;
    bool useSat = true;
    bool useLum = true;
    double hueCenter = 0.0; ///< turns
    double hueWidth = 0.1; ///< full width of the selected hue range, turns (0..1)
    double hueSoft = 0.05; ///< turns
    double satLow = 0.2;
    double satHigh = 1.0;
    double satSoft = 0.05;
    double lumLow = 0.0;
    double lumHigh = 1.0;
    double lumSoft = 0.05;

    QualifierMode mode = QualifierMode::Hsl;
    // RGB mode: a range per channel (low, high, softness), each switchable.
    bool useRed = true;
    bool useGreen = true;
    bool useBlue = true;
    double redLow = 0.0, redHigh = 1.0, redSoft = 0.05;
    double greenLow = 0.0, greenHigh = 1.0, greenSoft = 0.05;
    double blueLow = 0.0, blueHigh = 1.0, blueSoft = 0.05;
    // 3D mode: the picked colours, how far around each the selection reaches (RGB distance,
    // 0..1) and how softly it fades out beyond that.
    QVector<GradeQualifierColor> colors;
    double colorRange = 0.12;
    double colorSoft = 0.1;

    // Matte Finesse (all 0 = off). Clean Black / Clean White 0..1 remove specks of the
    // matte's white from the black area / of black from the white area; Shrink / Grow
    // -1..1 (negative shrinks); Blur Radius 0..1; In / Out Ratio -1..1 (positive moves
    // the blur inside the matte, negative outside); Denoise 0..1.
    double cleanBlack = 0.0;
    double cleanWhite = 0.0;
    double shrinkGrow = 0.0;
    double blurRadius = 0.0;
    double inOutRatio = 0.0;
    double denoise = 0.0;

    /// True when any Matte Finesse value is set.
    [[nodiscard]] bool hasFinesse() const
    {
        return cleanBlack != 0.0 || cleanWhite != 0.0 || shrinkGrow != 0.0 || blurRadius != 0.0
            || inOutRatio != 0.0 || denoise != 0.0;
    }
    friend bool operator==(const GradeQualifier&, const GradeQualifier&) = default;
};

/// Shape of a power window.
enum class GradeWindowShape : quint8 {
    Circle, ///< ellipse of Width x Height
    Linear, ///< rectangle of Width x Height (Resolve's "linear" window)
    Polygon, ///< closed polygon (GradeWindow::points)
    Gradient, ///< half plane: selects the side above the line through the centre (before rotation)
    Curve ///< closed Bezier curve (GradeWindow::points with tangent handles)
};

/// Well-known keys of GradeWindow::params (all keyframeable). Positions and sizes are
/// fractions of the graded picture (the clip's content or the timeline frame): x 0 = left,
/// 1 = right; y 0 = top, 1 = bottom. Softness is a fraction of the picture height.
namespace gradewindowkeys {
inline const QString CenterX = QStringLiteral("centerX"); ///< default 0.5
inline const QString CenterY = QStringLiteral("centerY"); ///< default 0.5
inline const QString Width = QStringLiteral("width"); ///< fraction of the width; default 0.5
inline const QString Height = QStringLiteral("height"); ///< of the height; default 0.5
inline const QString Rotation = QStringLiteral("rotation"); ///< degrees clockwise; default 0
inline const QString SoftIn = QStringLiteral("softIn"); ///< soft edge inside; default 0
inline const QString SoftOut = QStringLiteral("softOut"); ///< soft edge outside; default 0.05
inline const QString Opacity = QStringLiteral("opacity"); ///< 0..1; default 1
/// Documented default of @p key (unknown keys: 0).
[[nodiscard]] double defaultValue(QStringView key);
/// Every window key, in inspector order.
[[nodiscard]] const QVector<QString>& allKeys();
/// Translated label of @p key.
[[nodiscard]] QString label(const QString& key);
} // namespace gradewindowkeys

/// Largest number of windows a node renders (more are ignored) and of polygon points.
inline constexpr int kMaxGradeWindows = 8;
inline constexpr int kMaxWindowPoints = 32;

/// One point of a Polygon or Curve window, in window units (-0.5..0.5 of Width / Height around
/// the centre, y down, before rotation). The handles are offsets from @p pos in the same
/// units; a Polygon ignores them. A smooth point keeps its two handles collinear when one is
/// dragged.
struct GradeWindowPoint
{
    QPointF pos;
    QPointF inHandle; ///< control point of the span arriving at this point = pos + inHandle
    QPointF outHandle; ///< control point of the span leaving this point = pos + outHandle
    bool smooth = false;
    [[nodiscard]] bool hasHandles() const { return !inHandle.isNull() || !outHandle.isNull(); }
    friend bool operator==(const GradeWindowPoint&, const GradeWindowPoint&) = default;
};
using GradeWindowShapePoints = QVector<GradeWindowPoint>;

/// Largest number of line pieces the outline of a Curve window is flattened into.
inline constexpr int kMaxWindowOutlinePoints = 256;

/// Point @p index with automatic (Catmull-Rom) handles: the tangent along the neighbours,
/// a sixth of their distance long (the "smooth" command; a "cusp" zeroes the handles).
[[nodiscard]] GradeWindowPoint smoothedPoint(const GradeWindowShapePoints& points, int index);
/// Inserts a point after @p index at parameter @p t of that span (0..1). A Curve span is split
/// with de Casteljau so the outline stays; a Polygon span (no handles) gets a point on the edge.
/// Returns false when @p index is out of range or the shape is full.
bool insertWindowPoint(GradeWindowShapePoints& points, int index, double t);
/// Position and tangent-free evaluation of span @p index (to the next point) at @p t.
[[nodiscard]] QPointF windowSpanPoint(const GradeWindowShapePoints& points, int index, double t);

/// A power window of a corrector node. Windows combine as a union (m = M + w - M w, each
/// window's coverage w after its invert and opacity); the result multiplies the qualifier key.
struct GradeWindow
{
    quint64 id = 0; ///< unique within the grade (shares ClipGrade::allocateId() with nodes)
    GradeWindowShape shape = GradeWindowShape::Circle;
    bool enabled = true;
    bool invert = false;
    ParamSet params; ///< gradewindowkeys::*
    /// Polygon and Curve: the static shape; at most kMaxWindowPoints are used. Unused while
    /// shapeKeys is not empty.
    GradeWindowShapePoints points;
    /// Shape keyframes (window-local frame -> points). Every key has as many points as `points`
    /// (inserting or deleting a point edits all of them). Empty = the static shape.
    QMap<int64_t, GradeWindowShapePoints> shapeKeys;

    /// The shape at @p localFrame: the static one without keys; else held before the first and
    /// after the last key, linearly blended (positions and handles) between neighbours.
    [[nodiscard]] GradeWindowShapePoints shapeAt(int64_t localFrame) const;

    /// Value of @p key at @p localFrame with its documented default.
    [[nodiscard]] double value(const QString& key, int64_t localFrame) const
    {
        return params.value(key, localFrame, gradewindowkeys::defaultValue(key));
    }
    /// True if the window contributes (enabled; a polygon needs 3 points).
    [[nodiscard]] bool isRenderable() const;
    friend bool operator==(const GradeWindow&, const GradeWindow&) = default;
};

/// Stable string ids of window shapes ("circle", "linear", "polygon", "gradient", "curve").
[[nodiscard]] QString gradeWindowShapeToString(GradeWindowShape shape);
[[nodiscard]] GradeWindowShape gradeWindowShapeFromString(const QString& text);

/// Interpolation of a node's 3D LUT.
enum class LutInterpolation : quint8 {
    Tetrahedral, ///< the default (smoother on neutral axes)
    Trilinear
};

/// Well-known keys of GradeNode::params (all keyframeable; RGB channels R/G/B and the master
/// Y of each wheel). Units: lift / gamma / offset are additive offsets (0 = neutral), gain a
/// factor (1 = neutral), contrast a factor around the pivot, saturation a factor, hue degrees,
/// temperature / tint -1..1 (0 = neutral), lum mix 0..1, mix 0..1 (the node's opacity).
namespace gradekeys {
inline const QString LiftR = QStringLiteral("liftR");
inline const QString LiftG = QStringLiteral("liftG");
inline const QString LiftB = QStringLiteral("liftB");
inline const QString LiftY = QStringLiteral("liftY");
inline const QString GammaR = QStringLiteral("gammaR");
inline const QString GammaG = QStringLiteral("gammaG");
inline const QString GammaB = QStringLiteral("gammaB");
inline const QString GammaY = QStringLiteral("gammaY");
inline const QString GainR = QStringLiteral("gainR");
inline const QString GainG = QStringLiteral("gainG");
inline const QString GainB = QStringLiteral("gainB");
inline const QString GainY = QStringLiteral("gainY");
inline const QString OffsetR = QStringLiteral("offsetR");
inline const QString OffsetG = QStringLiteral("offsetG");
inline const QString OffsetB = QStringLiteral("offsetB");
inline const QString OffsetY = QStringLiteral("offsetY");
inline const QString Contrast = QStringLiteral("contrast"); ///< factor; default 1
inline const QString Pivot = QStringLiteral("pivot"); ///< 0..1; default 0.435
inline const QString Saturation = QStringLiteral("saturation"); ///< factor; default 1
inline const QString Hue = QStringLiteral("hue"); ///< degrees; default 0
inline const QString Temperature = QStringLiteral("temperature"); ///< -1..1; default 0
inline const QString Tint = QStringLiteral("tint"); ///< -1..1 (+ = magenta); default 0
inline const QString LumMix = QStringLiteral("lumMix"); ///< 0..1; default 1
inline const QString Mix = QStringLiteral("mix"); ///< 0..1 node opacity; default 1

// Primaries extras (Resolve's units: -100..100, 0 = neutral; the maths divides by 100).
inline const QString ColorBoost = QStringLiteral("colorBoost"); ///< vibrance: low saturation first
inline const QString Shadows = QStringLiteral("shadows"); ///< Shad: lifts (+) or crushes (-) darks
inline const QString Highlights = QStringLiteral("highlights"); ///< Hi: raises (+) or recovers (-) brights
inline const QString MidtoneDetail = QStringLiteral("midtoneDetail"); ///< MD: local contrast (+) / soften (-)

// Soft Clip of the custom curves (Curves palette): limits the picture to Low .. High, the
// corners rounded over the Soft values (0..1; a soft of 1 rounds half the range).
inline const QString SoftClipLow = QStringLiteral("softClipLow"); ///< default 0
inline const QString SoftClipLowSoft = QStringLiteral("softClipLowSoft"); ///< default 0
inline const QString SoftClipHigh = QStringLiteral("softClipHigh"); ///< default 1
inline const QString SoftClipHighSoft = QStringLiteral("softClipHighSoft"); ///< default 0

// Log palette: Shadow, Midtone, Highlight and Offset wheels (R, G, B and master Y, additive,
// 0 = neutral) and the two range boundaries between the zones.
inline const QString LogShadowR = QStringLiteral("logShadowR");
inline const QString LogShadowG = QStringLiteral("logShadowG");
inline const QString LogShadowB = QStringLiteral("logShadowB");
inline const QString LogShadowY = QStringLiteral("logShadowY");
inline const QString LogMidR = QStringLiteral("logMidR");
inline const QString LogMidG = QStringLiteral("logMidG");
inline const QString LogMidB = QStringLiteral("logMidB");
inline const QString LogMidY = QStringLiteral("logMidY");
inline const QString LogHighR = QStringLiteral("logHighR");
inline const QString LogHighG = QStringLiteral("logHighG");
inline const QString LogHighB = QStringLiteral("logHighB");
inline const QString LogHighY = QStringLiteral("logHighY");
inline const QString LogOffsetR = QStringLiteral("logOffsetR");
inline const QString LogOffsetG = QStringLiteral("logOffsetG");
inline const QString LogOffsetB = QStringLiteral("logOffsetB");
inline const QString LogOffsetY = QStringLiteral("logOffsetY");
inline const QString LogLowRange = QStringLiteral("logLowRange"); ///< shadow / midtone boundary; default 0.33
inline const QString LogHighRange = QStringLiteral("logHighRange"); ///< midtone / highlight boundary; default 0.55
/// True for a Log palette key.
[[nodiscard]] bool isLogKey(QStringView key);

// Blur palette (Blur / Sharpen / Mist modes, see grademath::BlurValues). Radius 0.5 = no
// change in the Blur and Sharpen modes; Mist radius 0 = none.
inline const QString BlurRadiusR = QStringLiteral("blurRadiusR"); ///< 0..1; default 0.5
inline const QString BlurRadiusG = QStringLiteral("blurRadiusG");
inline const QString BlurRadiusB = QStringLiteral("blurRadiusB");
inline const QString BlurRatio = QStringLiteral("blurRatio"); ///< H/V ratio 0..1; default 0.5
inline const QString BlurScaling = QStringLiteral("blurScaling"); ///< 0..1; default 0.5 (x1)
inline const QString SharpRadiusR = QStringLiteral("sharpRadiusR"); ///< 0..1; default 0.5
inline const QString SharpRadiusG = QStringLiteral("sharpRadiusG");
inline const QString SharpRadiusB = QStringLiteral("sharpRadiusB");
inline const QString SharpRatio = QStringLiteral("sharpRatio"); ///< default 0.5
inline const QString SharpScaling = QStringLiteral("sharpScaling"); ///< default 0.5
inline const QString SharpCoring = QStringLiteral("sharpCoring"); ///< Coring Softness; default 0
inline const QString SharpLevel = QStringLiteral("sharpLevel"); ///< 0..1; default 0.5
inline const QString MistRadius = QStringLiteral("mistRadius"); ///< 0..1; default 0 (none)
inline const QString MistRatio = QStringLiteral("mistRatio"); ///< default 0.5
inline const QString MistScaling = QStringLiteral("mistScaling"); ///< default 0.5
inline const QString MistMix = QStringLiteral("mistMix"); ///< 0..1; default 0.5
// RGB Mixer palette (see grademath::MixerValues). Mixer<Out><In>: how much of input channel
// In goes into output channel Out; defaults are the identity matrix. Range -2..2.
inline const QString MixerRR = QStringLiteral("mixerRR"); ///< default 1
inline const QString MixerRG = QStringLiteral("mixerRG"); ///< default 0
inline const QString MixerRB = QStringLiteral("mixerRB");
inline const QString MixerGR = QStringLiteral("mixerGR");
inline const QString MixerGG = QStringLiteral("mixerGG"); ///< default 1
inline const QString MixerGB = QStringLiteral("mixerGB");
inline const QString MixerBR = QStringLiteral("mixerBR");
inline const QString MixerBG = QStringLiteral("mixerBG");
inline const QString MixerBB = QStringLiteral("mixerBB"); ///< default 1
// Monochrome grey weights (used only while Monochrome is on); defaults sum to 1.
inline const QString MixerMonoR = QStringLiteral("mixerMonoR"); ///< default 0.3
inline const QString MixerMonoG = QStringLiteral("mixerMonoG"); ///< default 0.59
inline const QString MixerMonoB = QStringLiteral("mixerMonoB"); ///< default 0.11
// The two check boxes, stored as 0 / 1 parameters (on from 0.5 up) so they keyframe and undo
// like the sliders.
inline const QString MixerMono = QStringLiteral("mixerMono"); ///< Monochrome; default 0
inline const QString MixerPreserve = QStringLiteral("mixerPreserve"); ///< Preserve Luminance
/// Color Match (spec 315): the transfer functions (grademath::ChartGamma) the matrix is applied
/// between: the picture is decoded with Source, mixed in linear light, encoded with Target.
/// Source 0 (the default) = the RGB Mixer's plain matrix on the encoded picture.
inline const QString MixerSourceGamma = QStringLiteral("mixerSourceGamma");
inline const QString MixerTargetGamma = QStringLiteral("mixerTargetGamma");
/// The RGB Mixer keys (every key above from MixerRR on), in palette order.
[[nodiscard]] const QVector<QString>& rgbMixerKeys();
/// True for an RGB Mixer key.
[[nodiscard]] bool isRgbMixerKey(QStringView key);

// AgX (see grademath::AgxValues): a tone mapping step at the end of the node's corrections.
// Enum parameters are stored as numbers (rounded to the nearest whole value) so they keyframe,
// undo and save like the sliders.
inline const QString AgxOn = QStringLiteral("agxOn"); ///< 0 / 1 (on from 0.5 up); default 0
inline const QString AgxInput = QStringLiteral("agxInput"); ///< AgxInput; default 0 (Rec. 709)
inline const QString AgxExposure = QStringLiteral("agxExposure"); ///< stops, -8..8; default 0
inline const QString AgxLook = QStringLiteral("agxLook"); ///< AgxLook; default 0 (None)
inline const QString AgxOutput = QStringLiteral("agxOutput"); ///< AgxOutput; default 0 (Rec. 709)
/// The AgX keys, in palette order.
[[nodiscard]] const QVector<QString>& agxKeys();
/// True for an AgX key.
[[nodiscard]] bool isAgxKey(QStringView key);


// HDR palette (see grademath::HdrValues): six wheels, each R, G, B (puck, 0 = neutral; 1.0 is
// 4 stops of tint) and the master Y = exposure in stops (-4..4); a saturation per zone (factor,
// default 1); the Range (the zone's upper edge, in stops from mid grey 18 %) and Falloff
// (width of the transition, stops) of Shadow, Light and Highlight. The Black Offset wheel is
// additive in linear light and fades out towards white.
inline const QString HdrGlobalR = QStringLiteral("hdrGlobalR");
inline const QString HdrGlobalG = QStringLiteral("hdrGlobalG");
inline const QString HdrGlobalB = QStringLiteral("hdrGlobalB");
inline const QString HdrGlobalY = QStringLiteral("hdrGlobalY");
inline const QString HdrShadowR = QStringLiteral("hdrShadowR");
inline const QString HdrShadowG = QStringLiteral("hdrShadowG");
inline const QString HdrShadowB = QStringLiteral("hdrShadowB");
inline const QString HdrShadowY = QStringLiteral("hdrShadowY");
inline const QString HdrLightR = QStringLiteral("hdrLightR");
inline const QString HdrLightG = QStringLiteral("hdrLightG");
inline const QString HdrLightB = QStringLiteral("hdrLightB");
inline const QString HdrLightY = QStringLiteral("hdrLightY");
inline const QString HdrHighlightR = QStringLiteral("hdrHighlightR");
inline const QString HdrHighlightG = QStringLiteral("hdrHighlightG");
inline const QString HdrHighlightB = QStringLiteral("hdrHighlightB");
inline const QString HdrHighlightY = QStringLiteral("hdrHighlightY");
inline const QString HdrSpecularR = QStringLiteral("hdrSpecularR");
inline const QString HdrSpecularG = QStringLiteral("hdrSpecularG");
inline const QString HdrSpecularB = QStringLiteral("hdrSpecularB");
inline const QString HdrSpecularY = QStringLiteral("hdrSpecularY");
inline const QString HdrBlackR = QStringLiteral("hdrBlackR");
inline const QString HdrBlackG = QStringLiteral("hdrBlackG");
inline const QString HdrBlackB = QStringLiteral("hdrBlackB");
inline const QString HdrBlackY = QStringLiteral("hdrBlackY");
inline const QString HdrGlobalSat = QStringLiteral("hdrGlobalSat"); ///< factor; default 1
inline const QString HdrShadowSat = QStringLiteral("hdrShadowSat");
inline const QString HdrLightSat = QStringLiteral("hdrLightSat");
inline const QString HdrHighlightSat = QStringLiteral("hdrHighlightSat");
inline const QString HdrSpecularSat = QStringLiteral("hdrSpecularSat");
inline const QString HdrShadowRange = QStringLiteral("hdrShadowRange"); ///< stops; default -1.5
inline const QString HdrShadowFalloff = QStringLiteral("hdrShadowFalloff"); ///< stops; default 1.5
inline const QString HdrLightRange = QStringLiteral("hdrLightRange"); ///< default 1
inline const QString HdrLightFalloff = QStringLiteral("hdrLightFalloff");
inline const QString HdrHighlightRange = QStringLiteral("hdrHighlightRange"); ///< default 3
inline const QString HdrHighlightFalloff = QStringLiteral("hdrHighlightFalloff");
/// The HDR keys, in palette order (wheels first).
[[nodiscard]] const QVector<QString>& hdrKeys();
/// True for an HDR palette key.
[[nodiscard]] bool isHdrKey(QStringView key);
/// True for the Range / Falloff keys (they matter only together with a wheel or saturation).
[[nodiscard]] bool isHdrZoneKey(QStringView key);

/// The blur palette keys (every key above from BlurRadiusR on), in palette order.
[[nodiscard]] const QVector<QString>& blurKeys();
/// True for a blur palette key.
[[nodiscard]] bool isBlurKey(QStringView key);

/// The colour wheels: the four of the Primaries palette (Lift, Gamma, Gain, Offset) and the four
/// of the Log palette (Shadow, Midtone, Highlight, Offset), each in palette order; then the six of
/// the HDR palette (Global, Shadow, Light, Highlight, Specular, Black Offset).
enum class Wheel : quint8 {
    Lift,
    Gamma,
    Gain,
    Offset,
    LogShadow,
    LogMidtone,
    LogHighlight,
    LogOffset,
    HdrGlobal,
    HdrShadow,
    HdrLight,
    HdrHighlight,
    HdrSpecular,
    HdrBlack
};
/// Number of Wheel values.
inline constexpr int kWheelCount = 14;
/// Key of channel @p channel (0 R, 1 G, 2 B, 3 master Y) of wheel @p wheel.
[[nodiscard]] const QString& wheelKey(Wheel wheel, int channel);
/// Documented default of grade parameter @p key (unknown keys: 0).
[[nodiscard]] double defaultValue(QStringView key);
/// Every node key, wheels first (keyframe editors, reset, tests).
[[nodiscard]] const QVector<QString>& allKeys();
/// Translated label of @p key ("Lift R", "Contrast", ...).
[[nodiscard]] QString label(const QString& key);
/// Useful editing range of @p key (curve editor fallback range, field limits).
[[nodiscard]] std::pair<double, double> range(const QString& key);
} // namespace gradekeys

/// What the picture's numbers mean before AgX (the AgX node's Input, values of gradekeys::AgxInput).
/// Only the transfer function is undone; the colours are taken as Rec. 709 primaries.
enum class AgxInput { Rec709 = 0, Srgb, Linear, AppleLog, SLog3, VLog, LogC3, Count };
/// The AgX looks (gradekeys::AgxLook): ASC CDL style grades of the minimal AgX port.
enum class AgxLook { None = 0, Punchy, Golden, Greyscale, Count };
/// What the picture is encoded as after AgX (gradekeys::AgxOutput).
enum class AgxOutput { Rec709 = 0, Srgb, Count };

/// Output tone mapping of a project (Project Settings > Color Management): AgX over the
/// timeline picture after the timeline grade. Off by default, so old projects do not change.
struct ToneMap
{
    bool agx = false;
    AgxLook look = AgxLook::None;
    friend bool operator==(const ToneMap&, const ToneMap&) = default;
};

/// The Color Warper palette of a node: two pin meshes that move colours smoothly. Hue - Sat:
/// the columns run round the hue circle (they wrap), the rows from the grey centre (row 0) out
/// to full saturation. Chroma - Luma: the columns run from grey (column 0) to full chroma, the
/// rows from black to white. Every vertex holds a displacement (dx, dy) of that vertex's colour:
/// Hue - Sat (turns of hue, saturation); Chroma - Luma (chroma, luma). The grey axis stays grey:
/// Hue - Sat row 0 and the dx of Chroma - Luma column 0 count as 0 whatever is stored.
/// Empty vectors = no pin moved.
inline constexpr int kWarpMaxCols = 24;
inline constexpr int kWarpMaxRows = 8;
/// Number of resolution levels (Low, Medium, High).
inline constexpr int kWarpResolutions = 3;
enum class WarpGrid : quint8 { HueSat, ChromaLuma };
/// Columns and rows of @p grid at resolution level @p resolution (0..2, clamped).
[[nodiscard]] std::pair<int, int> warpGridSize(WarpGrid grid, int resolution);

struct GradeWarp
{
    quint8 resolution = 1; ///< 0 Low, 1 Medium, 2 High
    QVector<float> hueSat; ///< 2 floats per vertex, index (row * cols + col) * 2
    QVector<float> chromaLuma;

    [[nodiscard]] const QVector<float>& pins(WarpGrid grid) const
    {
        return grid == WarpGrid::HueSat ? hueSat : chromaLuma;
    }
    [[nodiscard]] QVector<float>& pins(WarpGrid grid)
    {
        return grid == WarpGrid::HueSat ? hueSat : chromaLuma;
    }
    /// True if no pin of @p grid is moved.
    [[nodiscard]] bool isIdentity(WarpGrid grid) const;
    /// True if neither mesh moves a colour.
    [[nodiscard]] bool isIdentity() const;
    /// Displacement of vertex (@p col, @p row) of @p grid (0, 0 if none is stored).
    [[nodiscard]] std::pair<float, float> pin(WarpGrid grid, int col, int row) const;
    /// Sets that vertex's displacement (allocates the mesh; clears it again when all are 0).
    void setPin(WarpGrid grid, int col, int row, float dx, float dy);
    friend bool operator==(const GradeWarp&, const GradeWarp&) = default;
};

/// One frame of a node's tracker data (Color page Tracker palette): how the tracked subject
/// moved, turned and grew since the frame the track started on. dx / dy are fractions of the
/// picture width / height (x right, y down), sx / sy scale factors (1 = unchanged), rot degrees
/// clockwise.
struct GradeTrackSample
{
    double dx = 0.0;
    double dy = 0.0;
    double sx = 1.0;
    double sy = 1.0;
    double rot = 0.0;
    friend bool operator==(const GradeTrackSample&, const GradeTrackSample&) = default;
};

/// The tracker data of a corrector node: its windows follow the subject. One sample per frame
/// (clip-local frames for a clip grade, timeline frames for the timeline grade), held at both
/// ends. The windows keep their own (keyframeable) values; the sample moves, scales and turns
/// them about `pivot`, the picture fraction the track started from, so a window dragged
/// afterwards still follows. Empty = no tracker data.
struct GradeTrack
{
    int64_t firstFrame = 0; ///< frame of samples[0]
    QVector<GradeTrackSample> samples;
    QPointF pivot {0.5, 0.5}; ///< picture fractions, y down
    // What the windows take from the track (the Tracker palette's checkboxes). Zoom, Rotate and
    // 3D need a track made with them on.
    bool pan = true;
    bool tilt = true;
    bool zoom = false;
    bool rotate = false;
    bool perspective = false; ///< 3D: Width and Height scale on their own
    /// True when the node has tracked frames.
    [[nodiscard]] bool hasData() const { return !samples.isEmpty(); }
    [[nodiscard]] int64_t lastFrame() const { return firstFrame + samples.size() - 1; }
    /// The raw sample at @p frame (held at the ends; the identity without data).
    [[nodiscard]] GradeTrackSample at(int64_t frame) const;
    /// The sample at @p frame with the checkboxes applied (an unchecked part stays neutral;
    /// Zoom without 3D scales Width and Height alike).
    [[nodiscard]] GradeTrackSample applied(int64_t frame) const;
    friend bool operator==(const GradeTrack&, const GradeTrack&) = default;
};

/// A Magic Mask limiting a corrector node (Color page Magic Mask palette, spec 226): the matte of
/// a person or object that an AI model followed through the clip. The matte pictures are not in
/// the grade: they live in the MagicMaskStore (src/magicmask) under `id`, one per grade frame,
/// and in the project's cache folder. id 0 = none. The matte multiplies the node's key like a
/// window does.
struct GradeMagicMask
{
    quint64 id = 0; ///< key of the matte pictures; 0 = no Magic Mask on the node
    bool enabled = true; ///< false keeps the mask but does not limit the node
    bool invert = false; ///< limit the node to everything except the subject
    double softness = 0.0; ///< edge softness 0..100 (0 = the model's edge)
    /// True if the node has a Magic Mask that limits it.
    [[nodiscard]] bool active() const { return id != 0 && enabled; }
    friend bool operator==(const GradeMagicMask&, const GradeMagicMask&) = default;
};

/// A Depth Range limiting a corrector node (spec 382): only what lies between two distances,
/// as an AI model estimates them in the clip's source picture, is corrected. It multiplies the
/// node's key like a window does. Distances are percent: 0 = nearest, 100 = farthest.
struct GradeDepthRange
{
    bool enabled = false;
    bool invert = false;
    double nearLimit = 0.0;
    double farLimit = 50.0;
    double softness = 10.0;
    friend bool operator==(const GradeDepthRange&, const GradeDepthRange&) = default;
};

/// One node of a grade.
struct GradeNode
{
    quint64 id = 0; ///< unique within the grade (ClipGrade::allocateId()); never 0
    GradeNodeType type = GradeNodeType::Corrector;
    QString label; ///< user label; empty = the node number ("01", "02", ...)
    bool enabled = true; ///< false = bypassed: passes its input through (Ctrl+D)
    ParamSet params; ///< gradekeys::*
    GradeCurves curves;
    GradeWarp warp; ///< Color Warper pins (after the curves, before the LUT)
    GradeQualifier qualifier;
    QVector<GradeWindow> windows;
    GradeTrack track; ///< tracker data: the windows follow the subject
    GradeMagicMask magic; ///< Magic Mask: the matte of a followed subject limits the node
    GradeDepthRange depth; ///< Depth Range: the distances the node is limited to
    /// Video effects (Effects Library entries, OpenFX plugins) applied to the node's picture after
    /// its corrections, in order; the node's windows, qualifier and key limit them like the
    /// corrections (Color page Effects palette). EffectInstance::id is unique within the node.
    QVector<EffectInstance> effects;
    /// .cube LUT applied last in the node (empty = none); absolute path.
    QString lutPath;
    LutInterpolation lutInterpolation = LutInterpolation::Tetrahedral;
    /// Input node ids, 0 = the grade's input picture. Corrector: exactly one; mixers: one or
    /// more (at most kMaxMixerInputs are used), in mixing order.
    QVector<quint64> inputs {0};
    /// Output port of the node named by input k that is read (parallel to `inputs`, missing
    /// entries = 0). Only Splitter nodes have more than one port (0 red, 1 green, 2 blue).
    QVector<quint8> ports;
    /// Key input: node whose key output limits this corrector (multiplied with its own key) or
    /// is the key of an Alpha Output; 0 = none.
    quint64 keyInput = 0;
    /// The key input is used inverted (an Outside node: the inverse of the previous node's key).
    bool keyInputInvert = false;
    /// Key Mixer: gain / invert flag of each input (parallel to `inputs`; missing = 1 / false).
    QVector<double> keyGains;
    QVector<bool> keyInverts;
    /// The Compound node this node is a member of (0 = the top level of the grade).
    quint64 compound = 0;
    /// Compound node: the member whose output leaves the compound (0 = the compound's input).
    quint64 innerOutput = 0;
    QPointF pos; ///< position in the node editor (editor units)

    /// Value of parameter @p key at @p localFrame with its documented default.
    [[nodiscard]] double value(const QString& key, int64_t localFrame) const
    {
        return params.value(key, localFrame, gradekeys::defaultValue(key));
    }
    /// True for every node that is not a corrector (the palettes do not apply to it).
    [[nodiscard]] bool isMixer() const { return type != GradeNodeType::Corrector; }
    /// True for nodes whose input list grows and shrinks (Parallel, Layer, Key Mixer).
    [[nodiscard]] bool hasVariableInputs() const
    {
        return type == GradeNodeType::Parallel || type == GradeNodeType::Layer
            || type == GradeNodeType::KeyMixer;
    }
    /// True if the node outputs a key (corrector, Key Mixer, Compound).
    [[nodiscard]] bool hasKeyOutput() const
    {
        return type == GradeNodeType::Corrector || type == GradeNodeType::KeyMixer
            || type == GradeNodeType::Compound;
    }
    /// True if the node outputs a picture (not the Key Mixer and the Alpha Output).
    [[nodiscard]] bool hasPictureOutput() const
    {
        return type != GradeNodeType::KeyMixer && type != GradeNodeType::AlphaOutput;
    }
    /// True if the node reads a picture (not the Key Mixer and the Alpha Output).
    [[nodiscard]] bool hasPictureInput() const { return hasPictureOutput(); }
    /// True if the node has a key input of its own (a corrector or the Alpha Output).
    [[nodiscard]] bool hasKeyInput() const
    {
        return type == GradeNodeType::Corrector || type == GradeNodeType::AlphaOutput;
    }
    /// Number of picture output ports (3 for the Splitter).
    [[nodiscard]] int outputPortCount() const
    {
        return type == GradeNodeType::Splitter ? 3 : (hasPictureOutput() ? 1 : 0);
    }
    /// Output port read by input @p k.
    [[nodiscard]] int portOf(int k) const { return k >= 0 && k < ports.size() ? ports[k] : 0; }
    /// Key Mixer: gain / invert flag of input @p k.
    [[nodiscard]] double keyGain(int k) const
    {
        return k >= 0 && k < keyGains.size() ? keyGains[k] : 1.0;
    }
    [[nodiscard]] bool keyInverted(int k) const
    {
        return k >= 0 && k < keyInverts.size() && keyInverts[k];
    }
    /// True if the node has a key that limits it (enabled qualifier or a renderable window).
    [[nodiscard]] bool hasKey() const;
    /// True if any parameter (node or window) has keyframes.
    [[nodiscard]] bool isAnimated() const;
    /// Shifts every key (node and window parameters) by @p deltaFrames.
    void shiftKeys(int64_t deltaFrames);
    friend bool operator==(const GradeNode&, const GradeNode&) = default;
};

/// Largest number of inputs a mixer uses.
inline constexpr int kMaxMixerInputs = 8;

/// The Color page's Motion Effects palette (Resolve: temporal and spatial Noise Reduction with
/// Better / Faster modes, and Motion Blur). Part of the clip's grade; rendered as effects in front
/// of the clip's own effects (core/GradeMotion.h). The defaults change nothing.
struct MotionEffects
{
    int temporalFrames = 0; ///< neighbours each side: 0 = temporal noise reduction off, 1, 2
    bool temporalBetter = false; ///< Better: neighbours are lined up along the motion; Faster: in place
    double temporalThreshold = 40.0; ///< 0..100: how big a difference still counts as noise
    double spatialThreshold = 0.0; ///< 0..100: spatial noise reduction strength, 0 = off
    double spatialRadius = 2.0; ///< 1..4 px
    bool spatialBetter = false; ///< Better: two passes
    double blurShutter = 0.0; ///< Motion Blur shutter angle in degrees (0 = off, 360 = a full frame)

    [[nodiscard]] bool isDefault() const { return *this == MotionEffects {}; }
    friend bool operator==(const MotionEffects&, const MotionEffects&) = default;
};

/// A grade (of a clip or of a timeline). Empty (no nodes) = ungraded: renders exactly as
/// before. Graph: every node names its inputs; `output` is the node whose result leaves the
/// grade (0 with nodes present = disconnected, the picture passes ungraded). Nodes the output
/// does not reach are kept but ignored. Frames of keyframes are clip-local for clip grades and
/// timeline frames for the timeline grade. Plain value type.
struct ClipGrade
{
    QVector<GradeNode> nodes;
    quint64 output = 0;
    /// Motion Effects palette settings (clip grades; the timeline grade ignores them).
    MotionEffects motion;

    [[nodiscard]] bool isEmpty() const { return nodes.isEmpty(); }
    /// A fresh node / window id (largest id in use + 1).
    [[nodiscard]] quint64 allocateId() const;
    /// Index of node @p id, or -1.
    [[nodiscard]] int indexOf(quint64 id) const;
    [[nodiscard]] const GradeNode* node(quint64 id) const;
    [[nodiscard]] GradeNode* node(quint64 id);
    /// The window with @p id in any node, or nullptr (@p owner gets its node).
    [[nodiscard]] const GradeWindow* window(quint64 id, const GradeNode** owner = nullptr) const;
    [[nodiscard]] GradeWindow* window(quint64 id, GradeNode** owner = nullptr);
    /// True if any node has keyframes.
    [[nodiscard]] bool isAnimated() const;
    /// Shifts every key by @p deltaFrames (head trim, split; like ParamSet::shiftKeys).
    void shiftKeys(int64_t deltaFrames);
    friend bool operator==(const ClipGrade&, const ClipGrade&) = default;
};

/// Display name of a node: its label, or the corrector's 1-based number among the correctors
/// of the node list ("01"; mixers are not numbered: empty without a label).
[[nodiscard]] QString gradeNodeName(const ClipGrade& grade, int index);

/// Stable string id of a node type in project files ("corrector", "parallel", "layer",
/// "keymixer", "splitter", "combiner", "compound", "alphaoutput").
[[nodiscard]] QString gradeNodeTypeToString(GradeNodeType type);
/// Parses gradeNodeTypeToString(); unknown = Corrector.
[[nodiscard]] GradeNodeType gradeNodeTypeFromString(const QString& text);

namespace gradeops {

/// Indices into grade.nodes of the nodes the output reaches, inputs before their consumers
/// (the evaluation order). Cycles (damaged data) are cut. Empty when output is 0.
[[nodiscard]] std::vector<int> evaluationOrder(const ClipGrade& grade);
/// True if corrector @p node changes nothing at @p localFrame (bypassed, mix 0, or neutral
/// primaries and curves and no LUT). Mixers are never identity.
[[nodiscard]] bool isNodeIdentity(const GradeNode& node, int64_t localFrame);
/// True if rendering @p grade at @p localFrame would change nothing (fast path: the picture
/// is drawn without a grade pass). An empty or disconnected grade is identity.
[[nodiscard]] bool isIdentity(const ClipGrade& grade, int64_t localFrame);

/// A grade with one neutral corrector connected source -> node -> output. Returns its id.
quint64 initialize(ClipGrade& grade);
/// The grade that applies @p map: one AgX corrector, or an empty grade while the tone mapping
/// is off (so the picture stays bit-identical).
[[nodiscard]] ClipGrade toneMapGrade(const ToneMap& map);
/// Adds a serial corrector after node @p after (Alt+S): it takes @p after's output and
/// everything that used @p after now uses the new node. @p after = 0 or unknown: after the
/// output node (or a new graph). Returns the new id.
quint64 addSerialNode(ClipGrade& grade, quint64 after);
/// Adds a serial corrector before node @p before (Shift+S in Resolve): it takes @p before's
/// first input and feeds @p before. Unknown @p before: like addSerialNode(). Returns its id.
quint64 addSerialNodeBefore(ClipGrade& grade, quint64 before);
/// Adds a corrector parallel to @p node (Alt+P): fed from @p node's input and mixed with it in
/// a Parallel mixer (an existing Parallel mixer directly after @p node gets one more input).
/// Returns the new corrector's id.
quint64 addParallelNode(ClipGrade& grade, quint64 node);
/// Like addParallelNode() with a Layer mixer (Alt+L); the new node is the top layer.
quint64 addLayerNode(ClipGrade& grade, quint64 node);
/// Deletes node @p id; its consumers (and the output) take its first input instead. Mixer
/// inputs that end up identical are merged; a mixer left with one input is removed as well.
/// Returns false if there is no such node. Deleting a Compound node deletes its members.
bool removeNode(ClipGrade& grade, quint64 id);
/// Connects the picture output @p fromPort of node @p from (0 = the input picture) to input
/// @p inputIndex of node @p to (0 = the grade output; the index is then ignored). For Parallel
/// and Layer mixers an index equal to the input count appends an input. Refused (false) when
/// it would create a cycle, the target does not exist or takes no picture (Key Mixer, Alpha
/// Output), or @p from has no picture output.
bool connect(ClipGrade& grade, quint64 from, quint64 to, int inputIndex, int fromPort = 0);
/// Removes input @p inputIndex of mixer @p to (keeping at least one), or resets a
/// corrector's input to the source. Returns false if nothing changed.
bool disconnect(ClipGrade& grade, quint64 to, int inputIndex);
/// Connects the key output of node @p from to the key input of node @p to: a corrector's or
/// the Alpha Output's key input (@p inputIndex ignored) or input @p inputIndex of a Key Mixer
/// (an index equal to the input count appends an input). @p invert sets the input's invert flag.
/// Refused when @p from has no key output, on a cycle or a wrong target.
bool connectKey(
    ClipGrade& grade, quint64 from, quint64 to, int inputIndex = 0, bool invert = false);
/// Removes the key link into @p to (a corrector's / Alpha Output's key input, or input
/// @p inputIndex of a Key Mixer, which keeps at least one slot). False if nothing changed.
bool disconnectKey(ClipGrade& grade, quint64 to, int inputIndex = 0);
/// The node a reference to @p id really reads: a Compound node stands for its inner output (its
/// input while bypassed or empty); 0 = the grade's input picture.
[[nodiscard]] quint64 resolve(const ClipGrade& grade, quint64 id);
/// Like evaluationOrder() plus the nodes the (enabled) Alpha Output needs, and the Alpha Output.
[[nodiscard]] std::vector<int> evaluationOrderWithAlpha(const ClipGrade& grade);
/// The enabled Alpha Output node, or nullptr.
[[nodiscard]] const GradeNode* alphaOutput(const ClipGrade& grade);
/// Adds an Outside node after @p node (Alt+O): a corrector like addSerialNode() whose key input
/// is @p node's key output, inverted. Returns its id.
quint64 addOutsideNode(ClipGrade& grade, quint64 node);
/// Adds a Key Mixer next to @p node; when @p node has a key output it feeds the mixer's first
/// input. Returns its id.
quint64 addKeyMixer(ClipGrade& grade, quint64 node);
/// Adds a Splitter after @p node with a Combiner behind it (the three channels wired through
/// Combiner inputs 0, 1, 2): the pair replaces @p node's output as the downstream picture. Returns
/// the Splitter's id.
quint64 addSplitterCombiner(ClipGrade& grade, quint64 node);
/// Adds an Alpha Output with its key input connected to @p node's key output. Only one exists:
/// an existing one is re-connected. Returns its id.
quint64 addAlphaOutput(ClipGrade& grade, quint64 node);
/// Groups the nodes @p ids (all at the same level) into a Compound node. They must form one
/// piece with a single picture source and a single member read from outside (or the grade
/// output). Returns the Compound's id, 0 when refused.
quint64 groupIntoCompound(ClipGrade& grade, const QVector<quint64>& ids);
/// Dissolves Compound node @p id: its members move to its level, whatever read the compound
/// reads the inner output. False if @p id is no Compound node.
bool ungroupCompound(ClipGrade& grade, quint64 id);
/// The members of Compound @p id (direct children), in node list order.
[[nodiscard]] QVector<quint64> compoundMembers(const ClipGrade& grade, quint64 id);
/// True if node @p id is upstream of (or equal to) @p of: following inputs from @p of reaches it.
[[nodiscard]] bool reaches(const ClipGrade& grade, quint64 of, quint64 id);
/// Resets the corrections of node @p id (primaries, curves, qualifier, windows, LUT, mix)
/// keeping its place, label, connections and bypass state. False if there is no such node.
bool resetNode(ClipGrade& grade, quint64 id);
/// Bypasses (false) or enables node @p id. False if there is no such node or no change.
bool setNodeEnabled(ClipGrade& grade, quint64 id, bool enabled);
/// Sets a default editor position for node @p id right of its first input.
void placeNode(ClipGrade& grade, quint64 id);
/// Adds a window of @p shape to corrector @p nodeId with default parameters (a polygon gets a
/// diamond). Returns its id, 0 when the node does not exist, is a mixer or is full.
quint64 addWindow(ClipGrade& grade, quint64 nodeId, GradeWindowShape shape);
/// Removes window @p windowId (from whichever node has it). False if there is none.
bool removeWindow(ClipGrade& grade, quint64 windowId);
/// The node a new serial / parallel / layer node goes after when nothing is selected: the
/// output node, else the last node; 0 for an empty grade.
[[nodiscard]] quint64 defaultSelection(const ClipGrade& grade);

/// Appends the node graph of @p source to @p target (Resolve's Append Node Graph): the source's
/// nodes get fresh ids and are placed after the target's nodes; what read the source's input
/// picture now reads the target's output, and the source's output becomes the output. An empty
/// target simply becomes a copy of the source; an empty source changes nothing. True if the
/// target changed.
bool appendGraph(ClipGrade& target, const ClipGrade& source);

} // namespace gradeops

} // namespace kk
