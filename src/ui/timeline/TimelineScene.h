// SPDX-License-Identifier: GPL-3.0-or-later
// TimelineScene — the timeline's picture without the playhead, kept while the view scrolls
// (issue 68): a horizontal scroll moves the pixels it already has and paints only the strip that
// came into view and what sticks to the view's edges (clip names, badges). Like Ardour's canvas,
// which redraws exposed rectangles over cached waveform images (libs/waveview), but one image of
// the view's size, so its memory is bounded by the view and nothing is kept per clip.
#pragma once

#include "ui/timeline/TimelinePainter.h"

#include <QImage>
#include <QPointer>
#include <QRegion>
#include <QWidget>

class QPainter;

namespace kk {

class TimelineScene
{
public:
    /// The widget the picture is for (its viewport); before the first paint().
    void setView(QWidget* view);
    /// Draws the view through the kept picture. @p scrollX / @p scrollY are those of in.layout;
    /// @p ratio must be a whole number (device pixels then move exactly).
    void paint(QPainter& widget, TimelinePainter& painter, TimelinePaintInput& in, double scrollX,
        int scrollY, double ratio);
    /// Something changed: the next paint() draws everything again.
    void invalidate() { m_valid = false; }
    /// Frees the picture (hidden view, another project).
    void release()
    {
        m_image = {};
        m_valid = false;
    }
    [[nodiscard]] qint64 bytes() const { return m_image.sizeInBytes(); }

    /// What has to be painted again after the content moved @p dx pixels to the left.
    [[nodiscard]] static QRegion staleAfterScroll(const TimelinePaintInput& in, int dx);

private:
    /// Paints @p dirty (view coordinates): the tracks into the ring, the rest in place.
    void paintInto(TimelinePainter& painter, TimelinePaintInput& in, const QRegion& dirty);

    /// Paints @p region of the view into the picture, moved by @p shift.
    void render(TimelinePainter& painter, const TimelinePaintInput& in, const QRegion& region, int shift);

    /// Never shown. The picture is painted through it because Qt smooths text for the display's
    /// subpixels only on a widget: painted straight into an image, text would turn grey while
    /// scrolling.
    QPointer<QWidget> m_canvas;
    /// The track area is a ring: view column x (right of the header) is kept in column
    /// left + (x - left + m_offset) mod width, so a scroll only moves m_offset.
    QImage m_image;
    int m_offset = 0;
    double m_scrollX = 0;
    int m_scrollY = 0;
    bool m_valid = false;
};

} // namespace kk
