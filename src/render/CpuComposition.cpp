// SPDX-License-Identifier: GPL-3.0-or-later
// CpuComposition implementation: QPainter geometry plus per-pixel loops for the blend,
// mix and colour nodes (formulas of render/CompMath.h, as on the GPU).
#include "render/CompPuppet.h"
#include "render/CpuComposition.h"

#include "core/CompOps.h"
#include "core/NodeRegistry.h"
#include "render/CompColorMath.h"
#include "render/CompFilterMath.h"
#include "render/CompMatteMath.h"
#include "render/CompLoader.h"
#include "render/CompMath.h"
#include "render/CompPaint.h"
#include "render/CompParticles.h"
#include "render/CompScene3D.h"
#include "render/CompTimeMath.h"
#include "render/CompWarpMath.h"
#include "render/EffectMath.h"
#include "render/Generators.h"
#include "render/RenderLog.h"
#include "render/TitleRenderer.h"

#include <QHash>
#include <QPainter>
#include <QPainterPath>

#include <algorithm>
#include <cmath>

namespace kk::render {

namespace {

namespace k = nodekeys;

QImage blank(QSize size)
{
    QImage image(size, QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::transparent);
    return image;
}

/// Image of the same size in the premultiplied format (null stays null).
QImage normalized(const QImage& image, QSize size)
{
    if (image.isNull())
        return {};
    QImage out = image.format() == QImage::Format_ARGB32_Premultiplied
        ? image
        : image.convertToFormat(QImage::Format_ARGB32_Premultiplied);
    if (out.size() != size)
        out = out.scaled(size, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
    return out;
}

inline void unpack(QRgb p, float c[4])
{
    c[0] = qRed(p) / 255.0f;
    c[1] = qGreen(p) / 255.0f;
    c[2] = qBlue(p) / 255.0f;
    c[3] = qAlpha(p) / 255.0f;
}

inline QRgb pack(const float c[4])
{
    const auto q = [](float v) { return int(std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f)); };
    const int a = q(c[3]);
    return qRgba(std::min(q(c[0]), a), std::min(q(c[1]), a), std::min(q(c[2]), a), a);
}

/// mix(a, b, amount · mask alpha) per pixel (null a / b = transparent, null mask = 1).
QImage mixImages(const QImage& a, const QImage& b, const QImage& mask, float amount, QSize size)
{
    QImage out = blank(size);
    for (int y = 0; y < size.height(); ++y) {
        const QRgb* pa = a.isNull() ? nullptr : reinterpret_cast<const QRgb*>(a.constScanLine(y));
        const QRgb* pb = b.isNull() ? nullptr : reinterpret_cast<const QRgb*>(b.constScanLine(y));
        const QRgb* pm
            = mask.isNull() ? nullptr : reinterpret_cast<const QRgb*>(mask.constScanLine(y));
        QRgb* po = reinterpret_cast<QRgb*>(out.scanLine(y));
        for (int x = 0; x < size.width(); ++x) {
            float ca[4] = {0, 0, 0, 0}, cb[4] = {0, 0, 0, 0}, o[4];
            if (pa)
                unpack(pa[x], ca);
            if (pb)
                unpack(pb[x], cb);
            const float t = amount * (pm ? qAlpha(pm[x]) / 255.0f : 1.0f);
            for (int i = 0; i < 4; ++i)
                o[i] = ca[i] + (cb[i] - ca[i]) * t;
            po[x] = pack(o);
        }
    }
    return out;
}

/// Applies @p fn(rgba straight, in place) to every pixel of @p in.
template<typename Fn>
QImage pointwise(const QImage& in, Fn&& fn)
{
    QImage out = in.copy();
    for (int y = 0; y < out.height(); ++y) {
        QRgb* p = reinterpret_cast<QRgb*>(out.scanLine(y));
        for (int x = 0; x < out.width(); ++x) {
            float c[4];
            unpack(p[x], c);
            if (c[3] > 0) {
                for (int i = 0; i < 3; ++i)
                    c[i] /= c[3];
            }
            fn(c);
            for (int i = 0; i < 3; ++i)
                c[i] = std::clamp(c[i], 0.0f, 1.0f) * c[3];
            p[x] = pack(c);
        }
    }
    return out;
}

/// The weighted mean of @p images (same size, premultiplied), per pixel in float.
QImage weightedMean(const std::vector<QImage>& images, const std::vector<float>& weights)
{
    QImage out = blank(images.front().size());
    std::vector<float> acc(size_t(out.width()) * 4);
    for (int y = 0; y < out.height(); ++y) {
        std::fill(acc.begin(), acc.end(), 0.0f);
        for (size_t k = 0; k < images.size(); ++k) {
            const QRgb* p = reinterpret_cast<const QRgb*>(images[k].constScanLine(y));
            for (int x = 0; x < out.width(); ++x) {
                float c[4];
                unpack(p[x], c);
                for (int i = 0; i < 4; ++i)
                    acc[size_t(x) * 4 + size_t(i)] += c[i] * weights[k];
            }
        }
        QRgb* po = reinterpret_cast<QRgb*>(out.scanLine(y));
        for (int x = 0; x < out.width(); ++x)
            po[x] = pack(&acc[size_t(x) * 4]);
    }
    return out;
}

/// Timeline px -> image px transform conjugation: an image-pixel QPainter transform for a
/// timeline-pixel matrix @p m.
QTransform inImagePixels(const QTransform& m, double scale)
{
    return QTransform::fromScale(1.0 / scale, 1.0 / scale) * m
        * QTransform::fromScale(scale, scale);
}

/// @p in drawn through @p inputToOutput (timeline px) with edge mode and filter of @p r, per
/// pixel (the same maths as the GLSL kResampleGlsl): output pixel centre -> input position,
/// then the filter's 4x4 taps, each read through the edge mode.
QImage resample(const QImage& in, const QTransform& inputToOutput, QSizeF frame,
    const compmath::Resampling& r)
{
    const QSize size = in.size();
    QImage out = blank(size);
    const QTransform toUv = QTransform::fromScale(1.0 / frame.width(), 1.0 / frame.height());
    bool ok = false;
    const QTransform outToIn = (toUv.inverted() * inputToOutput * toUv).inverted(&ok);
    if (!ok)
        return out;
    const int w = size.width(), h = size.height();
    const auto tap = [&](int x, int y, float c[4]) {
        const int ix = compmath::edgeIndex(x, w, r.edges);
        const int iy = compmath::edgeIndex(y, h, r.edges);
        if (ix < 0 || iy < 0) {
            c[0] = c[1] = c[2] = c[3] = 0;
            return;
        }
        unpack(reinterpret_cast<const QRgb*>(in.constScanLine(iy))[ix], c);
    };
    for (int y = 0; y < h; ++y) {
        QRgb* dst = reinterpret_cast<QRgb*>(out.scanLine(y));
        for (int x = 0; x < w; ++x) {
            const QPointF uv = outToIn.map(QPointF((x + 0.5) / w, (y + 0.5) / h));
            const double px = uv.x() * w - 0.5, py = uv.y() * h - 0.5;
            float c[4];
            if (r.filter == 0) {
                tap(int(std::floor(px + 0.5)), int(std::floor(py + 0.5)), c);
                dst[x] = pack(c);
                continue;
            }
            const int x0 = int(std::floor(px)), y0 = int(std::floor(py));
            const float fx = float(px - x0), fy = float(py - y0);
            float acc[4] = {0, 0, 0, 0};
            float wsum = 0;
            for (int j = -1; j <= 2; ++j) {
                const float wy = compmath::filterWeight(r.filter, float(j) - fy);
                for (int i = -1; i <= 2; ++i) {
                    const float wt = compmath::filterWeight(r.filter, float(i) - fx) * wy;
                    if (wt == 0.0f)
                        continue;
                    tap(x0 + i, y0 + j, c);
                    for (int q = 0; q < 4; ++q)
                        acc[q] += wt * c[q];
                    wsum += wt;
                }
            }
            for (float& v : acc)
                v = std::clamp(v / wsum, 0.0f, 1.0f);
            dst[x] = pack(acc); // pack() keeps colour <= alpha
        }
    }
    return out;
}

/// @p in moved by (dx, dy) image pixels with bilinear sampling (premultiplied ARGB32, transparent
/// outside). QPainter rounds a pure translation to whole pixels even with smooth
/// transformation on, which would make a sub-pixel Match Move jump.
QImage shifted(const QImage& in, double dx, double dy)
{
    QImage out(in.size(), QImage::Format_ARGB32_Premultiplied);
    out.fill(Qt::transparent);
    const int w = in.width(), h = in.height();
    for (int y = 0; y < h; ++y) {
        auto* dst = reinterpret_cast<QRgb*>(out.scanLine(y));
        const double sy = y - dy;
        const int y0 = int(std::floor(sy));
        const double fy = sy - y0;
        for (int x = 0; x < w; ++x) {
            const double sx = x - dx;
            const int x0 = int(std::floor(sx));
            const double fx = sx - x0;
            double acc[4] = {0, 0, 0, 0};
            for (int j = 0; j < 2; ++j) {
                for (int i = 0; i < 2; ++i) {
                    const int xx = x0 + i, yy = y0 + j;
                    if (xx < 0 || yy < 0 || xx >= w || yy >= h)
                        continue;
                    const double wgt = (i ? fx : 1 - fx) * (j ? fy : 1 - fy);
                    const QRgb c = reinterpret_cast<const QRgb*>(in.constScanLine(yy))[xx];
                    acc[0] += wgt * qRed(c);
                    acc[1] += wgt * qGreen(c);
                    acc[2] += wgt * qBlue(c);
                    acc[3] += wgt * qAlpha(c);
                }
            }
            dst[x] = qRgba(int(std::lround(acc[0])), int(std::lround(acc[1])),
                int(std::lround(acc[2])), int(std::lround(acc[3])));
        }
    }
    return out;
}

class Evaluator
{
public:
    explicit Evaluator(const CpuCompEval& ev, quint64 root = 0)
        : m_ev(ev)
        , m_root(root)
    { }

    QImage eval(quint64 id, int depth)
    {
        const auto memo = m_done.constFind(id);
        if (memo != m_done.constEnd())
            return *memo;
        const CompNode* n = m_ev.comp->node(id);
        if (!n || depth > m_ev.comp->nodes.size())
            return {};
        QImage image = evalNode(*n, depth);
        m_done.insert(id, image);
        return image;
    }

private:
    QImage input(const CompNode& n, const QString& port, int depth)
    {
        const auto it = n.inputs.constFind(port);
        if (it == n.inputs.constEnd() || !it->isConnected() || it->outputIndex != 0)
            return {};
        return normalized(eval(it->nodeId, depth + 1), m_ev.size);
    }

    /// The pictures on the Texture inputs of the 3D nodes (spec 130).
    scene3d::TextureFn sceneTextures(int depth)
    {
        return [this, depth](quint64 key) {
            const auto [id, port] = scene3d::textureInput(key);
            const CompNode* t = m_ev.comp->node(id);
            return t ? input(*t, port, depth) : QImage();
        };
    }

    void warn(const QString& type)
    {
        if (m_ev.warned && !m_ev.warned->contains(type)) {
            m_ev.warned->insert(type);
            qCWarning(lcRender) << "CPU fallback: composition node" << type << "passes through";
        }
    }

    QImage evalNode(const CompNode& n, int depth)
    {
        const NodeDescriptor* d = NodeRegistry::instance().find(n.type);
        const QString main = d ? d->mainInput : QString();
        const int64_t f = m_ev.compFrame;
        if (d && d->outputKind == PortKind::Scene3D) {
            // A 3D scene is not a picture (spec 130): only a viewer that asks for the scene node
            // itself gets the orbit view of it; Renderer3D draws the scene for the image graph.
            if (n.id != m_root)
                return {};
            return scene3d::viewerNode(*m_ev.comp, n.id, f, m_ev.size, m_ev.frame, m_ev.scale,
                scene3d::viewerOrbit(), sceneTextures(depth), m_ev.fps);
        }
        const bool common = NodeRegistry::instance().hasCommonControls(n.type);
        const compmath::CommonParams cp
            = common ? compmath::commonParams(n, f) : compmath::CommonParams();
        if (!d || !n.enabled || n.type == nodetypes::MediaOut || cp.skipped())
            return main.isEmpty() ? QImage() : input(n, main, depth);
        if (d->outputKind == PortKind::Particles)
            return {}; // a particle stream is not a picture; pRender simulates it (spec 129)
        if (compops::isTimeNode(n.type))
            return timeNode(n, depth);
        const QSize size = m_ev.size;
        const double s = m_ev.scale;
        const QImage mask = d->input(nodeports::Mask) ? input(n, nodeports::Mask, depth) : QImage();
        // The Common Controls pass (Blend, channels, mask options) does the mask work itself.
        const bool commonPass = common && (cp.needsPass() || (!mask.isNull() && cp.maskInverted));
        const QImage nodeMask = commonPass ? QImage() : mask;
        const QImage in = main.isEmpty() ? QImage() : input(n, main, depth);
        const QImage trackerFg = n.type == nodetypes::Tracker && d->input(nodeports::Foreground)
            ? input(n, nodeports::Foreground, depth) : QImage();
        QImage out;
        bool maskDone = false;
        if (n.type == nodetypes::MediaIn) {
            out = m_ev.mediaIn ? normalized(m_ev.mediaIn(n, f), size) : QImage();
            if (out.isNull())
                out = blank(size);
        } else if (n.type == nodetypes::Loader) {
            out = loaderImage(n, f);
        } else if (n.type == nodetypes::PRender) {
            out = particles::renderNode(*m_ev.comp, n, f, size, [&](quint64 emitter) {
                const CompNode* e = m_ev.comp->node(emitter);
                return e ? input(*e, nodeports::Sprite, depth) : QImage();
            });
        } else if (n.type == nodetypes::Paint) {
            out = render::paint::renderNode(n, f, size, in);
            if (out.isNull())
                out = in; // no stroke on this frame: the input as it is
        } else if (n.type == nodetypes::Renderer3D) {
            out = scene3d::renderNode(*m_ev.comp, n, f, size, m_ev.frame, m_ev.scale,
                sceneTextures(depth), m_ev.fps);
        } else if (n.type == nodetypes::Saver) {
            out = in; // writes only when the composition is rendered to files (CompSaverRun)
        } else if (n.type == nodetypes::Merge) {
            out = merge(n, in, input(n, nodeports::Foreground, depth), nodeMask);
            maskDone = true;
        } else if (n.type == nodetypes::Tracker && !trackerFg.isNull()) {
            // Foreground connected (spec 263): the Input is the background and stays where it
            // is; the Foreground follows the track (Match Move), moves against it (Stabilize)
            // or stays (None), and is merged over the background.
            const QTransform track = compmath::trackerMatrix(n.params, f, m_ev.frame);
            out = merge(n, in, trackerFg, nodeMask, &track);
            maskDone = true;
        } else if (n.type == nodetypes::Dissolve) {
            out = mixImages(in, input(n, nodeports::Foreground, depth), nodeMask,
                float(std::clamp(n.params.value(k::Mix, f, 0.0), 0.0, 1.0)), size);
            maskDone = true;
        } else if (n.type == nodetypes::CameraTracker) {
            out = in;
        } else if (n.type == nodetypes::PlanarTracker
            && n.params.staticValue(k::TrackMode).toString() == trackmodes::ShapeMask) {
            out = compmath::planarShapeMask(n.params, f, size);
        } else if (n.type == nodetypes::PlanarTracker && compmath::planarPassesThrough(n.params)
            && !in.isNull()) {
            out = in; // Track mode: the node only follows the region
        } else if ((n.type == nodetypes::Transform || n.type == nodetypes::Tracker
                       || n.type == nodetypes::PlanarTracker
                       || n.type == nodetypes::CornerPositioner)
            && !in.isNull()) {
            const compmath::Resampling rs = n.type == nodetypes::Transform
                ? compmath::resampling(n.params)
                : compmath::Resampling();
            const compmath::MotionBlurSamples mb = n.type == nodetypes::Transform
                ? compmath::motionBlurSamples(n, double(f))
                : compmath::MotionBlurSamples();
            if (!mb.empty()) {
                std::vector<QImage> shots;
                for (double o : mb.offsets)
                    shots.push_back(resample(in,
                        compmath::transformMatrix(n.params, double(f) + o, m_ev.frame), m_ev.frame,
                        rs));
                out = weightedMean(shots, mb.weights);
            } else if (!rs.isDefault()) {
                out = resample(
                    in, compmath::transformMatrix(n.params, f, m_ev.frame), m_ev.frame, rs);
            } else {
                out = blank(size);
                const QTransform m = inImagePixels(n.type == nodetypes::PlanarTracker
                        ? compmath::planarMatrix(n.params, f, m_ev.frame)
                        : n.type == nodetypes::CornerPositioner
                        ? compmath::cornerPositionerMatrix(n.params, f, m_ev.frame)
                        : n.type == nodetypes::Tracker
                        ? compmath::trackerMatrix(n.params, f, m_ev.frame)
                        : compmath::transformMatrix(n.params, f, m_ev.frame),
                    s);
                if (m.type() == QTransform::TxTranslate
                    && (std::abs(m.dx() - std::round(m.dx())) > 1e-3
                        || std::abs(m.dy() - std::round(m.dy())) > 1e-3)) {
                    out = shifted(in, m.dx(), m.dy());
                } else {
                    QPainter p(&out);
                    p.setRenderHint(QPainter::SmoothPixmapTransform);
                    p.setRenderHint(QPainter::Antialiasing);
                    p.setTransform(m);
                    p.drawImage(0, 0, in);
                }
            }
        } else if (n.type == nodetypes::Crop && !in.isNull()) {
            out = blank(size);
            const QRectF r = compmath::cropRect(n.params, f, m_ev.frame);
            const QRectF px(r.x() * s, r.y() * s, r.width() * s, r.height() * s);
            QPainter p(&out);
            p.setClipRect(px);
            p.drawImage(0, 0, in);
        } else if (n.type == nodetypes::Resize && !in.isNull()) {
            out = blank(size);
            const QRectF r = compmath::resizeRect(n.params, f, m_ev.frame);
            QPainter p(&out);
            p.setRenderHint(QPainter::SmoothPixmapTransform);
            p.drawImage(QRectF(r.x() * s, r.y() * s, r.width() * s, r.height() * s), in);
        } else if (n.type == nodetypes::Letterbox && !in.isNull()) {
            out = in.copy();
            const QRectF keep = compmath::letterboxRect(n.params, f, m_ev.frame);
            const QRectF px(keep.x() * s, keep.y() * s, keep.width() * s, keep.height() * s);
            QPainterPath bars;
            bars.addRect(QRectF(QPointF(0, 0), size));
            QPainterPath kept;
            kept.addRect(px);
            QPainter p(&out);
            const QVariant c = n.params.staticValue(k::Color, QColor(Qt::black));
            p.fillPath(
                bars.subtracted(kept), c.value<QColor>().isValid() ? c.value<QColor>() : Qt::black);
        } else if (n.type == nodetypes::Background) {
            out = renderGeneratorImage(
                compmath::backgroundFrame(n.params, f, m_ev.frame), size, m_ev.frame);
        } else if (n.type == nodetypes::Text) {
            out = blank(size);
            QPointF offset;
            const TitleStyle style = compmath::textStyle(n.params, f, size, s, m_ev.frame, &offset, &n.path);
            if (!style.text.isEmpty()) {
                const TitleImage t = renderTitle(style);
                if (!t.image.isNull()) {
                    QPainter p(&out);
                    p.setRenderHint(QPainter::SmoothPixmapTransform);
                    p.drawImage(t.rect.translated(offset), t.image);
                }
            }
        } else if (n.type == nodetypes::FastNoise) {
            out = noise(n);
        } else if (d->category == NodeCategory::Mask) {
            out = maskImage(n, in);
            maskDone = true;
        } else if (n.type == nodetypes::ColorCorrector && !in.isNull()) {
            const compmath::CorrectorParams c = compmath::correctorParams(n.params, f);
            if (!c.isIdentity())
                out = pointwise(in, [&c](float* px) { compmath::applyCorrector(c, px); });
        } else if (n.type == nodetypes::ChannelBooleans && !in.isNull()) {
            const std::array<int, 4> src = compmath::channelSources(n.params);
            out = pointwise(in, [&src](float* px) {
                // Channel sources read the alpha of the input; the result is re-premultiplied.
                compmath::applyChannels(src, px);
            });
        } else if (n.type == nodetypes::LumaKeyer && !in.isNull()) {
            const compmath::LumaKeyParams k = compmath::lumaKeyParams(n.params, f);
            out = pointwise(in, [&k](float* px) { px[3] *= compmath::lumaKey(k, px); });
        } else if ((n.type == nodetypes::DeltaKeyer || n.type == nodetypes::UltraKeyer
                       || n.type == nodetypes::MatteControl)
            && !in.isNull()) {
            const QImage garbage = input(n, nodeports::GarbageMatte, depth);
            const QImage solid = input(n, nodeports::SolidMatte, depth);
            const QImage matteFg = n.type == nodetypes::MatteControl
                ? input(n, nodeports::Foreground, depth) : QImage();
            const compmath::FImage ffg = matteFg.isNull() ? compmath::FImage() : compmath::toFloat(matteFg);
            const compmath::FImage fin = compmath::toFloat(in);
            const compmath::FImage fg = garbage.isNull() ? compmath::FImage() : compmath::toFloat(garbage);
            const compmath::FImage fs = solid.isNull() ? compmath::FImage() : compmath::toFloat(solid);
            const compmath::FImage* pg = garbage.isNull() ? nullptr : &fg;
            const compmath::FImage* ps = solid.isNull() ? nullptr : &fs;
            if (n.type == nodetypes::MatteControl) {
                out = compmath::toImage(compmath::matteControl(
                    fin, matteFg.isNull() ? nullptr : &ffg, pg, ps, compmath::matteControlParams(n.params, f), s));
            } else {
                const QImage plate = input(n, nodeports::CleanPlate, depth);
                const compmath::FImage fp = plate.isNull() ? compmath::FImage() : compmath::toFloat(plate);
                out = compmath::toImage(compmath::keyer(fin, plate.isNull() ? nullptr : &fp, pg, ps,
                    compmath::keyerParams(n.params, f,
                        n.type == nodetypes::UltraKeyer ? compmath::UltraKind : compmath::DeltaKind),
                    s));
            }
        } else if (n.type == nodetypes::SoftGlow && !in.isNull()) {
            const compmath::SoftGlowParams g = compmath::softGlowParams(n.params, f);
            out = compmath::toImage(compmath::softGlow(compmath::toFloat(in), g, s));
        } else if (n.type == nodetypes::LightWrap && !in.isNull()) {
            const QImage bg = input(n, nodeports::Background, depth);
            if (!bg.isNull()) {
                out = compmath::toImage(compmath::lightWrap(compmath::toFloat(in),
                    compmath::toFloat(bg), compmath::lightWrapParams(n.params, f), s));
            }
        } else if (n.type == nodetypes::BrightnessContrast && !in.isNull()) {
            const compmath::BrightnessContrastParams b
                = compmath::brightnessContrastParams(n.params, f);
            if (!b.isIdentity())
                out = pointwise(in, [&b](float* px) { compmath::applyBrightnessContrast(b, px); });
        } else if (n.type == nodetypes::AlphaMultiply && !in.isNull()) {
            out = pointwise(in, [](float* px) { compmath::alphaMultiply(px); });
        } else if (n.type == nodetypes::AlphaDivide && !in.isNull()) {
            out = pointwise(in, [](float* px) { compmath::alphaDivide(px); });
        } else if (n.type == nodetypes::ChannelMapper && !in.isNull()) {
            const compmath::ChannelMapperParams c = compmath::channelMapperParams(n.params, f);
            if (!c.isIdentity())
                out = pointwise(in, [&c](float* px) { compmath::applyChannelMapper(c, px); });
        } else if ((n.type == nodetypes::ColorCurves || n.type == nodetypes::HueCurves)
            && !in.isNull()) {
            const compmath::CurvesNodeParams c = n.type == nodetypes::ColorCurves
                ? compmath::colorCurvesParams(n.params)
                : compmath::hueCurvesParams(n.params);
            if (!c.isIdentity())
                out = pointwise(in, [&c](float* px) { compmath::applyCurvesNode(c, px); });
        } else if (n.type == nodetypes::CustomTool && !in.isNull()) {
            out = customTool(n, in, input(n, nodeports::Image2, depth), f);
        } else if (n.type == nodetypes::VectorMotionBlur && !in.isNull()) {
            const QImage map = input(n, nodeports::Map, depth);
            if (!map.isNull()) {
                out = compmath::toImage(compmath::vectorMotionBlur(compmath::toFloat(in),
                    compmath::toFloat(map), compmath::vectorBlurParams(n.params, f), s));
            }
        } else if (n.type == nodetypes::Puppet && !in.isNull()) {
            const compmath::PuppetWarp warp
                = compmath::puppetWarp(n.params, double(f), QSizeF(m_ev.frame));
            if (!warp.isIdentity())
                out = puppet::drawDeformed(in, warp.deformer->mesh(), warp.deformed, s, s);
        } else if (n.type == nodetypes::GridWarp && !in.isNull()) {
            out = compmath::toImage(compmath::gridWarp(compmath::toFloat(in),
                compmath::gridWarpParams(n.params, f, s, in.width(), in.height())));
        } else if ((n.type == nodetypes::Displace || n.type == nodetypes::VectorDistort)
            && !in.isNull()) {
            const QImage map = input(n, nodeports::Map, depth);
            if (!map.isNull()) {
                out = compmath::toImage(n.type == nodetypes::Displace
                        ? compmath::displace(compmath::toFloat(in), compmath::toFloat(map),
                              compmath::displaceParams(n.params, f), s)
                        : compmath::vectorDistort(compmath::toFloat(in), compmath::toFloat(map),
                              compmath::vectorDistortParams(n.params, f), s));
            }
        } else if (!d->effectId.isEmpty() && !in.isNull()) {
            if (fxmath::isPointEffect(d->effectId)) {
                out = in.copy();
                fxmath::applyPointEffect(d->effectId, n.params, f, out, m_ev.fps);
            } else {
                warn(n.type);
            }
        }
        if (out.isNull())
            return in; // identity or not available: the main input passes through
        if (commonPass)
            return commonImage(cp, in, out, mask);
        if (!mask.isNull() && !maskDone)
            out = mixImages(in, out, mask, 1.0f, size);
        return out;
    }

    /// The picture a Loader node shows at comp frame @p f: its clip frame, fitted into the frame.
    QImage loaderImage(const CompNode& n, int64_t f)
    {
        return CompLoader::picture(n.params, f, m_ev.size, m_ev.frame);
    }

    /// The input of time node @p n evaluated at comp frame @p frame (its own pass, own cache).
    QImage inputAt(const CompNode& n, int64_t frame, int depth)
    {
        const NodeLink* link = compops::mainInputLink(n);
        if (!link || link->outputIndex != 0)
            return {};
        CpuCompEval sub = m_ev;
        sub.compFrame = frame;
        Evaluator inner(sub);
        return normalized(inner.eval(link->nodeId, depth + 1), m_ev.size);
    }

    /// Time Speed and Time Stretcher: the input at the mapped time, or a blend of its two frames.
    QImage timeNode(const CompNode& n, int depth)
    {
        const int64_t f = m_ev.compFrame;
        const double time = n.type == nodetypes::TimeSpeed ? timemath::speedSourceTime(n.params, f)
                                                           : timemath::stretchSourceTime(n.params, f);
        const timemath::Taps t = timemath::taps(time, timemath::blends(n.params));
        const QImage a = inputAt(n, t.from, depth);
        if (t.single() || t.to == t.from)
            return a;
        const QImage b = inputAt(n, t.to, depth);
        return mixImages(a, b, QImage(), float(t.blend), m_ev.size);
    }

    /// The Common Controls on @p res (the node's result) against @p in (its main input).
    QImage commonImage(const compmath::CommonParams& cp, const QImage& in, const QImage& res,
        const QImage& mask)
    {
        const QSize size = m_ev.size;
        QImage out = blank(size);
        for (int y = 0; y < size.height(); ++y) {
            const QRgb* pi
                = in.isNull() ? nullptr : reinterpret_cast<const QRgb*>(in.constScanLine(y));
            const QRgb* pr = reinterpret_cast<const QRgb*>(res.constScanLine(y));
            const QRgb* pm
                = mask.isNull() ? nullptr : reinterpret_cast<const QRgb*>(mask.constScanLine(y));
            QRgb* po = reinterpret_cast<QRgb*>(out.scanLine(y));
            for (int x = 0; x < size.width(); ++x) {
                float ci[4] = {0, 0, 0, 0}, cr[4], o[4];
                if (pi)
                    unpack(pi[x], ci);
                unpack(pr[x], cr);
                const float m = pm ? qAlpha(pm[x]) / 255.0f : 0.0f;
                compmath::applyCommon(cp, ci, cr, pm ? &m : nullptr, o);
                po[x] = pack(o);
            }
        }
        return out;
    }

    /// Foreground over background. @p fgOverride (a Tracker's Foreground, spec 263) replaces the
    /// Merge node's own foreground transform.
    QImage merge(const CompNode& n, const QImage& bg, const QImage& fg, const QImage& mask,
        const QTransform* fgOverride = nullptr)
    {
        if (fg.isNull())
            return bg;
        const QSize size = m_ev.size;
        const int64_t f = m_ev.compFrame;
        const QTransform fgMatrix
            = fgOverride ? *fgOverride : compmath::mergeForegroundMatrix(n.params, f, m_ev.frame);
        const compmath::Resampling rs
            = fgOverride ? compmath::Resampling() : compmath::resampling(n.params);
        QImage moved = blank(size);
        const compmath::MotionBlurSamples mb = fgOverride
            ? compmath::MotionBlurSamples()
            : compmath::motionBlurSamples(n, double(f));
        if (!mb.empty()) {
            std::vector<QImage> shots;
            for (double o : mb.offsets)
                shots.push_back(resample(fg,
                    compmath::mergeForegroundMatrix(n.params, double(f) + o, m_ev.frame),
                    m_ev.frame, rs));
            moved = weightedMean(shots, mb.weights);
        } else if (!rs.isDefault()) {
            moved = resample(fg, fgMatrix, m_ev.frame, rs);
        } else {
            QPainter p(&moved);
            p.setRenderHint(QPainter::SmoothPixmapTransform);
            p.setRenderHint(QPainter::Antialiasing);
            p.setTransform(inImagePixels(fgMatrix, m_ev.scale));
            p.drawImage(0, 0, fg);
        }
        const compmath::MergeParams mp = compmath::mergeParams(n.params, f);
        QImage out = blank(size);
        for (int y = 0; y < size.height(); ++y) {
            const QRgb* pb
                = bg.isNull() ? nullptr : reinterpret_cast<const QRgb*>(bg.constScanLine(y));
            const QRgb* pf = reinterpret_cast<const QRgb*>(moved.constScanLine(y));
            const QRgb* pm
                = mask.isNull() ? nullptr : reinterpret_cast<const QRgb*>(mask.constScanLine(y));
            QRgb* po = reinterpret_cast<QRgb*>(out.scanLine(y));
            for (int x = 0; x < size.width(); ++x) {
                float b[4] = {0, 0, 0, 0}, s[4], o[4];
                if (pb)
                    unpack(pb[x], b);
                unpack(pf[x], s);
                compmath::mergePixel(mp, b, s, o);
                if (pm) {
                    const float t = qAlpha(pm[x]) / 255.0f;
                    for (int i = 0; i < 4; ++i)
                        o[i] = b[i] + (o[i] - b[i]) * t;
                }
                po[x] = pack(o);
            }
        }
        return out;
    }

    QImage noise(const CompNode& n)
    {
        const compmath::NoiseParams np
            = compmath::noiseParams(n.params, m_ev.compFrame, m_ev.frame, m_ev.fps);
        const QSize size = m_ev.size;
        QImage out(size, QImage::Format_ARGB32_Premultiplied);
        for (int y = 0; y < size.height(); ++y) {
            QRgb* po = reinterpret_cast<QRgb*>(out.scanLine(y));
            const double ty = (y + 0.5) / m_ev.scale;
            for (int x = 0; x < size.width(); ++x) {
                const float v = compmath::noiseAt(np, (x + 0.5) / m_ev.scale, ty, m_ev.frame);
                float c[4];
                for (int i = 0; i < 4; ++i)
                    c[i] = np.color1[size_t(i)] + (np.color2[size_t(i)] - np.color1[size_t(i)]) * v;
                po[x] = pack(c);
            }
        }
        return out;
    }

    /// The Custom Tool (spec 124): the formulas of the node for every pixel of @p in.
    QImage customTool(const CompNode& n, const QImage& in, const QImage& second, int64_t f)
    {
        const compmath::CustomToolParams c = compmath::customToolParams(n.params, f);
        if (c.isIdentity())
            return {};
        QImage out = in.copy();
        const double w = m_ev.frame.width(), h = m_ev.frame.height();
        for (int y = 0; y < out.height(); ++y) {
            QRgb* p = reinterpret_cast<QRgb*>(out.scanLine(y));
            const QRgb* p2 = second.isNull()
                ? nullptr
                : reinterpret_cast<const QRgb*>(second.constScanLine(y));
            const double fy = 1.0 - (y + 0.5) / out.height();
            for (int x = 0; x < out.width(); ++x) {
                float a[4], b[4] = {0, 0, 0, 0}, r[4];
                unpack(p[x], a);
                if (a[3] > 0) {
                    for (int i = 0; i < 3; ++i)
                        a[i] /= a[3];
                }
                if (p2) {
                    unpack(p2[x], b);
                    if (b[3] > 0) {
                        for (int i = 0; i < 3; ++i)
                            b[i] /= b[3];
                    }
                }
                compmath::customToolPixel(
                    c, double(f), (x + 0.5) / out.width(), fy, w, h, a, b, r);
                for (int i = 0; i < 3; ++i)
                    r[i] = std::clamp(r[i], 0.0f, 1.0f) * r[3];
                p[x] = pack(r);
            }
        }
        return out;
    }

    /// Mask nodes: the shape filled white, softened by the Soft Edge (a Gaussian of the coverage,
    /// sigma = feather / 3.76 as in GlMasks), inverted / faded by Level, united with the mask input.
    /// The GPU draws rectangle and ellipse edges as an analytic smoothstep; the Gaussian here
    /// has the same slope at the edge, so they agree to a few levels.
    QImage maskImage(const CompNode& n, const QImage& in)
    {
        const QSize size = m_ev.size;
        const MaskData m = compmath::maskOf(n, m_ev.compFrame, m_ev.frame);
        QImage out = blank(size);
        if (n.type == nodetypes::MagicMask) {
            out = compmath::magicMaskImage(n, m_ev.compFrame, size, m_ev.frame, m_ev.scale)
                      .convertToFormat(out.format());
        } else if (m.isRenderable()) {
            QImage cov = blank(size);
            {
                QPainter p(&cov);
                p.setRenderHint(QPainter::Antialiasing);
                p.setTransform(
                    QTransform::fromTranslate(m_ev.frame.width() / 2, m_ev.frame.height() / 2)
                    * QTransform::fromScale(m_ev.scale, m_ev.scale));
                p.fillPath(maskOutline(m, m_ev.compFrame), Qt::white);
            }
            const double feather = (std::max(0.0, m.value(maskkeys::FeatherIn, 0))
                                       + std::max(0.0, m.value(maskkeys::FeatherOut, 0)))
                * m_ev.scale;
            if (feather > 0.0) {
                const double sigma = std::max(0.5, feather / 3.76);
                cov = compmath::toImage(compmath::gaussian(compmath::toFloat(cov), sigma, sigma));
            }
            const float opacity
                = float(std::clamp(m.value(maskkeys::Opacity, 0) / 100.0, 0.0, 1.0));
            for (int y = 0; y < size.height(); ++y) {
                const QRgb* pc = reinterpret_cast<const QRgb*>(cov.constScanLine(y));
                QRgb* po = reinterpret_cast<QRgb*>(out.scanLine(y));
                for (int x = 0; x < size.width(); ++x) {
                    float a = qAlpha(pc[x]) / 255.0f;
                    if (m.invert)
                        a = 1.0f - a;
                    const float v = a * opacity;
                    const float c4[4] = {v, v, v, v};
                    po[x] = pack(c4);
                }
            }
        }
        if (!in.isNull()) {
            // The mask plugged in joins this one by the Paint Mode (Merge: the union).
            const int mode
                = std::max(0, paintmodes::index(n.params.staticValue(k::PaintMode).toString()));
            for (int y = 0; y < size.height(); ++y) {
                const QRgb* pi = reinterpret_cast<const QRgb*>(in.constScanLine(y));
                QRgb* po = reinterpret_cast<QRgb*>(out.scanLine(y));
                for (int x = 0; x < size.width(); ++x) {
                    float cm[4], ci[4], o[4];
                    unpack(po[x], cm);
                    unpack(pi[x], ci);
                    for (int i = 0; i < 4; ++i)
                        o[i] = compmath::paintMask(mode, ci[i], cm[i]);
                    po[x] = pack(o);
                }
            }
        }
        return out;
    }

    const CpuCompEval& m_ev;
    quint64 m_root = 0; ///< the node the caller asked for
    QHash<quint64, QImage> m_done;
};

} // namespace

QImage evaluateCompositionCpu(const CpuCompEval& ev, quint64 nodeId)
{
    if (!ev.comp || ev.size.isEmpty())
        return blank(ev.size.expandedTo(QSize(1, 1)));
    Evaluator e(ev, nodeId);
    QImage out = normalized(e.eval(nodeId, 0), ev.size);
    return out.isNull() ? blank(ev.size) : out;
}

void blendLayerInto(QImage& background, const QImage& layer, int mode)
{
    if (layer.isNull() || layer.size() != background.size())
        return;
    for (int y = 0; y < background.height(); ++y) {
        QRgb* pb = reinterpret_cast<QRgb*>(background.scanLine(y));
        const QRgb* pl = reinterpret_cast<const QRgb*>(layer.constScanLine(y));
        for (int x = 0; x < background.width(); ++x) {
            if (qAlpha(pl[x]) == 0)
                continue; // nothing over this pixel
            float b[4], s[4], o[4];
            unpack(pb[x], b);
            unpack(pl[x], s);
            compmath::blendPremultiplied(mode, b, s, o);
            pb[x] = pack(o);
        }
    }
}

} // namespace kk::render
