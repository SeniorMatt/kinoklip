// SPDX-License-Identifier: GPL-3.0-or-later
// ColorApply — see ColorApply.h.
#include "media/ColorApply.h"

#include <algorithm>
#include <cmath>

namespace kk::media {

void applyColorTransform(const cm::CstParams& params, QImage& image)
{
    if (image.isNull())
        return;
    if (image.format() != QImage::Format_ARGB32_Premultiplied)
        image.convertTo(QImage::Format_ARGB32_Premultiplied);
    for (int y = 0; y < image.height(); ++y) {
        auto* line = reinterpret_cast<QRgb*>(image.scanLine(y));
        QRgb lastIn = 0, lastOut = 0; // flat areas and black bars repeat a value
        for (int x = 0; x < image.width(); ++x) {
            const QRgb px = line[x];
            const int a8 = qAlpha(px);
            if (a8 == 0)
                continue;
            if (px != lastIn) {
                const float alpha = a8 / 255.f;
                const float inv = 1.f / (255.f * alpha);
                const float in[3] = {qRed(px) * inv, qGreen(px) * inv, qBlue(px) * inv};
                float out[3];
                cm::cstApply(params, in, out);
                auto to8 = [alpha](float v) {
                    return int(std::lround(std::clamp(v, 0.f, 1.f) * alpha * 255.f));
                };
                lastIn = px;
                lastOut = qRgba(to8(out[0]), to8(out[1]), to8(out[2]), a8);
            }
            line[x] = lastOut;
        }
    }
}

cm::SourceTag sourceTag(HdrMapping mapping)
{
    switch (mapping) {
    case HdrMapping::Pq:
        return cm::SourceTag::Pq;
    case HdrMapping::Hlg:
        return cm::SourceTag::Hlg;
    case HdrMapping::WideGamut:
        return cm::SourceTag::WideGamut;
    case HdrMapping::None:
        break;
    }
    return cm::SourceTag::Sdr;
}

} // namespace kk::media
