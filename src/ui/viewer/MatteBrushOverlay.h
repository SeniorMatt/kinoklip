// SPDX-License-Identifier: GPL-3.0-or-later
// MatteBrushOverlay — painting the Keep / Remove strokes of Background Removal in the timeline
// viewer (spec 375).
#pragma once

#include "core/SelectionModel.h"
#include "matting/MatteStrokes.h"

#include <QTransform>
#include <QWidget>

#include <optional>

namespace kk {

struct AppContext;
class ViewerSurface;

/// Transparent child of a timeline viewer's picture surface (an additive layer like
/// MaskOverlay). Active while SelectionModel::matteBrush() names a Background Removal effect of
/// a clip under the playhead. A drag paints one stroke (one undo step), shown green (Keep) or
/// red (Remove); the wheel and [ ] size the brush, Esc leaves it.
///
/// Thread-safety: GUI thread only.
class MatteBrushOverlay : public QWidget
{
    Q_OBJECT
public:
    MatteBrushOverlay(AppContext& ctx, ViewerSurface* surface);

    /// True while the brush takes the mouse.
    [[nodiscard]] bool isPainting() const { return m_active; }
    /// Source picture (0..1, y down) → widget, or nullopt while the brush is off. Tests aim
    /// the mouse with it.
    [[nodiscard]] std::optional<QTransform> pictureToWidget() const;
    /// Re-evaluates whether the brush is active and repaints.
    void refresh();

Q_SIGNALS:
    /// The user pressed on the overlay (the viewer activates itself).
    void pressed();

protected:
    bool event(QEvent* event) override;
    bool eventFilter(QObject* watched, QEvent* event) override;
    void paintEvent(QPaintEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void wheelEvent(QWheelEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;

private:
    void resizeBrush(double steps);
    void commitStroke();

    AppContext& m_ctx;
    ViewerSurface* m_surface;
    bool m_active = false;
    bool m_painting = false;
    matting::BrushStroke m_stroke; ///< the stroke being drawn
    MatteBrush m_target; ///< where it goes
    std::optional<QPointF> m_hover;
};

} // namespace kk
