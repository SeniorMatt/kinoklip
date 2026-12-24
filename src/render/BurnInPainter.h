// SPDX-License-Identifier: GPL-3.0-or-later
// Draws the data burn-in of a frame (core/BurnIn.h) as small pictures, so the graphics card
// and the processor renderer put exactly the same pixels over their frames.
#pragma once

#include "core/TimelineData.h"

#include <QImage>
#include <QPoint>
#include <QSize>
#include <QVector>

namespace kk {
using BurnInPaths = QHash<QString, QString>;
}

namespace kk::render {

struct BurnInBox
{
    QImage image; ///< Format_ARGB32_Premultiplied
    QPoint at; ///< top left in the output picture
};

/// The boxes of frame @p frame of @p timeline for an output of @p size; empty when nothing is
/// on. The top visible media clip at the frame gives the clip values; its own settings replace
/// the timeline's. @p media maps media ids to paths (file names).
[[nodiscard]] QVector<BurnInBox> burnInBoxes(const TimelineData& timeline, int64_t frame,
    QSize size, const QHash<QString, QString>* media);

/// True when some frame of @p timeline may get a burn-in.
[[nodiscard]] bool hasBurnIn(const TimelineData& timeline);

} // namespace kk::render
