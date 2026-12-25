// SPDX-License-Identifier: GPL-3.0-or-later
// ColorManagement — see ColorManagement.h.
#include "core/ColorManagement.h"

#include <QCoreApplication>

#include <algorithm>

namespace kk::cm {

namespace {

/// HDR reference white in units of 100 nits (ITU-R BT.2408: 203 cd/m²).
constexpr float kHdrWhite = 2.03f;
/// Log curves hold far more than a screen: any value above the widest output's peak.
constexpr float kLogPeak = 200.f;

bool isHdr(const ColorSpace& s)
{
    return isDisplayReferred(s.transfer);
}

} // namespace

const QVector<ColorSpace>& colorSpaces()
{
#define KK_SPACE(id, label, gamut, tf, peak, timeline) \
    {id, QT_TRANSLATE_NOOP("kk::ColorManagement", label), Gamut::gamut, Transfer::tf, peak, timeline}
    static const QVector<ColorSpace> spaces {
        KK_SPACE("rec709", "Rec.709 Gamma 2.4", Rec709, Gamma24, 1.f, true),
        KK_SPACE("rec709-22", "Rec.709 Gamma 2.2", Rec709, Gamma22, 1.f, true),
        KK_SPACE("srgb", "sRGB", Rec709, Srgb, 1.f, true),
        KK_SPACE("rec2020", "Rec.2020 Gamma 2.4", Rec2020, Gamma24, 1.f, true),
        KK_SPACE("p3d65", "P3-D65 Gamma 2.4", P3D65, Gamma24, 1.f, true),
        KK_SPACE("pq", "Rec.2100 PQ", Rec2020, Pq, 100.f, true),
        KK_SPACE("hlg", "Rec.2100 HLG", Rec2020, Hlg, 10.f, true),
        KK_SPACE("slog3", "Sony S-Gamut3.Cine / S-Log3", SGamut3Cine, SLog3, kLogPeak, false),
        KK_SPACE("canonlog3", "Canon Cinema Gamut / Canon Log 3", CinemaGamut, CanonLog3, kLogPeak, false),
        KK_SPACE("vlog", "Panasonic V-Gamut / V-Log", VGamut, VLog, kLogPeak, false),
        KK_SPACE("logc3", "ARRI Wide Gamut 3 / LogC3", AlexaWide, LogC3, kLogPeak, false),
        KK_SPACE("logc4", "ARRI Wide Gamut 4 / LogC4", AlexaWide4, LogC4, kLogPeak, false),
        KK_SPACE("flog2", "Fujifilm F-Gamut / F-Log2", Rec2020, FLog2, kLogPeak, false),
        KK_SPACE("log3g10", "REDWideGamutRGB / Log3G10", RedWide, Log3G10, kLogPeak, false),
        KK_SPACE("applelog", "Apple Log (Rec.2020)", Rec2020, AppleLog, kLogPeak, false),
    };
#undef KK_SPACE
    return spaces;
}

const ColorSpace* colorSpace(const QString& id)
{
    for (const ColorSpace& s : colorSpaces()) {
        if (id == QLatin1String(s.id))
            return &s;
    }
    return nullptr;
}

QString colorSpaceName(const ColorSpace& space)
{
    return QCoreApplication::translate("kk::ColorManagement", space.label);
}

QString automaticSpace(SourceTag tag)
{
    switch (tag) {
    case SourceTag::Pq:
        return QStringLiteral("pq");
    case SourceTag::Hlg:
        return QStringLiteral("hlg");
    case SourceTag::WideGamut:
        return QStringLiteral("rec2020");
    case SourceTag::CameraRaw:
        return QStringLiteral("srgb");
    case SourceTag::Sdr:
        break;
    }
    return QStringLiteral("rec709");
}

CstParams spaceConversion(const ColorSpace& from, const ColorSpace& to, bool toneMapping)
{
    // Tone mapping is the "DaVinci" shoulder of spec 205.4: nothing changes below half the
    // output's peak (grey and skin stay), above it light rolls off toward the peak.
    CstParams p = makeCst(from.gamut, from.transfer, to.gamut, to.transfer,
        toneMapping && from.peak > to.peak ? ToneMap::Davinci : ToneMap::None,
        GamutMap::Saturation, true, true, true, double(from.peak) * 100.0, double(to.peak) * 100.0);
    // Light units differ: 1.0 is the white of an SDR or log space, but 100 nits in PQ and HLG.
    const float gain = (isHdr(to) ? kHdrWhite : 1.f) / (isHdr(from) ? kHdrWhite : 1.f);
    for (float& v : p.m)
        v *= gain;
    return p;
}

std::optional<CstParams> inputTransform(
    const ColorManagement& management, const QString& clipSpace, SourceTag tag)
{
    if (!management.managed)
        return std::nullopt;
    const ColorSpace* from = colorSpace(clipSpace);
    if (!from)
        from = colorSpace(automaticSpace(tag));
    const ColorSpace* to = colorSpace(management.timeline);
    if (!to)
        to = colorSpace(QStringLiteral("rec709"));
    if (from == to)
        return std::nullopt;
    return spaceConversion(*from, *to, management.toneMapping);
}

std::optional<CstParams> outputTransform(const ColorManagement& management)
{
    if (!management.managed)
        return std::nullopt;
    const ColorSpace* from = colorSpace(management.timeline);
    const ColorSpace* to = colorSpace(management.output);
    if (!from)
        from = colorSpace(QStringLiteral("rec709"));
    if (!to)
        to = colorSpace(QStringLiteral("rec709"));
    if (from == to)
        return std::nullopt;
    return spaceConversion(*from, *to, management.toneMapping);
}

} // namespace kk::cm
