// SPDX-License-Identifier: GPL-3.0-or-later
// EffectOverlay — on-screen handles of the Transform and Feathered Crop effects (GitHub issue 48):
// like the Inspector's fixed Transform and Cropping, the effect of the clip that was last touched
// in the Inspector's Effects tab (SelectionModel::activeEffect()) can be dragged in the viewer.
#pragma once

#include "core/TimelineData.h"
#include "ui/viewer/OfxOverlay.h"

#include <QPointF>
#include <QTransform>

#include <QWidget>

#include <memory>

#include <cstdint>
#include <optional>

namespace kk {

struct AppContext;
class ViewerSurface;
struct ParamDescriptor;

/// Transparent child of a timeline viewer's picture surface (an additive layer, like MaskOverlay).
/// The effect works on the clip's picture before the clip's own transform, so the handles sit on
/// the picture the effect gets (content coordinates) mapped through the clip's transform and the
/// viewer's Fit / zoom.
///
/// * Transform effect: drag inside = Position, the corner handles = Scale (about the pivot), the
///   handle above the top edge = Rotation (Shift: 15 degree steps), the cross = Pivot (the picture
///   stays where it is, only the pivot moves).
/// * Feathered Crop effect: the four edge handles and the corners cut Left, Right, Top and
///   Bottom (percent of the clip's size); the feather is drawn as a dotted inner frame.
/// * Shadertoy effect: pressing and dragging on the picture is the shader's mouse (iMouse); no
///   handles are drawn.
/// * Plugin effects with point parameters (plugin API 2): a round handle per point.
/// * OpenFX effects with an overlay (OfxInteract): the plugin's own control (OfxOverlay).
///
/// Every gesture is one undo step; a parameter that has keyframes gets a key at the playhead (the
/// Inspector's rule, paramaccess::setScalar()). Shown while the active effect belongs to the
/// current clip, is enabled, and the playhead is inside the clip on a video track.
///
/// Thread-safety: GUI thread only.
class EffectOverlay : public QWidget
{
    Q_OBJECT
public:
    EffectOverlay(AppContext& ctx, ViewerSurface* surface);
    ~EffectOverlay() override;

    /// True if the handles are shown and take the mouse.
    [[nodiscard]] bool isEditing() const { return m_editing; }
    /// Clip content coordinates (timeline px, origin at the content centre) → overlay widget
    /// coordinates, or std::nullopt when nothing is shown. Tests use it to aim the mouse.
    [[nodiscard]] std::optional<QTransform> contentToWidget() const;
    /// Where the handle of kind @p part (index @p index) is, in widget coordinates (tests).
    /// Parts: 1 body centre, 2 corner (0..3 clockwise from the top left), 3 rotate, 4 pivot,
    /// 5 edge (0..3: top, right, bottom, left), 6 a plugin's point (in manifest order).
    [[nodiscard]] std::optional<QPointF> handlePosition(int part, int index = 0) const;
    /// Re-evaluates visibility and repaints.
    void refresh();

Q_SIGNALS:
    /// The user pressed on the overlay (the viewer activates itself).
    void pressed();

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;
    void paintEvent(QPaintEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;
    void keyReleaseEvent(QKeyEvent* event) override;

private:
    enum class Part { None, Body, Corner, Rotate, Pivot, Edge, Pointer, Point };
    struct Hit
    {
        Part part = Part::None;
        int index = -1;
    };
    /// Values of the Transform effect at the playhead.
    struct TransformValues
    {
        double offX = 0, offY = 0, scale = 100, rotation = 0, pivX = 0, pivY = 0;
    };
    /// Values of the Feathered Crop effect at the playhead (percent of the clip size; feather px).
    struct CropValues
    {
        double left = 0, right = 0, top = 0, bottom = 0, feather = 0;
    };
    /// The geometry of the shown effect at the playhead.
    struct View
    {
        const ClipData* clip = nullptr;
        const EffectInstance* effect = nullptr;
        bool crop = false; ///< Feathered Crop (else Transform)
        bool shader = false; ///< Shadertoy (else one of the two above)
        bool ofx = false; ///< an OpenFX effect with its own overlay
        /// A plugin effect's point parameters: the keys of each X and Y (else empty).
        QVector<QPair<const ParamDescriptor*, const ParamDescriptor*>> points;
        int64_t local = 0;
        QSizeF content; ///< the clip's picture, timeline px
        QTransform toWidget; ///< content → widget
        QTransform toContent; ///< widget → content
    };

    [[nodiscard]] std::optional<View> view() const;
    [[nodiscard]] static TransformValues transformValues(const View& v);
    [[nodiscard]] static CropValues cropValues(const View& v);
    /// The effect's own mapping of the picture (content → content) for @p t.
    [[nodiscard]] static QTransform effectMatrix(const TransformValues& t);
    [[nodiscard]] Hit hitTest(const View& v, QPointF pos) const;
    [[nodiscard]] std::optional<QPointF> handleAt(const View& v, Part part, int index) const;
    /// Writes one scalar of the active effect (inside the open gesture).
    void write(const QString& key, double value);
    void dragTo(QPointF pos, Qt::KeyboardModifiers mods);
    /// The Shadertoy mouse at widget position @p pos; @p press = the button goes down.
    void point(QPointF pos, bool press);
    void finishGesture();
    /// The plugin overlay of @p v's effect with its values, or null.
    [[nodiscard]] OfxOverlay* ofxOverlay(const View& v);
    /// Canonical (plugin) positions → widget.
    [[nodiscard]] static QTransform canonicalToWidget(const View& v);
    /// Sends a pen event to the plugin and writes what it moved (inside the open gesture).
    bool ofxPen(const View& v, int event, QPointF pos);
    void ofxKey(int event, QKeyEvent* key);
    void writeChanges(const QVector<OfxOverlay::Change>& changes);

    AppContext& m_ctx;
    ViewerSurface* m_surface;
    bool m_editing = false;
    std::unique_ptr<OfxOverlay> m_ofx;
    quint64 m_ofxEffect = 0; ///< the effect m_ofx was made for

    bool m_gesture = false;
    Hit m_dragHit;
    quint64 m_clipId = 0;
    quint64 m_effectId = 0;
    bool m_cropGesture = false;
    bool m_pointing = false; ///< the gesture is the Shadertoy mouse
    QString m_pointKeyX, m_pointKeyY; ///< the point being dragged
    QPointF m_startPoint;
    int64_t m_local = 0;
    QPointF m_pressContent;
    QTransform m_toContent;
    QSizeF m_content;
    TransformValues m_startT;
    CropValues m_startC;
};

} // namespace kk
