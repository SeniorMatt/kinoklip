// SPDX-License-Identifier: GPL-3.0-or-later
// Scene3DOverlay — what a Compositing viewer draws over the 3D viewer: the move / turn / scale
// handles of the selected 3D node (spec 349), icons of the cameras and lights of the scene (click
// selects), and the writing of a scene camera while the view looks through it (spec 350).
#pragma once

#include "render/CompScene3D.h"
#include "render/Gizmo3D.h"

#include <QSet>
#include <QWidget>

#include <functional>

namespace kk {

class CompSession;
class ViewerSurface;

/// Transparent child of a CompViewer's picture surface. A press that hits no handle and no icon
/// is left to the surface below (the viewer's orbit, pan and zoom).
///
/// Thread-safety: GUI thread only.
class Scene3DOverlay : public QWidget
{
    Q_OBJECT
public:
    /// @p shown returns the node the viewer shows.
    Scene3DOverlay(CompSession* session, ViewerSurface* surface, std::function<quint64()> shown,
        QWidget* parent);

    void setMode(render::gizmo3d::Mode mode);
    [[nodiscard]] render::gizmo3d::Mode mode() const { return m_mode; }
    /// Handles along the node's own axes instead of the world's.
    void setLocalAxes(bool local);
    [[nodiscard]] bool localAxes() const { return m_local; }
    /// Shown for a 3D node only; follows the surface and repaints.
    void refresh();

    /// The handles of the selected node in widget coordinates (empty: none).
    [[nodiscard]] QVector<render::gizmo3d::Shape> handles() const;
    /// Where the icon of camera / light @p node is, if it is on screen.
    [[nodiscard]] std::optional<QPointF> iconPos(quint64 node) const;

    /// The camera node the view looks through, when the shown scene has it (else 0).
    [[nodiscard]] quint64 lookThrough() const;
    /// Navigating while looking through a camera: one undo step from begin to end.
    void beginNavigate();
    /// Turns / shifts the camera by the drag since beginNavigate(), or (Zoom) by @p dy notches.
    void navigate(render::gizmo3d::Navigation kind, double dx, double dy);
    void endNavigate();

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;
    void paintEvent(QPaintEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;

private:
    struct Target
    {
        render::gizmo3d::Gizmo gizmo;
        render::gizmo3d::View view;
        QMatrix4x4 parent;
        quint64 node = 0;
    };
    [[nodiscard]] bool shows3D() const;
    [[nodiscard]] std::optional<render::gizmo3d::View> view(
        const render::scene3d::Scene& fixtures) const;
    [[nodiscard]] std::optional<Target> target() const;
    [[nodiscard]] render::gizmo3d::Values valuesOf(quint64 node) const;
    void write(quint64 node, const render::gizmo3d::Values& values);

    CompSession* m_session;
    ViewerSurface* m_surface;
    std::function<quint64()> m_shown;
    render::gizmo3d::Mode m_mode = render::gizmo3d::Mode::Move;
    bool m_local = false;

    // The running drag of a handle.
    render::gizmo3d::Part m_part = render::gizmo3d::Part::None;
    render::gizmo3d::Part m_hover = render::gizmo3d::Part::None;
    Target m_drag;
    QPointF m_press;
    render::gizmo3d::Values m_start;
    QSet<QString> m_touched;

    // The running navigation of a looked-through camera.
    quint64 m_navNode = 0;
    QMatrix4x4 m_navWorld, m_navParent;
    render::gizmo3d::Values m_navStart;
    double m_navDistance = 3, m_navEndDistance = 3;
};

} // namespace kk
