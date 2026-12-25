// SPDX-License-Identifier: GPL-3.0-or-later
// OfxOverlay — see OfxOverlay.h.
#include "ui/viewer/OfxOverlay.h"

#include "plugins/OfxRegistry.h"

#include <QColor>
#include <QKeyEvent>
#include <QMatrix4x4>
#include <QOffscreenSurface>
#include <QOpenGLContext>
#include <QOpenGLFramebufferObject>
#include <QOpenGLFunctions>
#include <QSurfaceFormat>

#include <cmath>

namespace kk {

namespace {

/// X11 keysym of a Qt key (OpenFX uses them on every system).
int keySymOf(const QKeyEvent& e)
{
    switch (e.key()) {
    case Qt::Key_Left: return 0xff51;
    case Qt::Key_Up: return 0xff52;
    case Qt::Key_Right: return 0xff53;
    case Qt::Key_Down: return 0xff54;
    case Qt::Key_Shift: return 0xffe1;
    case Qt::Key_Control: return 0xffe3;
    case Qt::Key_Alt: return 0xffe9;
    case Qt::Key_Delete: return 0xffff;
    case Qt::Key_Backspace: return 0xff08;
    case Qt::Key_Return: return 0xff0d;
    case Qt::Key_Escape: return 0xff1b;
    default: break;
    }
    const QString text = e.text();
    if (!text.isEmpty() && text[0].unicode() >= 0x20 && text[0].unicode() < 0x100)
        return text[0].unicode();
    return 0;
}

} // namespace

bool OfxOverlay::hasOverlay(const QString& type)
{
    if (!type.startsWith(QLatin1String(plugins::kOfxIdPrefix)))
        return false;
    const auto entry = plugins::OfxRegistry::instance().plugin(type);
    return entry && entry->info.overlay;
}

std::unique_ptr<OfxOverlay> OfxOverlay::create(const QString& type)
{
    if (!hasOverlay(type))
        return nullptr;
    std::unique_ptr<OfxOverlay> o(new OfxOverlay);
    o->m_type = type;
    o->m_entry = plugins::OfxRegistry::instance().plugin(type);
    QString error;
    o->m_instance = ofx::Instance::create(
        o->m_entry->bundleInfo(), o->m_entry->info.index, &error);
    if (!o->m_instance)
        return nullptr;
    return o;
}

OfxOverlay::~OfxOverlay()
{
    // The instance's overlay may own GL objects: end it with the context current.
    const bool current = m_context && m_surface && m_context->makeCurrent(m_surface.get());
    m_instance.reset();
    m_fbo.reset();
    if (current)
        m_context->doneCurrent();
}

void OfxOverlay::setState(const ParamSet& params, double frame, QSizeF size)
{
    m_frame = frame;
    m_size = size;
    for (const plugins::OfxParamMap& map : m_entry->params)
        m_instance->setValue(map.info.name,
            plugins::OfxRegistry::valueFor(map, params, frame, size.width(), size.height()));
    (void)m_instance->takeWrittenParams(); // what setValue() made the plugin write is not ours
}

ofx::OverlayView OfxOverlay::viewFor(double pixelScale, QSize viewport) const
{
    ofx::OverlayView v;
    v.time = m_frame;
    v.projectWidth = m_size.width();
    v.projectHeight = m_size.height();
    v.pixelScale = pixelScale;
    v.viewportWidth = viewport.width();
    v.viewportHeight = viewport.height();
    return v;
}

QImage OfxOverlay::render(QSize widget, const QTransform& toWidget, qreal dpr)
{
    const QSize pixels = widget * dpr;
    if (m_noGl || pixels.isEmpty())
        return {};
    if (!m_context) {
        QSurfaceFormat format;
        format.setRenderableType(QSurfaceFormat::OpenGL);
        format.setVersion(2, 1);
        format.setProfile(QSurfaceFormat::CompatibilityProfile);
        m_context = std::make_unique<QOpenGLContext>();
        m_context->setFormat(format);
        m_surface = std::make_unique<QOffscreenSurface>();
        if (m_context->create()) {
            m_surface->setFormat(m_context->format());
            m_surface->create();
        }
    }
    QOpenGLContext* previous = QOpenGLContext::currentContext();
    QSurface* previousSurface = previous ? previous->surface() : nullptr;
    QImage out;
    if (m_context->isValid() && !m_context->isOpenGLES() && m_context->makeCurrent(m_surface.get())) {
        using MatrixMode = void (*)(GLenum);
        using Load = void (*)(const GLdouble*);
        using Plain = void (*)();
        const auto mode = reinterpret_cast<MatrixMode>(m_context->getProcAddress("glMatrixMode"));
        const auto load = reinterpret_cast<Load>(m_context->getProcAddress("glLoadMatrixd"));
        const auto identity = reinterpret_cast<Plain>(m_context->getProcAddress("glLoadIdentity"));
        if (!m_fbo || m_fbo->size() != pixels)
            m_fbo = std::make_unique<QOpenGLFramebufferObject>(pixels);
        if (mode && load && identity && m_fbo->isValid() && m_fbo->bind()) {
            QOpenGLFunctions* gl = m_context->functions();
            gl->glViewport(0, 0, pixels.width(), pixels.height());
            gl->glClearColor(0, 0, 0, 0);
            gl->glClear(GL_COLOR_BUFFER_BIT);
            // canonical -> widget (y down) -> clip space
            QMatrix4x4 projection;
            projection.ortho(0, float(widget.width()), float(widget.height()), 0, -1, 1);
            const QMatrix4x4 all = projection * QMatrix4x4(toWidget);
            GLdouble values[16];
            for (int i = 0; i < 16; ++i)
                values[i] = double(all.constData()[i]); // column major, as OpenGL wants it
            mode(0x1701); // GL_PROJECTION
            load(values);
            mode(0x1700); // GL_MODELVIEW
            identity();
            const double scale = 1.0 / std::max(1e-6, std::hypot(toWidget.m11(), toWidget.m12()));
            m_pixelScale = scale;
            bool redraw = false;
            (void)m_instance->overlayEvent(ofx::OverlayEvent::Draw, viewFor(scale, pixels), 0, 0,
                0, {}, &redraw);
            out = m_fbo->toImage();
            out.setDevicePixelRatio(dpr);
            m_fbo->release();
        }
        m_context->doneCurrent();
    } else {
        m_noGl = true;
    }
    if (previous)
        previous->makeCurrent(previousSurface);
    return out;
}

bool OfxOverlay::dispatch(ofx::OverlayEvent event, QPointF pos, double pixelScale, int keySym,
    const QString& text, QVector<Change>* changes, bool* redraw)
{
    QOpenGLContext* previous = QOpenGLContext::currentContext();
    QSurface* previousSurface = previous ? previous->surface() : nullptr;
    const bool current = m_context && m_surface && m_context->makeCurrent(m_surface.get());
    const bool taken = m_instance->overlayEvent(event, viewFor(pixelScale, QSize()), pos.x(),
        pos.y(), keySym, text, redraw);
    if (current)
        m_context->doneCurrent();
    if (previous)
        previous->makeCurrent(previousSurface);
    const QStringList written = m_instance->takeWrittenParams();
    if (!changes || written.isEmpty())
        return taken;
    for (const plugins::OfxParamMap& map : m_entry->params) {
        if (!written.contains(map.info.name))
            continue;
        const ofx::ParamValue v = m_instance->value(map.info.name);
        const QString t = map.info.type;
        Change c;
        c.key = map.keys.value(0);
        if (map.color && v.v.size() >= 3) {
            c.value = QColor::fromRgbF(float(qBound(0.0, v.v[0], 1.0)),
                float(qBound(0.0, v.v[1], 1.0)), float(qBound(0.0, v.v[2], 1.0)),
                float(qBound(0.0, v.v.value(3, 1.0), 1.0)));
        } else if (t == QLatin1String("Boolean")) {
            c.value = v.v.value(0) != 0.0;
        } else if (t == QLatin1String("String")) {
            c.value = v.s;
        } else if (t == QLatin1String("Choice")) {
            continue; // overlays do not turn menus
        } else {
            for (int k = 0; k < map.info.dims && k < v.v.size(); ++k) {
                double n = v.v[k];
                if (map.spatial) {
                    const bool vertical = k == 1 || map.info.doubleType == QLatin1String("Y");
                    n /= std::max(1.0, vertical ? m_size.height() : m_size.width());
                }
                changes->append({map.keys.value(k), true, n, {}});
            }
            continue;
        }
        changes->append(c);
    }
    return taken;
}

bool OfxOverlay::send(ofx::OverlayEvent event, QPointF canonical, double pixelScale,
    QVector<Change>* changes, bool* redraw)
{
    return dispatch(event, canonical, pixelScale, 0, {}, changes, redraw);
}

bool OfxOverlay::sendKey(
    ofx::OverlayEvent event, const QKeyEvent& key, QVector<Change>* changes, bool* redraw)
{
    return dispatch(event, {}, m_pixelScale, keySymOf(key), key.text(), changes, redraw);
}

} // namespace kk
