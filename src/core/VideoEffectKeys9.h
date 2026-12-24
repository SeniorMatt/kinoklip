// SPDX-License-Identifier: GPL-3.0-or-later
// VideoEffectKeys9 — ids, parameter keys and Choice values of the colour management effects
// (docs/behavior-spec.md section 205): Color Space Transform, ACES Transform, Gamut Mapping,
// Chromatic Adaptation, Color Compressor, DCTL and the DCTL transition. Included at the end of
// VideoEffectKeys.h. The gamut / gamma / white point ids are the ones of core/ColorSpaces.h.
#pragma once

#include <QString>

namespace kk {

namespace fxid {
inline constexpr char ColorSpaceTransform[] = "color_space_transform";
inline constexpr char AcesTransform[] = "aces_transform";
inline constexpr char GamutMapping[] = "gamut_mapping";
inline constexpr char ChromaticAdaptation[] = "chromatic_adaptation";
inline constexpr char ColorCompressor[] = "color_compressor";
inline constexpr char Dctl[] = "dctl";
inline constexpr char DctlTransition[] = "dctl_transition";
inline constexpr char Shadertoy[] = "shadertoy";
} // namespace fxid

namespace fxkeys {
inline const QString CmInGamut = QStringLiteral("cmInGamut");
inline const QString CmInGamma = QStringLiteral("cmInGamma");
inline const QString CmOutGamut = QStringLiteral("cmOutGamut");
inline const QString CmOutGamma = QStringLiteral("cmOutGamma");
inline const QString CmTone = QStringLiteral("cmTone");
inline const QString CmGamutMap = QStringLiteral("cmGamutMap");
inline const QString CmFwdOotf = QStringLiteral("cmFwdOotf");
inline const QString CmInvOotf = QStringLiteral("cmInvOotf");
inline const QString CmAdapt = QStringLiteral("cmAdapt");
inline const QString CmMaxIn = QStringLiteral("cmMaxIn");
inline const QString CmMaxOut = QStringLiteral("cmMaxOut");
inline const QString AcesVersion = QStringLiteral("acesVersion");
inline const QString AcesInput = QStringLiteral("acesInput");
inline const QString AcesOutput = QStringLiteral("acesOutput");
inline const QString AcesInvert = QStringLiteral("acesInvert");
inline const QString CmTarget = QStringLiteral("cmTarget");
inline const QString CmGmMode = QStringLiteral("cmGmMode");
inline const QString CmThreshold = QStringLiteral("cmThreshold");
inline const QString CmLimit = QStringLiteral("cmLimit");
inline const QString CmPower = QStringLiteral("cmPower");
inline const QString CmMethod = QStringLiteral("cmMethod");
inline const QString CmSrcWhite = QStringLiteral("cmSrcWhite");
inline const QString CmDstWhite = QStringLiteral("cmDstWhite");
inline const QString CmSrcX = QStringLiteral("cmSrcX");
inline const QString CmSrcY = QStringLiteral("cmSrcY");
inline const QString CmDstX = QStringLiteral("cmDstX");
inline const QString CmDstY = QStringLiteral("cmDstY");
inline const QString CmHiThreshold = QStringLiteral("cmHiThreshold");
inline const QString CmHiLimit = QStringLiteral("cmHiLimit");
inline const QString CmSatThreshold = QStringLiteral("cmSatThreshold");
inline const QString CmSatLimit = QStringLiteral("cmSatLimit");
inline const QString DctlFile = QStringLiteral("dctlFile");
/// "dctlP1" ... "dctlP8": the sliders, check boxes and combo boxes of the file (offsets from
/// its defaults); "dctlC1", "dctlC2": its colour pickers.
/// The Shadertoy effect (spec 242): the pasted shader, the pointer, the time and iChannel1-3.
inline const QString ShadertoyCode = QStringLiteral("shadertoyCode");
inline const QString ShadertoyMouseX = QStringLiteral("shadertoyMouseX");
inline const QString ShadertoyMouseY = QStringLiteral("shadertoyMouseY");
inline const QString ShadertoyMouseDown = QStringLiteral("shadertoyMouseDown");
/// Where and on which frame of the clip the button last went down (set by dragging in the
/// viewer, not listed in the Inspector): iMouse.zw.
inline const QString ShadertoyClickX = QStringLiteral("shadertoyClickX");
inline const QString ShadertoyClickY = QStringLiteral("shadertoyClickY");
inline const QString ShadertoyClickFrame = QStringLiteral("shadertoyClickFrame");
inline const QString ShadertoySpeed = QStringLiteral("shadertoySpeed");
inline const QString ShadertoyTimeOffset = QStringLiteral("shadertoyTimeOffset");
inline QString shadertoyChannel(int i) ///< 1 to 3
{
    return QStringLiteral("shadertoyChannel%1").arg(i);
}
/// Shadertoy tabs (spec 254): Common code and Buffer A to D (pass 0 to 3).
inline const QString ShadertoyAlpha = QStringLiteral("shadertoyAlpha");
inline const QString ShadertoyCommon = QStringLiteral("shadertoyCommon");
inline QString shadertoyBuffer(int pass) ///< 0 to 3 = Buffer A to D
{
    return QStringLiteral("shadertoyBuffer%1").arg(QChar(u'A' + pass));
}
/// What iChannel@p channel (0 to 3) of a pass reads: pass 0 to 3 = Buffer A to D, 4 = Image.
inline QString shadertoyBinding(int pass, int channel)
{
    return QStringLiteral("shadertoyBind%1%2").arg(pass == 4 ? QChar(u'I') : QChar(u'A' + pass)).arg(channel);
}
inline QString dctlParam(int i)
{
    return QStringLiteral("dctlP%1").arg(i);
}
inline QString dctlColor(int i)
{
    return QStringLiteral("dctlC%1").arg(i);
}
// Stroke: colour mode, gradient and edge noise (issue 47)
inline const QString StrokeColorMode = QStringLiteral("strokeColorMode");
inline const QString StrokeGradientDirection = QStringLiteral("strokeGradientDirection");
inline const QString StrokeGradientAngle = QStringLiteral("strokeGradientAngle");
inline const QString StrokeGradientOffset = QStringLiteral("strokeGradientOffset");
inline const QString StrokeStops = QStringLiteral("strokeStops");
inline const QString StrokeColor2 = QStringLiteral("strokeColor2");
inline const QString StrokeColor3 = QStringLiteral("strokeColor3");
inline const QString StrokeColor4 = QStringLiteral("strokeColor4");
inline const QString StrokeNoiseAmount = QStringLiteral("strokeNoiseAmount");
inline const QString StrokeNoiseSize = QStringLiteral("strokeNoiseSize");
inline const QString StrokeNoiseSpeed = QStringLiteral("strokeNoiseSpeed");
inline const QString StrokeNoiseDetail = QStringLiteral("strokeNoiseDetail");
inline const QString StrokeNoiseSeed = QStringLiteral("strokeNoiseSeed");
} // namespace fxkeys

namespace fxchoice {
// Stroke colour mode and gradient direction
inline const QString StrokeSolid = QStringLiteral("solid");
inline const QString StrokeGradient = QStringLiteral("gradient");
inline const QString StrokeAcross = QStringLiteral("across");
inline const QString StrokeAlong = QStringLiteral("along");
inline const QString StrokeLinear = QStringLiteral("linear");
// Tone mapping
inline const QString ToneNone = QStringLiteral("none");
inline const QString ToneSimple = QStringLiteral("simple");
inline const QString ToneLuminance = QStringLiteral("luminance");
inline const QString ToneDavinci = QStringLiteral("davinci");
// Gamut mapping
inline const QString GmNone = QStringLiteral("none");
inline const QString GmSaturation = QStringLiteral("saturation");
inline const QString GmCompression = QStringLiteral("compression");
// Adaptation method
inline const QString CatBradford = QStringLiteral("bradford");
inline const QString CatCat02 = QStringLiteral("cat02");
inline const QString CatVonKries = QStringLiteral("vonkries");
} // namespace fxchoice

} // namespace kk
