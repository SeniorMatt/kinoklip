// SPDX-License-Identifier: GPL-3.0-or-later
// GradeMath — the colour maths of the Color page as plain CPU functions: primaries (offset,
// temperature / tint, lift / gamma / gain with lum mix, contrast / pivot, hue / saturation),
// curve splines baked into tables, HSL conversion, the qualifier key and the power window
// matte. The GLSL of render/GlGrade.cpp mirrors these functions line by line and
// render/CpuGrade.cpp runs them per pixel; test_graderender compares both.
#pragma once

#include "core/Grade.h"

#include <array>
#include <cstdint>
#include <vector>

namespace kk::grademath {

/// Rec. 709 luma weights (the pictures are display-referred Rec. 709 / sRGB-like RGB).
inline constexpr float kLumaR = 0.2126f;
inline constexpr float kLumaG = 0.7152f;
inline constexpr float kLumaB = 0.0722f;
/// Gamma wheel range: exponent = 2^(-kGammaRange * gamma), so gamma +0.5 halves the exponent.
inline constexpr float kGammaRange = 2.0f;
/// Temperature / tint strength: +1 multiplies red (temperature) / divides green (tint) by
/// 1 + this and the opposite channel by 1 - this.
inline constexpr float kTemperatureRange = 0.25f;
inline constexpr float kTintRange = 0.25f;
/// Samples per baked curve table (inclusive end points; linear interpolation between them).
inline constexpr int kCurveTableSize = 256;
/// Smallest qualifier softness (an edge of zero width would be undefined for smoothstep).
inline constexpr float kMinSoftness = 1e-4f;

/// Rec. 709 luma of straight RGB @p c.
[[nodiscard]] inline float luma(const float c[3])
{
    return kLumaR * c[0] + kLumaG * c[1] + kLumaB * c[2];
}

/// Primaries of a node evaluated at one frame (channel index 0 R, 1 G, 2 B, 3 master).
struct PrimaryValues
{
    float lift[4] = {0, 0, 0, 0};
    float gamma[4] = {0, 0, 0, 0};
    float gain[4] = {1, 1, 1, 1};
    float offset[4] = {0, 0, 0, 0};
    float contrast = 1.0f;
    float pivot = 0.435f;
    float saturation = 1.0f;
    float hueDegrees = 0.0f;
    float temperature = 0.0f;
    float tint = 0.0f;
    float lumMix = 1.0f;
    /// Log palette: additive Shadow / Midtone / Highlight zone wheels and an Offset wheel
    /// (channels as above, 0 = neutral) and the two zone boundaries (luma, 0..1).
    float logShadow[4] = {0, 0, 0, 0};
    float logMid[4] = {0, 0, 0, 0};
    float logHigh[4] = {0, 0, 0, 0};
    float logOffset[4] = {0, 0, 0, 0};
    float logLowRange = 0.33f;
    float logHighRange = 0.55f;
    /// Color Boost, Shad and Hi as fractions (the node's -100..100 divided by 100).
    float colorBoost = 0.0f;
    float shadows = 0.0f;
    float highlights = 0.0f;
    /// Hue rotation about the grey axis as a row-major 3x3 matrix (from hueDegrees; identity
    /// for 0). The GPU receives exactly these floats.
    float hueMatrix[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};

    /// The values of @p node at frame @p localFrame (hueMatrix filled in).
    [[nodiscard]] static PrimaryValues at(const GradeNode& node, int64_t localFrame);
    /// True if applyPrimaries() changes nothing.
    [[nodiscard]] bool isIdentity() const;
    /// True if any Log palette wheel is off its neutral value (the zone weights are needed).
    [[nodiscard]] bool logActive() const;
};

/// Half width of the ramp between two Log palette zones (luma units).
inline constexpr float kLogRamp = 0.2f;
/// Strength of Shad / Hi at +-100: the fraction of the way to white (+) or black (-) at full
/// weight.
inline constexpr float kShadHiStrength = 0.5f;
/// Weights of the Log palette zones at luma @p y: the shadow weight falls from 1 to 0 around
/// @p low, the highlight weight rises around @p high, the midtone weight is what is left (never
/// negative). @p w receives shadow, midtone, highlight.
void logZoneWeights(float y, float low, float high, float w[3]);

/// Applies the primaries to straight (un-premultiplied) RGB @p rgb in place. Order: offset
/// (with the Log palette's Offset wheel), temperature / tint, the Log zone wheels (weighted by
/// luma), per-channel lift / gamma / gain, master lift / gamma / gain (mixed between
/// per-channel and luma-only by lumMix), contrast around the pivot, Shad / Hi (luma weighted
/// shadow and highlight lift), hue rotation about the grey axis, saturation around Rec. 709
/// luma, Color Boost (saturation scaled by 1 - the colour's own saturation). No clamping.
void applyPrimaries(const PrimaryValues& p, float rgb[3]);

/// Transfer functions of the Color Match palette (stored as numbers in grades: keep the order).
/// SRgb: IEC 61966-2-1; Gamma24: BT.1886 display; Rec709: the BT.709 camera curve.
enum class ChartGamma { None, SRgb, Gamma24, Gamma22, Gamma26, Linear, Rec709 };
/// Encoded value to linear light (odd for negative values, so nothing is clipped).
[[nodiscard]] float chartDecode(ChartGamma gamma, float v);
/// The inverse of chartDecode().
[[nodiscard]] float chartEncode(ChartGamma gamma, float v);

/// RGB Mixer palette of a node at one frame (row-major: out = m * in; row 0 makes the red
/// output). Monochrome replaces the matrix by one grey weighting of R, G and B.
struct MixerValues
{
    float m[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
    bool mono = false;
    float grey[3] = {0.3f, 0.59f, 0.11f};
    bool preserveLum = false;
    /// Color Match: decode, matrix in linear light, encode (source None = plain matrix).
    ChartGamma source = ChartGamma::None;
    ChartGamma target = ChartGamma::None;

    /// The values of @p node at frame @p localFrame.
    [[nodiscard]] static MixerValues at(const GradeNode& node, int64_t localFrame);
    /// True if applyMixer() changes nothing.
    [[nodiscard]] bool isIdentity() const;
};

/// Smallest luminance / weight sum the Preserve Luminance rescale divides by.
inline constexpr float kMixerEpsilon = 1e-5f;

/// Applies the RGB Mixer to straight RGB @p rgb in place. Matrix mode: out = M in. Monochrome
/// (maths of darktable's channelmixer.c process_gray: weighted sum replicated into all three
/// channels, no clamp except a floor at 0): grey = max(w . in, 0). Preserve Luminance (our rule,
/// the exact Resolve rule is not public): matrix mode scales the result by luma(in) / luma(out)
/// when luma(out) > epsilon; Monochrome divides the weights by their sum, so the sliders act as
/// shares of one whole (when the sum is above epsilon).
void applyMixer(const MixerValues& v, float rgb[3]);

/// AgX of a node at one frame. AgX is Troy Sobotka's display transform (the view transform of
/// Blender): the picture is brought to linear light, scaled by the exposure, squeezed through an
/// S-shaped curve over about 16.5 stops (log2 encoding, inset of the primaries), given an
/// optional look and encoded again. The maths follows the minimal AgX port of Benjamin Wrensch
/// (MIT, constants from Sobotka's OCIO config; see attribution.md), which uses a polynomial for
/// the curve; GlGrade.cpp mirrors applyAgx() line by line.
struct AgxValues
{
    bool on = false;
    AgxInput input = AgxInput::Rec709;
    float exposure = 0.0f; ///< stops, applied to the linear picture
    AgxLook look = AgxLook::None;
    AgxOutput output = AgxOutput::Rec709;

    /// The values of @p node at frame @p localFrame (enums rounded and clamped).
    [[nodiscard]] static AgxValues at(const GradeNode& node, int64_t localFrame);
    /// The values of a project's output tone mapping (Rec. 709 in and out, no exposure).
    [[nodiscard]] static AgxValues fromToneMap(const ToneMap& map);
};

/// Linear light of one encoded channel of the AgX input @p input (no gamut change).
[[nodiscard]] float agxLinearize(AgxInput input, float v);

/// Applies AgX to straight RGB @p rgb in place; the result is clamped to 0..1.
void applyAgx(const AgxValues& v, float rgb[3]);

/// Result of autoColor(): per-channel (R, G, B) lift, gamma and gain that stretch each channel
/// to the full range and balance the midtones to a common level.
struct AutoColorResult
{
    float lift[3] = {0, 0, 0};
    float gamma[3] = {0, 0, 0};
    float gain[3] = {1, 1, 1};
    /// False when the picture is too flat or too small to analyse (the values stay neutral).
    bool valid = false;
};
/// Fraction of the pixels cut off at each end of a channel's histogram (a few specks of
/// black or white must not decide the black and white points).
inline constexpr float kAutoColorClip = 0.002f;
/// Largest gamma the balance may set (wheel units).
inline constexpr float kAutoColorMaxGamma = 0.3f;
/// Auto Color / Auto Balance for the Primaries palette: from the straight RGB picture
/// @p rgb (@p pixels triples, 0..1) it finds each channel's black and white points (the
/// kAutoColorClip percentiles) and sets lift and gain so they map to 0 and 1 (the Levels /
/// "stretch contrast" step of GIMP's Auto White Balance and Natron's Grade), then a gamma that
/// brings each channel's median to the mean of the three medians (removing a colour cast
/// from the midtones). The result feeds the Primaries wheels' per-channel values.
[[nodiscard]] AutoColorResult autoColor(const float* rgb, size_t pixels);

/// Zones of the HDR palette in wheel order: Global, Shadow, Light, Highlight, Specular.
inline constexpr int kHdrZones = 5;
/// Tint of a full HDR wheel puck in stops (the wheel's R, G, B delta times this).
inline constexpr float kHdrTintStops = 4.0f;
/// Scale of the Black Offset wheel: linear light added to a channel at delta 1 (it fades out
/// towards white: the offset is multiplied by 1 - the channel).
inline constexpr float kHdrBlackScale = 0.05f;
/// Mid grey (linear), the zero of the HDR zone scale in stops.
inline constexpr float kHdrMidGrey = 0.18f;
/// Gamma that turns the picture's encoded values into linear light for the HDR palette.
inline constexpr float kHdrGamma = 2.4f;

/// The HDR palette of a node at one frame. The picture is brought to linear light (gamma 2.4,
/// signed), its luma in stops from mid grey (e = log2(Y / 0.18)) weights five zones that
/// partition the picture: Shadow below the Shadow range, Light between the Shadow and Light
/// ranges, Highlight between the Light and Highlight ranges, Specular above the Highlight
/// range (every edge a smoothstep of the zone's Falloff width in stops, the edges kept in
/// order). Each zone scales the colour by 2^(exposure + tint) per channel and its saturation
/// (about linear luma); Global applies everywhere. Black Offset adds linear light that fades
/// out towards white. GlGrade.cpp mirrors applyHdr() line by line.
struct HdrValues
{
    float stops[kHdrZones][3] = {}; ///< per zone and channel: exposure + wheel tint, in stops
    float sat[kHdrZones] = {1, 1, 1, 1, 1};
    float edge[3] = {-1.5f, 1.0f, 3.0f}; ///< Shadow / Light, Light / Highlight, Highlight / Specular
    float falloff[3] = {1.5f, 1.5f, 1.5f};
    float black[3] = {0, 0, 0}; ///< linear light added at black

    /// The values of @p node at frame @p localFrame.
    [[nodiscard]] static HdrValues at(const GradeNode& node, int64_t localFrame);
    /// True if applyHdr() changes nothing.
    [[nodiscard]] bool isIdentity() const;
};

/// Applies the HDR palette to straight RGB @p rgb in place (not clamped).
void applyHdr(const HdrValues& v, float rgb[3]);

/// The Color Warper of a node baked for evaluation: the displacements of both meshes in one
/// table of kWarpTexWidth x kWarpTexHeight (x, y) pairs, the Hue - Sat mesh in rows 0..7 (x =
/// column, y = row) and the Chroma - Luma mesh in rows 8..15, with the grey axis already held
/// at 0. The GPU uploads the same table as an RG32F texture and interpolates the same way.
inline constexpr int kWarpTexWidth = kWarpMaxCols;
inline constexpr int kWarpTexHeight = 2 * kWarpMaxRows;
/// Chroma (length of the Cb / Cr vector) of a fully saturated colour, in the warper's
/// saturation scale: saturation = chroma / this.
inline constexpr float kWarpChromaMax = 0.5f;
/// Cb / Cr scale factors of Rec. 709 (B - Y = 1.8556 Cb, R - Y = 1.5748 Cr).
inline constexpr float kWarpCbScale = 1.8556f;
inline constexpr float kWarpCrScale = 1.5748f;

struct WarpTables
{
    std::vector<float> texels; ///< kWarpTexWidth * kWarpTexHeight * 2 floats
    int hsCols = 12, hsRows = 5, clCols = 5, clRows = 5;
    bool hs = false; ///< the Hue - Sat mesh moves colours
    bool cl = false; ///< the Chroma - Luma mesh moves colours

    /// Bakes @p warp.
    [[nodiscard]] static WarpTables bake(const GradeWarp& warp);
    [[nodiscard]] bool isIdentity() const { return !hs && !cl; }
    /// Displacement of the Hue - Sat mesh at hue @p hue (turns, wraps) and saturation @p sat
    /// (clamped to 0..1): smoothstep-weighted bilinear between the four nearest vertices.
    void sampleHueSat(float hue, float sat, float out[2]) const;
    /// Displacement of the Chroma - Luma mesh at saturation @p sat and luma @p luma (both
    /// clamped to 0..1).
    void sampleChromaLuma(float sat, float lum, float out[2]) const;
};

/// Applies the warper to straight RGB @p rgb in place (not clamped): in Y / Cb / Cr the Hue -
/// Sat mesh turns the hue and changes the saturation (luma kept), then the Chroma - Luma mesh
/// changes the saturation and the luma (hue kept). Greys stay grey.
void applyWarp(const WarpTables& t, float rgb[3]);

/// @p warp at resolution level @p resolution: every new vertex takes the displacement the old
/// mesh has at its position, so the colours move as before (only coarser or finer).
[[nodiscard]] GradeWarp resampleWarp(const GradeWarp& warp, int resolution);

/// One lift / gamma / gain transfer: pow(max(gain * (x + lift * (1 - x)), 0), 2^(-2 gamma)).
[[nodiscard]] float liftGammaGain(float x, float lift, float gamma, float gain);

/// The curve of @p points (kind @p curve) at @p x: monotone cubic (Fritsch-Carlson, no
/// overshoot) through the points. Channel and lum / sat curves get neutral end points at
/// x = 0 and 1 when the points do not reach them; hue curves are periodic (x wraps). An empty
/// list returns the neutral value.
[[nodiscard]] double evaluateCurve(const CurvePoints& points, GradeCurve curve, double x);

/// Inserts a point at (@p x, @p y) into @p points (kept sorted; a point at the same x is
/// replaced). An empty hue / lum / sat curve also gets two neutral neighbours (1/12 away), so
/// dragging the new point bends the curve locally. Returns its index.
int addCurvePoint(CurvePoints& points, GradeCurve curve, double x, double y);

/// Baked curve tables of a node: sample i is the curve at x = i / (kCurveTableSize - 1).
/// Y/R/G/B tables hold the output value, hue-vs-hue the hue shift in turns (y - 0.5), the
/// saturation and luminance curves a factor (2 y).
struct CurveTables
{
    std::array<std::array<float, kCurveTableSize>, kGradeCurveCount> table {};
    std::array<bool, kGradeCurveCount> identity {};
    /// True if every curve is identity (the curve stage is skipped).
    bool allIdentity = true;

    /// Bakes @p curves.
    [[nodiscard]] static CurveTables bake(const GradeCurves& curves);
    /// Bit i set when curve i is not identity (the GPU's uCurveMask).
    [[nodiscard]] int mask() const;
    /// Table @p c at @p x (0..1, clamped), linearly interpolated between samples (the GPU
    /// fetches the two samples and interpolates the same way).
    [[nodiscard]] float sample(GradeCurve c, float x) const;
};

/// Soft Clip of the custom curves at one frame: the picture is limited to low .. high; the
/// limits are rounded over a knee of half-width soft / 2 (a quadratic ease from slope 1 to 0, so
/// the result is continuous and smooth; soft 0 is a hard clip).
struct SoftClipValues
{
    float low = 0.0f;
    float lowSoft = 0.0f;
    float high = 1.0f;
    float highSoft = 0.0f;
    [[nodiscard]] static SoftClipValues at(const GradeNode& node, int64_t localFrame);
    /// True if applySoftClip() changes nothing.
    [[nodiscard]] bool isIdentity() const;
};
/// Soft clips one channel value.
[[nodiscard]] float softClip(const SoftClipValues& v, float x);
/// Soft clips the three channels of @p rgb in place.
void applySoftClip(const SoftClipValues& v, float rgb[3]);

/// Distance of the two neighbour points a picked hue / luma / saturation gets on its curve.
inline constexpr double kCurvePickSpread = 1.0 / 12.0;
/// The Curves palette's eyedropper: adds the picked colour @p rgb (straight, 0..1) to
/// @p points of curve @p curve. Y: a point at the colour's luma, R / G / B: at that channel's
/// value, both on the diagonal (no change yet); hue, luma and saturation curves: the colour's
/// hue, luma (lum vs sat) or HSL saturation (sat vs sat / lum) and a neutral point either side
/// (hue wraps), so only that range moves when the middle one is dragged. A point already near
/// one of them is kept.
void addCurvePickPoints(CurvePoints& points, GradeCurve curve, const float rgb[3]);

/// Applies the curves to RGB @p rgb in place: values clamped to 0..1, the Y curve on every
/// channel, the R / G / B curves, then the HSL curves (hue vs hue / sat / lum, lum vs sat, sat
/// vs sat; hue, saturation and luma taken from the colour entering this stage).
void applyCurves(const CurveTables& tables, float rgb[3]);

/// RGB (0..1) to HSL: hue in turns [0, 1), saturation and lightness 0..1.
void rgbToHsl(const float rgb[3], float hsl[3]);
/// HSL to RGB, inverse of rgbToHsl().
void hslToRgb(const float hsl[3], float rgb[3]);

/// GLSL-style smoothstep (edge0 < edge1 required).
[[nodiscard]] float smoothStep(float edge0, float edge1, float x);

/// Qualifier key (0..1) of straight RGB @p rgb (clamped to 0..1 first). 1 when the qualifier
/// is disabled; invert applies.
[[nodiscard]] float qualifierKey(const GradeQualifier& q, const float rgb[3]);

/// A window evaluated at one frame in picture pixels (the pixel grid the grade is rendered
/// on): everything the per-pixel coverage needs.
struct WindowValues
{
    int shape = 0; ///< GradeWindowShape
    bool invert = false;
    float opacity = 1.0f;
    float cx = 0, cy = 0; ///< centre, pixels
    float cosR = 1, sinR = 0; ///< rotation (clockwise in y-down pixels)
    float halfW = 0, halfH = 0; ///< half size, pixels
    float softIn = 0.5f, softOut = 0.5f; ///< pixels, at least half a pixel each
    std::vector<float> points; ///< Polygon: x, y pairs in window-local pixels (unrotated)
};

/// Where the graded picture lies in the pixel grid: picture pixel (x, y) (centre at +0.5)
/// maps to picture fractions u = (x + 0.5 - originX) / width, v = (y + 0.5 - originY) / height.
struct PictureGeometry
{
    double originX = 0, originY = 0; ///< top-left corner of the picture, pixels
    double width = 1, height = 1; ///< size of the picture, pixels
};

/// Position, size and angle of a window (picture fractions, y down; degrees clockwise).
struct WindowGeometry
{
    double cx = 0.5, cy = 0.5;
    double width = 0.5, height = 0.5;
    double rotation = 0.0;
};

/// The geometry of window @p w of @p node at @p localFrame as the picture shows it: the
/// window's own values moved, scaled and turned by the node's tracker data (GradeTrack) about
/// the track's pivot. @p aspect is picture width / height. Without tracker data: the window's
/// values.
[[nodiscard]] WindowGeometry trackedWindowGeometry(
    const GradeNode& node, const GradeWindow& w, int64_t localFrame, double aspect);
/// The inverse: the values a window must store so that it shows as @p shown at @p localFrame
/// (what a drag in the viewer sets while a track is present).
[[nodiscard]] WindowGeometry untrackedWindowGeometry(
    const GradeTrack& track, const WindowGeometry& shown, int64_t localFrame, double aspect);
/// A copy of @p w whose geometry keys are the constants of trackedWindowGeometry() (what the
/// viewer overlay draws). @p w itself when the node has no tracker data.
[[nodiscard]] GradeWindow trackedWindow(
    const GradeNode& node, const GradeWindow& w, int64_t localFrame, double aspect);

/// The renderable windows of @p node at @p localFrame (at most kMaxGradeWindows, polygons at
/// most kMaxWindowPoints points) in the pixels of @p geometry.
[[nodiscard]] std::vector<WindowValues> evaluateWindows(
    const GradeNode& node, int64_t localFrame, const PictureGeometry& geometry);

/// Coverage (0..1, before invert and opacity) of window @p w at pixel centre (@p px, @p py):
/// a signed distance (exact for the rectangle and polygon, first-order for the ellipse, the
/// distance to the line for the gradient) mapped through 1 - smoothstep(-softIn, softOut, d).
[[nodiscard]] float windowCoverage(const WindowValues& w, float px, float py);

/// Union matte of @p windows at pixel centre (@p px, @p py): 1 without windows.
[[nodiscard]] float windowsMatte(const std::vector<WindowValues>& windows, float px, float py);

// ---- Blur palette (Blur / Sharpen / Mist) ----

/// Blur radius at full strength (radius 1) as a fraction of the picture height, so the look is
/// the same at every resolution (about 32 px on a 1080 line picture).
inline constexpr float kBlurMaxSigma = 0.03f;
/// The fixed radius of the unsharp mask, fraction of the picture height.
inline constexpr float kSharpSigma = 0.003f;
/// Unsharp strength at radius 0 (Blur mode) or 1 (Sharpen mode, level 0.5).
inline constexpr float kSharpGain = 2.0f;
/// Widths of a Gaussian below this (pixels) are not blurred.
inline constexpr float kMinBlurSigma = 0.05f;
/// Most taps on each side of the centre.
inline constexpr int kMaxBlurTaps = 256;
/// Coring: details below coringSoftness * this (0..1 of full scale) are not sharpened.
inline constexpr float kCoringRange = 0.1f;

/// One step of the Blur palette on a node's picture: per colour channel a Gaussian of
/// sigmaH x sigmaV pixels (0 = none) of the node's picture, put back as
///   out = c + (b - c) mix + (c - b) sharp coring(|c - b|)
/// (b = the blurred channel; mix 1, sharp 0 = a blur; mix 0, sharp > 0 = an unsharp mask).
struct BlurStage
{
    float sigmaH[3] = {0, 0, 0};
    float sigmaV[3] = {0, 0, 0};
    float mix[3] = {0, 0, 0};
    float sharp[3] = {0, 0, 0};
    float coring = 0.0f; ///< 0..1 (Coring Softness)
    /// Weights the stage by the pixel's midtone-ness, 4 y (1 - y) of its luma (Midtone Detail).
    bool midWeight = false;

    /// True if the stage changes the picture.
    [[nodiscard]] bool active() const;
    /// True if the three channels use the same sigmas (one blur serves all of them).
    [[nodiscard]] bool uniformSigma() const;
};

/// Midtone Detail: the blur radius of the stage (fraction of the picture height) and its
/// strength at +-100 (unsharp gain; a negative value blends towards the blur by up to 1).
inline constexpr float kMidDetailSigma = 0.008f;
inline constexpr float kMidDetailGain = 2.0f;
/// The midtone weight 4 y (1 - y) of luma @p y (clamped to 0..1).
[[nodiscard]] float midtoneWeight(float y);

/// The Blur palette of a node at one frame: the Blur, Sharpen and Mist stages in that order,
/// then Midtone Detail.
/// Radius 0.5 is neutral in Blur and Sharpen mode; above it Blur blurs and Sharpen sharpens,
/// below it Blur sharpens and Sharpen blurs; Mist (a soft glow mixed over the picture) starts
/// at radius 0. H/V Ratio 0.5 blurs both ways, 0 only horizontally, 1 only vertically.
/// Scaling 0.5 = the nominal size (0 none, 1 twice).
struct BlurValues
{
    /// Blur, Sharpen, Mist, then Midtone Detail (a wide unsharp mask or blur weighted to the
    /// midtones, from the Primaries palette's MD field).
    std::array<BlurStage, 4> stages;

    /// True if any stage changes the picture.
    [[nodiscard]] bool active() const;
    /// The values of @p node at @p localFrame for a picture @p pictureHeight pixels high.
    [[nodiscard]] static BlurValues at(
        const GradeNode& node, int64_t localFrame, double pictureHeight);
};

/// Taps on each side of the centre of a Gaussian of @p sigma pixels (0 = none).
[[nodiscard]] int blurTapRadius(float sigma);
/// Normalised weights (2 radius + 1 of them) of a Gaussian of @p sigma pixels.
[[nodiscard]] std::vector<float> blurKernel(float sigma);
/// Coring factor of detail @p detail (0..1): smoothstep(0, coring * kCoringRange, |detail|), 1
/// when coring is 0.
[[nodiscard]] float coringFactor(float detail, float coring);
/// One channel of a stage: colour @p c with blurred colour @p b, the correction scaled by
/// @p weight (1, or the midtone weight of a Midtone Detail stage).
[[nodiscard]] float blurCombine(
    float c, float b, float mix, float sharp, float coring, float weight = 1.0f);

/// Layer mixer step: lays node output @p o (fed from @p in, key @p alpha) over @p result:
/// result = (1 - alpha) result + alpha in + (o - in), per channel, in place. Equals
/// mix(result, graded, alpha) when o = mix(in, graded, alpha), with no division by alpha.
void layerOver(float result[3], const float in[3], const float o[3], float alpha);

/// Matte Finesse sizes (fractions of the picture height at value 1, so the look is the same
/// at every resolution): Clean Black / White and Shrink / Grow reach about 16 px on a 1080
/// line picture, Blur Radius a Gaussian sigma of about 22 px; Denoise is a median of up to
/// 7 x 7 pixels.
inline constexpr float kMatteMaxRadius = 0.015f;
inline constexpr float kMatteMaxSigma = 0.02f;
inline constexpr int kMatteMaxDenoise = 3;
inline constexpr int kMatteMaxTaps = 48;

/// The Matte Finesse values of a qualifier in pixels of one picture grid.
struct MatteFinesse
{
    int cleanBlack = 0; ///< opening radius
    int cleanWhite = 0; ///< closing radius
    int shrinkGrow = 0; ///< < 0 erodes, > 0 dilates by that many pixels
    int denoise = 0; ///< median radius
    float blurSigma = 0.0f;
    float ratio = 0.0f; ///< In / Out Ratio, -1..1
    [[nodiscard]] bool active() const;
    [[nodiscard]] static MatteFinesse at(const GradeQualifier& q, double pictureHeight);
};

/// In / Out Ratio: moves the soft edge of a blurred matte value @p blurred (0..1) inside
/// (@p ratio > 0) or outside (< 0) the original edge.
[[nodiscard]] float matteRatio(float blurred, float ratio);
/// Median of the (2 radius + 1)^2 window of the w x h matte @p src into @p dst (edges clamped).
void matteMedian(const std::vector<float>& src, std::vector<float>& dst, int w, int h, int radius);
/// Cleans the w x h matte @p m (0..1) in place, in the order: Clean Black, Clean White,
/// Denoise, Shrink / Grow, Blur Radius with In / Out Ratio. The GPU pass runs the same steps.
void applyMatteFinesse(const MatteFinesse& f, std::vector<float>& m, int w, int h);

} // namespace kk::grademath
