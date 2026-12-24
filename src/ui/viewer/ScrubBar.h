// SPDX-License-Identifier: GPL-3.0-or-later
// ScrubBar — the viewer's jog/scrub strip: duration, in/out range, playhead; click or drag to
// move the playhead.
#pragma once

#include "core/TimelineData.h"

#include <QVector>
#include <QWidget>

#include <cstdint>

namespace kk {

/// Thin horizontal bar under the viewer picture.
///
/// Draws the whole duration as a track, the marked in/out range as a tinted band with
/// brackets at its ends, and the playhead as a vertical line with a small head. Pressing and
/// dragging emits scrubbed() with the frame under the pointer (the engine coalesces renders, so
/// emitting on every mouse move is fine); the wheel steps one frame per notch. Ctrl+wheel zooms
/// around the pointer, Shift+wheel moves the zoomed part, a double click shows the whole clip.
///
/// Thread-safety: GUI thread only.
class ScrubBar : public QWidget
{
    Q_OBJECT
public:
    explicit ScrubBar(QWidget* parent = nullptr);

    /// Number of frames represented (0 = empty bar).
    void setDuration(int64_t frames);
    [[nodiscard]] int64_t duration() const { return m_duration; }
    /// Playhead frame.
    void setPosition(int64_t frame);
    [[nodiscard]] int64_t position() const { return m_position; }
    /// Marks (-1 = unset; out exclusive).
    void setMarks(int64_t in, int64_t out);
    [[nodiscard]] int64_t markIn() const { return m_in; }
    [[nodiscard]] int64_t markOut() const { return m_out; }
    /// The timeline's markers, drawn in their colours; a click on one goes exactly to its frame.
    void setMarkers(const QVector<Marker>& markers);
    [[nodiscard]] const QVector<Marker>& markers() const { return m_markers; }
    /// Zoom: the bar shows frames [first, first + frames) of the duration (frames <= 0 or at
    /// least the duration = the whole clip). The Clip Monitor's waveform follows it.
    void setViewRange(int64_t first, int64_t frames);
    /// First frame shown / number of frames shown (the whole duration when not zoomed).
    [[nodiscard]] int64_t viewFirst() const { return m_viewFirst; }
    [[nodiscard]] int64_t viewFrames() const { return m_viewFrames > 0 ? m_viewFrames : m_duration; }
    [[nodiscard]] bool isZoomed() const { return m_viewFrames > 0 && m_viewFrames < m_duration; }
    /// Frame at widget x coordinate @p x (clamped to [0, duration - 1]).
    [[nodiscard]] int64_t frameAt(int x) const;
    /// Widget x coordinate of the left edge of @p frame.
    [[nodiscard]] double xOf(int64_t frame) const;

    [[nodiscard]] QSize sizeHint() const override;

Q_SIGNALS:
    /// The user moved the playhead to @p frame.
    void scrubbed(int64_t frame);
    /// Scrubbing started / ended (mouse press / release).
    void scrubStarted();
    void scrubFinished();
    /// The zoom or the part shown changed (setViewRange(), Ctrl+wheel, Shift+wheel).
    void viewChanged(int64_t first, int64_t frames);

protected:
    bool event(QEvent* event) override;
    void paintEvent(QPaintEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void wheelEvent(QWheelEvent* event) override;
    void mouseDoubleClickEvent(QMouseEvent* event) override;

private:
    [[nodiscard]] QRect trackRect() const;
    /// The marker under widget x @p x, nullptr = none.
    [[nodiscard]] const Marker* markerAt(int x) const;

    QVector<Marker> m_markers;
    int64_t m_duration = 0;
    int64_t m_position = 0;
    int64_t m_in = -1;
    int64_t m_out = -1;
    void keepPlayheadInView();
    int64_t m_viewFirst = 0;
    int64_t m_viewFrames = 0; ///< 0 = the whole duration
    bool m_dragging = false;
};

} // namespace kk
