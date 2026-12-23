// SPDX-License-Identifier: GPL-3.0-or-later
// PanelSplitter — the splitter between the panels of a page, with handles that show they can
// be dragged (hover / press highlight, resize cursor, a grab zone wider than the drawn line).
#pragma once

#include <QList>
#include <QSplitter>

namespace kk {

/// QSplitter for page layouts (Resolve's fixed panels resized by the gaps between them).
///
/// The handle draws a thin separator line in the palette's mid tone (the theme's
/// `QSplitter::handle` colour) and highlights it while the pointer is over it or it is being
/// dragged, so the gap reads as grabbable. The handle is wider than the drawn line
/// (kHandleGrabPx), which makes it easy to hit with a touchpad. Resizing uses QSplitter's
/// own press / move / release handling: an implicit pointer grab, no QWidget::grabMouse(), so
/// it works on Wayland.
/// Thread-safety: GUI thread only.
class PanelSplitter : public QSplitter
{
    Q_OBJECT
public:
    /// Creates a splitter that does not let its panels collapse.
    explicit PanelSplitter(Qt::Orientation orientation, QWidget* parent = nullptr);

    /// Width of the handle's grab zone, px (logical).
    static constexpr int kHandleGrabPx = 5;

    /// Smallest width (px, logical) a panel of a horizontal splitter gets in a window too small for
    /// every panel's usable width (fitPanels()), whatever its contents ask for. Without it a panel
    /// with many fixed-size controls (the Audio page's meters and analyzer row) lifts the whole
    /// page's minimum width above the window: the page is clipped, and the handles can no longer
    /// be dragged (issue #17).
    static constexpr int kMinPanelPx = 72;
    /// Width (px, logical) at which a panel without a setUsableWidth() of its own is still usable.
    static constexpr int kUsablePanelPx = 240;

    /// The width below which @p panel is no use (its rows would be cut off): no drag, restored
    /// layout or neighbour makes it narrower while the window has the room.
    static void setUsableWidth(QWidget* panel, int px);
    /// What setUsableWidth() said, or what follows from the panels inside @p widget.
    [[nodiscard]] static int usableWidth(const QWidget* widget);

    /// Gives every open panel its usable width as minimum. Without room for all of them the
    /// stretching ones (viewers, timeline) give way first, then the others, down to kMinPanelPx.
    /// Runs before every layout; call it before setSizes() for a size that is not laid out yet.
    void fitPanels();

    /// QSplitter::setSizes() that leaves the sizes of closed panels alone. (QSplitter::sizes()
    /// says 0 for them; setting that back would open them at their minimum later.)
    static void setOpenSizes(QSplitter* splitter, QList<int> sizes);
    /// The sizes QSplitter keeps, those of closed panels included.
    [[nodiscard]] static QList<int> keptSizes(const QSplitter* splitter);

    /// Without the usable widths: they never make the window's own minimum larger.
    [[nodiscard]] QSize minimumSizeHint() const override;

protected:
    bool event(QEvent* event) override;
    void childEvent(QChildEvent* event) override;
    QSplitterHandle* createHandle() override;

private:
    /// True for a panel whose minimum width fitPanels() sets (not one with a minimum of its own).
    [[nodiscard]] static bool isFitted(const QWidget* panel);

    bool m_creatingHandle = false;
};

} // namespace kk
