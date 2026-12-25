// SPDX-License-Identifier: GPL-3.0-or-later
#include "removal/FillHoles.h"

#include "core/VideoEffectKeys.h"
#include "magicmask/MagicMaskStore.h"
#include "removal/FillMath.h"

#include <QPainter>

#include <algorithm>
#include <cmath>

namespace kk::removal {

int followingPlate(const ParamSet& params)
{
    if (params.staticValue(fxkeys::FillMode).toString() != fxkeys::FillPlate
        || !params.staticValue(fxkeys::PlateFollows, false).toBool())
        return -1;
    return int(std::max(0.0, std::round(params.value(fxkeys::PlateFrame, 0, 0.0))));
}

std::function<QImage(int, QSize)> removalHoles(
    const ParamSet& params, quint64 magic, QSize timeline)
{
    const bool useMagic = params.staticValue(fxkeys::RemovalMask, fxkeys::RemovalMaskShape)
                              .toString()
        == fxkeys::RemovalMaskMagic;
    return [params, magic, useMagic, timeline](int frame, QSize size) {
        QImage hole(size, QImage::Format_Grayscale8);
        hole.fill(0);
        if (useMagic) {
            const auto mask = magicmask::MagicMaskStore::instance().get(magic, frame);
            if (!mask)
                return hole;
            const QImage fitted
                = mask->scaled(size, Qt::IgnoreAspectRatio, Qt::SmoothTransformation)
                      .convertToFormat(QImage::Format_Grayscale8);
            const double grow = params.value(fxkeys::RemovalGrow, frame, 10);
            return grownMask(
                fitted, int(std::lround(grow * size.width() / std::max(1, mask->width()))));
        }
        // Source pixels per timeline pixel: the picture is fitted into the timeline.
        const double scale = std::max(double(size.width()) / std::max(1, timeline.width()),
            double(size.height()) / std::max(1, timeline.height()));
        const double w = std::max(1.0, params.value(fxkeys::Width, frame, 400)) * scale;
        const double h = std::max(1.0, params.value(fxkeys::Height, frame, 300)) * scale;
        const QPointF centre(
            size.width() / 2.0 + params.value(fxkeys::CenterX, frame, 0) * scale,
            size.height() / 2.0 + params.value(fxkeys::CenterY, frame, 0) * scale);
        const QRectF box(centre.x() - w / 2, centre.y() - h / 2, w, h);
        QPainter painter(&hole);
        painter.setPen(Qt::NoPen);
        painter.setBrush(Qt::white);
        if (params.staticValue(fxkeys::Shape).toString() == QLatin1String("ellipse"))
            painter.drawEllipse(box);
        else
            painter.drawRect(box);
        return hole;
    };
}

} // namespace kk::removal
