// SPDX-License-Identifier: GPL-3.0-or-later
// OfxOverlay — the on-screen control of an OpenFX effect (OfxInteract, spec 389) for the
// viewers. It keeps its own instance of the plugin and a private OpenGL context (compatibility
// profile: overlays draw with the fixed-function calls of OpenFX 1.4), draws into an image the
// viewer paints over the picture, and turns the pen and keys into parameter changes. Positions
// are canonical: (0, 0) is the top left corner of the clip's picture, y down, in timeline pixels.
// GUI thread only.
#pragma once

#include "core/Animation.h"
#include "ofx/OfxHost.h"

#include <QImage>
#include <QPointF>
#include <QSizeF>
#include <QTransform>
#include <QVariant>

#include <memory>

class QKeyEvent;
class QOffscreenSurface;
class QOpenGLContext;
class QOpenGLFramebufferObject;

namespace kk {

namespace plugins {
struct OfxPluginEntry;
}

class OfxOverlay
{
public:
    /// A parameter the overlay moved: a number (animatable key) or a static value.
    struct Change
    {
        QString key;
        bool isNumber = false;
        double number = 0;
        QVariant value;
    };

    /// Null when effect type @p type is no OpenFX plugin with an overlay, or it cannot be made.
    [[nodiscard]] static std::unique_ptr<OfxOverlay> create(const QString& type);
    [[nodiscard]] static bool hasOverlay(const QString& type);
    ~OfxOverlay();

    [[nodiscard]] const QString& type() const { return m_type; }
    /// The effect's values at clip frame @p frame for a clip picture of @p size.
    void setState(const ParamSet& params, double frame, QSizeF size);
    /// The overlay over a widget of @p widget logical pixels, @p toWidget mapping canonical
    /// positions into it. Null image without OpenGL.
    [[nodiscard]] QImage render(QSize widget, const QTransform& toWidget, qreal dpr);
    /// Sends a pen or focus event. True when the plugin took it; @p changes gets what it moved.
    bool send(ofx::OverlayEvent event, QPointF canonical, double pixelScale,
        QVector<Change>* changes, bool* redraw);
    bool sendKey(ofx::OverlayEvent event, const QKeyEvent& key, QVector<Change>* changes,
        bool* redraw);

private:
    OfxOverlay() = default;
    [[nodiscard]] ofx::OverlayView viewFor(double pixelScale, QSize viewport) const;
    bool dispatch(ofx::OverlayEvent event, QPointF pos, double pixelScale, int keySym,
        const QString& text, QVector<Change>* changes, bool* redraw);

    QString m_type;
    std::shared_ptr<const plugins::OfxPluginEntry> m_entry;
    std::unique_ptr<ofx::Instance> m_instance;
    std::unique_ptr<QOffscreenSurface> m_surface;
    std::unique_ptr<QOpenGLContext> m_context;
    std::unique_ptr<QOpenGLFramebufferObject> m_fbo;
    bool m_noGl = false;
    double m_frame = 0;
    double m_pixelScale = 1;
    QSizeF m_size;
};

} // namespace kk
