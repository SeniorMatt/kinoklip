// SPDX-License-Identifier: GPL-3.0-or-later
// CompScene3D implementation (spec 130).
#include "render/CompScene3D.h"

#include "core/NodeRegistry.h"
#include "render/CompMath.h"
#include "render/Model3D.h"
#include "render/TextMesh3D.h"
#include "render/TitleRenderer.h"

#include <QColor>
#include <QFont>
#include <QFontMetricsF>
#include <QPainterPath>
#include <QTextStream>
#include <QHash>
#include <QPainter>
#include <QPen>
#include <QSet>
#include <QtConcurrent>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <memory>
#include <numbers>
#include <mutex>
#include <numeric>

namespace kk::render::scene3d {

namespace k = nodekeys;

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr int kMaxDepth = 64; ///< deepest Merge3D nesting followed
constexpr qint64 kBandSamples = 600000; ///< supersampled pixels a rasterizer band holds

double num(const ParamSet& p, const QString& key, int64_t frame, double fallback)
{
    return p.value(key, frame, fallback);
}

QVector3D colorOf(const ParamSet& p, const QString& key, const QColor& fallback)
{
    const QVariant v = p.staticValue(key, fallback);
    const QColor c = v.value<QColor>().isValid() ? v.value<QColor>() : fallback;
    return QVector3D(float(c.redF()), float(c.greenF()), float(c.blueF()));
}

// ---- Geometry helpers ----

void addGrid(Mesh& m, quint32 cols, quint32 rows)
{
    // The vertices of a (cols + 1) x (rows + 1) grid are the last ones added.
    const quint32 base = quint32(m.positions.size()) - (cols + 1) * (rows + 1);
    for (quint32 j = 0; j < rows; ++j) {
        for (quint32 i = 0; i < cols; ++i) {
            const quint32 a = base + j * (cols + 1) + i;
            const quint32 b = a + 1;
            const quint32 c = a + cols + 1;
            const quint32 d = c + 1;
            m.indices << a << b << d << a << d << c;
        }
    }
}

void addFace(Mesh& m, QVector3D normal, QVector3D u, QVector3D v, double size, int n)
{
    for (int j = 0; j <= n; ++j) {
        for (int i = 0; i <= n; ++i) {
            const double fu = double(i) / n, fv = double(j) / n;
            m.positions << normal * float(size / 2) + u * float((fu - 0.5) * size)
                    + v * float((fv - 0.5) * size);
            m.normals << normal;
            m.uvs << QVector2D(float(fu), float(fv));
        }
    }
    addGrid(m, quint32(n), quint32(n));
}

void addCap(Mesh& m, double y, double radius, int seg)
{
    // A fan: a centre vertex and a ring, facing up for y > 0 and down otherwise.
    const float ny = y > 0 ? 1.0f : -1.0f;
    const quint32 centre = quint32(m.positions.size());
    m.positions << QVector3D(0, float(y), 0);
    m.normals << QVector3D(0, ny, 0);
    m.uvs << QVector2D(0.5f, 0.5f);
    for (int i = 0; i <= seg; ++i) {
        const double a = 2 * kPi * i / seg;
        const float x = float(std::sin(a) * radius), z = float(std::cos(a) * radius);
        m.positions << QVector3D(x, float(y), z);
        m.normals << QVector3D(0, ny, 0);
        const double span = std::max(radius * 2, 1e-9);
        m.uvs << QVector2D(float(0.5 + x / span), float(0.5 - z / span));
    }
    for (int i = 0; i < seg; ++i)
        m.indices << centre << centre + 1 + quint32(i) << centre + 2 + quint32(i);
}

Mesh makeSphere(double size, int seg, int rings)
{
    Mesh m;
    const double r = size / 2;
    for (int j = 0; j <= rings; ++j) {
        const double theta = kPi * j / rings;
        for (int i = 0; i <= seg; ++i) {
            const double phi = 2 * kPi * i / seg;
            const QVector3D n(float(std::sin(theta) * std::sin(phi)), float(std::cos(theta)),
                float(std::sin(theta) * std::cos(phi)));
            m.positions << n * float(r);
            m.normals << n;
            m.uvs << QVector2D(float(double(i) / seg), float(1.0 - double(j) / rings));
        }
    }
    addGrid(m, quint32(seg), quint32(rings));
    return m;
}

/// A cylinder (@p cone false) or a cone (apex at the top) along Y, @p size across and high.
Mesh makeRound(double size, int seg, int rings, bool cone)
{
    Mesh m;
    const double r = size / 2, h = size;
    for (int j = 0; j <= rings; ++j) {
        const double t = double(j) / rings;
        const double y = (t - 0.5) * h;
        const double rad = cone ? r * (1 - t) : r;
        for (int i = 0; i <= seg; ++i) {
            const double phi = 2 * kPi * i / seg;
            const float s = float(std::sin(phi)), c = float(std::cos(phi));
            m.positions << QVector3D(float(rad) * s, float(y), float(rad) * c);
            m.normals << (cone ? QVector3D(s * float(h), float(r), c * float(h)).normalized()
                               : QVector3D(s, 0, c));
            m.uvs << QVector2D(float(double(i) / seg), float(t));
        }
    }
    addGrid(m, quint32(seg), quint32(rings));
    addCap(m, -h / 2, r, seg);
    if (!cone)
        addCap(m, h / 2, r, seg);
    return m;
}

// ---- Scene building ----

struct BuildCtx
{
    const Composition& comp;
    int64_t frame;
    QSize size;
    QSizeF frameSize;
    double scale;
    double fps;
    Scene scene;
};

void collect(BuildCtx& cx, quint64 id, const QMatrix4x4& parent, int depth);

/// Most triangles copies may add up to; the software rasterizer is far too slow beyond.
constexpr qint64 kMaxCopiedTriangles = 2000000;

void duplicate(BuildCtx& cx, const CompNode& n, const QMatrix4x4& matrix, int depth)
{
    const NodeLink link = n.inputs.value(nodeports::Scene1);
    if (!link.isConnected() || link.outputIndex != 0)
        return;
    BuildCtx one {cx.comp, cx.frame, cx.size, cx.frameSize, cx.scale, cx.fps, {}};
    collect(one, link.nodeId, QMatrix4x4(), depth + 1);
    qint64 triangles = 0;
    for (const Mesh& m : std::as_const(one.scene.meshes))
        triangles += m.indices.size() / 3;
    int copies = std::clamp(int(std::lround(num(n.params, k::Copies3D, cx.frame, 3))), 1, 200);
    if (triangles > 0)
        copies = int(std::clamp<qint64>(kMaxCopiedTriangles / triangles, 1, copies));
    const auto v = [&](const QString& key, double fallback = 0) {
        return float(num(n.params, key, cx.frame, fallback));
    };
    for (int i = 0; i < copies; ++i) {
        QMatrix4x4 step;
        step.translate(i * v(k::OffsetX, 1), i * v(k::OffsetY), i * v(k::OffsetZ));
        step.rotate(i * v(k::StepRotateZ), 0, 0, 1);
        step.rotate(i * v(k::StepRotateY), 0, 1, 0);
        step.rotate(i * v(k::StepRotateX), 1, 0, 0);
        step.scale(std::pow(std::max(0.01f, v(k::StepScale, 1)), float(i)));
        const QMatrix4x4 at = matrix * step;
        for (Mesh m : std::as_const(one.scene.meshes)) {
            m.model = at * m.model;
            cx.scene.meshes << m;
        }
        for (Light l : std::as_const(one.scene.lights)) {
            l.model = at * l.model;
            cx.scene.lights << l;
        }
        for (Cloud c : std::as_const(one.scene.clouds)) {
            c.model = at * c.model;
            cx.scene.clouds << c;
        }
        if (i == 0) {
            for (Camera c : std::as_const(one.scene.cameras)) {
                c.model = at * c.model;
                cx.scene.cameras << c;
            }
            cx.scene.errors << one.scene.errors;
        }
    }
}

void collectInputs(BuildCtx& cx, const CompNode& n, const QMatrix4x4& matrix, int depth)
{
    for (const QString& port : {nodeports::Scene1, nodeports::Scene2, nodeports::Scene3,
             nodeports::Scene4}) {
        const auto it = n.inputs.constFind(port);
        if (it != n.inputs.constEnd() && it->isConnected() && it->outputIndex == 0)
            collect(cx, it->nodeId, matrix, depth + 1);
    }
}

Material materialOf(const ParamSet& p, int64_t frame, bool withColor)
{
    Material m;
    if (withColor)
        m.color = colorOf(p, k::Color, QColor(Qt::white));
    m.opacity = float(std::clamp(num(p, k::Opacity, frame, 1.0), 0.0, 1.0));
    m.specular = float(std::clamp(num(p, k::Specular, frame, 0.0), 0.0, 1.0));
    m.shininess = float(std::clamp(num(p, k::Shininess, frame, 32.0), 1.0, 256.0));
    m.pbr = p.staticValue(k::MaterialType, materials3d::Basic).toString() == materials3d::Standard;
    m.metallic = float(std::clamp(num(p, k::Metalness, frame, 0.0), 0.0, 1.0));
    m.roughness = float(std::clamp(num(p, k::Roughness, frame, 0.5), 0.04, 1.0));
    const double glow = std::clamp(num(p, k::Emission, frame, 0.0), 0.0, 10.0);
    if (glow > 0)
        m.emission = colorOf(p, k::EmissionColor, QColor(Qt::white)) * float(glow);
    return m;
}

// ---- Extruded text ----

/// The outline of a Text3D's letters in pixels of the canvas (y down), laid out like the Text
/// node's plain block: lines of the style's font, aligned, the block centred on the canvas.
QPainterPath textOutline(const TitleStyle& s)
{
    QPainterPath path;
    path.setFillRule(Qt::WindingFill);
    QFont font(s.font);
    const double pixelSize = s.size * s.scale;
    font.setPixelSize(std::max(1, int(std::lround(pixelSize))));
    font.setBold(s.bold);
    font.setItalic(s.italic);
    font.setLetterSpacing(QFont::PercentageSpacing, std::max(1.0, 100.0 + s.tracking));
    font.setHintingPreference(QFont::PreferNoHinting);
    const QFontMetricsF fm(font);
    const QStringList lines = s.text.split(QLatin1Char('\n'));
    const double lineStep = fm.lineSpacing() * s.lineSpacing / 100.0;
    double blockWidth = 0;
    for (const QString& line : lines)
        blockWidth = std::max(blockWidth, fm.horizontalAdvance(line));
    const double blockHeight = fm.ascent() + fm.descent() + (lines.size() - 1) * lineStep;
    const double left = s.canvas.width() * 0.5 - blockWidth * 0.5;
    const double top = s.canvas.height() * 0.5 - blockHeight * 0.5;
    for (int i = 0; i < lines.size(); ++i) {
        const double w = fm.horizontalAdvance(lines[i]);
        const double x = s.align == 0 ? 0.0 : s.align == 2 ? blockWidth - w : (blockWidth - w) * 0.5;
        const double baseline = top + fm.ascent() + i * lineStep;
        path.addPath(textDecorations(fm, left + x, baseline, w, s.underline, s.strikethrough));
        path.addText(left + x, baseline, font, lines[i]);
    }
    if (s.rotation != 0.0) {
        QTransform turn;
        turn.translate(left + blockWidth / 2, top + blockHeight / 2);
        turn.rotate(s.rotation);
        turn.translate(-(left + blockWidth / 2), -(top + blockHeight / 2));
        path = turn.map(path);
    }
    return path;
}

TextExtrusion extrusionOf(const ParamSet& p, int64_t frame)
{
    TextExtrusion e;
    e.depth = std::max(0.0, num(p, k::ExtrudeDepth, frame, 0.0));
    e.bevelDepth = std::clamp(num(p, k::BevelDepth, frame, 0.01), 0.0, e.depth / 2);
    e.bevelWidth = std::max(0.0, num(p, k::BevelWidth, frame, 0.01));
    e.style = p.staticValue(k::BevelStyle, bevelstyles::Smooth).toString() == bevelstyles::Flat
        ? BevelStyle::Flat
        : BevelStyle::Smooth;
    e.segments = std::clamp(int(std::lround(num(p, k::BevelSegments, frame, 4))), 1, 16);
    return e;
}

/// The mesh of extruded text, cached: a title that only moves or changes colour is built once.
ExtrudedText cachedExtrusion(const TitleStyle& style, const TextExtrusion& e)
{
    static std::mutex lock;
    static QList<QPair<QString, ExtrudedText>> cache;
    QString key;
    QTextStream(&key) << style.text << '|' << style.font << '|' << style.bold << style.italic
                      << style.underline << style.strikethrough << '|' << style.size << '|'
                      << style.scale << '|' << style.tracking << '|' << style.lineSpacing << '|'
                      << style.align << '|' << style.rotation << '|' << style.canvas.width() << 'x'
                      << style.canvas.height() << '|' << e.depth << '|' << e.bevelDepth << '|'
                      << e.bevelWidth << '|' << int(e.style) << '|' << e.segments << '|'
                      << currentFontGeneration();
    {
        const std::lock_guard<std::mutex> g(lock);
        for (const auto& entry : std::as_const(cache))
            if (entry.first == key)
                return entry.second;
    }
    // Pixels of the canvas (y down) -> scene units, the canvas one unit wide.
    const double w = std::max(1, style.canvas.width());
    QTransform toScene;
    toScene.translate(-0.5, 0.5 * style.canvas.height() / w);
    toScene.scale(1.0 / w, -1.0 / w);
    ExtrudedText mesh = extrudeText(textOutline(style), toScene, e);
    const std::lock_guard<std::mutex> g(lock);
    cache.prepend({key, mesh});
    while (cache.size() > 6)
        cache.removeLast();
    return mesh;
}

void addExtrudedText(BuildCtx& cx, const CompNode& n, const TitleStyle& style, const QPointF& offset,
    const QMatrix4x4& parent, const TextExtrusion& e)
{
    ExtrudedText t = cachedExtrusion(style, e);
    if (t.isEmpty())
        return;
    const double W = std::max(1, cx.size.width());
    QMatrix4x4 model = parent * transformMatrix(n.params, cx.frame);
    model.translate(float(offset.x() / W), float(-offset.y() / W), 0);
    const ParamSet& p = n.params;
    const bool separate = p.staticValue(k::SeparateColors, false).toBool();
    const Material base = materialOf(p, cx.frame, true);
    const auto add = [&](Mesh m, const QString& colorKey) {
        if (m.positions.isEmpty())
            return;
        m.model = model;
        m.node = n.id;
        m.material = base;
        if (separate)
            m.material.color = colorOf(p, colorKey, QColor(Qt::white));
        cx.scene.meshes << m;
    };
    add(std::move(t.front), k::Color);
    add(std::move(t.bevel), k::BevelColor);
    add(std::move(t.side), k::SideColor);
    add(std::move(t.back), k::BackColor);
}

void addModel(BuildCtx& cx, const CompNode& n, const QMatrix4x4& parent)
{
    const QString path = n.params.staticValue(k::ModelPath).toString();
    if (path.isEmpty())
        return;
    const std::shared_ptr<const model3d::Model> model = model3d::load(path);
    if (!model->error.isEmpty()) {
        cx.scene.errors << n.name + QStringLiteral(": ") + model->error;
        return;
    }
    for (const QString& warning : model->warnings.mid(0, 4))
        cx.scene.errors << n.name + QStringLiteral(": ") + warning;
    QMatrix4x4 matrix = parent * transformMatrix(n.params, cx.frame);
    if (n.params.staticValue(k::FitModel, true).toBool()) {
        const QVector3D size = model->max - model->min;
        const float longest = std::max({size.x(), size.y(), size.z(), 1e-9f});
        matrix.scale(1.0f / longest);
        matrix.translate(-(model->min + model->max) * 0.5f);
    }
    const bool animate = n.params.staticValue(k::PlayAnimation, true).toBool()
        && !model->animations.isEmpty();
    int animation = -1;
    double seconds = 0;
    const bool loop = n.params.staticValue(k::LoopAnimation, true).toBool();
    if (animate) {
        animation = std::clamp(int(std::lround(num(n.params, k::AnimationNumber, cx.frame, 1.0))) - 1,
            0, int(model->animations.size()) - 1);
        const double speed
            = std::clamp(num(n.params, k::AnimationSpeed, 0, 1.0), -100.0, 100.0);
        seconds = (double(cx.frame) * speed + num(n.params, k::AnimationOffset, cx.frame, 0.0))
            / cx.fps;
        // Backwards without repeating starts at the end.
        if (speed < 0 && !loop)
            seconds += model->animations[animation].duration;
    }
    const float opacity = float(std::clamp(num(n.params, k::Opacity, cx.frame, 1.0), 0.0, 1.0));
    const auto meshes = model3d::meshesAt(model, animation, seconds, loop);
    for (Mesh m : *meshes) { // the arrays and pictures are shared, not copied
        m.model = matrix * m.model;
        m.material.opacity *= opacity;
        m.node = n.id;
        cx.scene.meshes << m;
    }
}

void collect(BuildCtx& cx, quint64 id, const QMatrix4x4& parent, int depth)
{
    const CompNode* n = cx.comp.node(id);
    if (!n || depth > kMaxDepth)
        return;
    const int64_t f = cx.frame;
    if (!n->enabled) {
        // A disabled node passes its first scene through (nothing for a node that has none).
        if (n->type == nodetypes::Merge3D || n->type == nodetypes::Duplicate3D) {
            const auto it = n->inputs.constFind(nodeports::Scene1);
            if (it != n->inputs.constEnd() && it->isConnected())
                collect(cx, it->nodeId, parent, depth + 1);
        }
        return;
    }
    if (n->type == nodetypes::Merge3D) {
        collectInputs(cx, *n, parent * transformMatrix(n->params, f), depth);
    } else if (n->type == nodetypes::Duplicate3D) {
        duplicate(cx, *n, parent * transformMatrix(n->params, f), depth);
    } else if (n->type == nodetypes::ImagePlane3D) {
        if (!n->inputs.value(nodeports::Texture).isConnected())
            return; // no picture: nothing to show
        const double w = std::max(1e-6, num(n->params, k::Size, f, 1.0));
        const double aspect = cx.size.width() > 0 ? double(cx.size.height()) / cx.size.width() : 1.0;
        Mesh m = makePlane(w, w * aspect);
        m.model = parent * transformMatrix(n->params, f);
        m.material = materialOf(n->params, f, false);
        m.textureNode = n->id;
        m.textured = true;
        m.node = n->id;
        cx.scene.meshes << m;
    } else if (n->type == nodetypes::Shape3D) {
        Mesh m = makeShape(n->params.staticValue(k::Shape, shapes3d::Cube).toString(),
            std::max(1e-6, num(n->params, k::Size, f, 1.0)),
            int(std::lround(num(n->params, k::Subdivisions, f, 16))),
            int(std::lround(num(n->params, k::SubdivisionsHeight, f, 16))),
            num(n->params, k::Thickness, f, 0.25));
        m.model = parent * transformMatrix(n->params, f);
        m.material = materialOf(n->params, f, true);
        if (n->inputs.value(nodeports::Texture).isConnected()) {
            m.textureNode = n->id;
            m.textured = true;
        }
        if (n->inputs.value(nodeports::RoughnessMap).isConnected())
            m.roughnessNode = textureKey(n->id, RoughnessSlot);
        if (n->inputs.value(nodeports::NormalMap).isConnected())
            m.normalNode = textureKey(n->id, NormalSlot);
        m.node = n->id;
        cx.scene.meshes << m;
    } else if (n->type == nodetypes::Text3D) {
        QPointF offset;
        const TitleStyle style = compmath::textStyle(
            n->params, f, cx.size, cx.scale, cx.frameSize, &offset, nullptr);
        if (style.text.isEmpty())
            return;
        const TextExtrusion extrusion = extrusionOf(n->params, f);
        if (extrusion.depth > 0) {
            addExtrudedText(cx, *n, style, offset, parent, extrusion);
            return;
        }
        const TitleImage t = renderTitle(style);
        if (t.image.isNull())
            return;
        QImage canvas(cx.size, QImage::Format_ARGB32_Premultiplied);
        canvas.fill(Qt::transparent);
        {
            QPainter p(&canvas);
            p.setRenderHint(QPainter::SmoothPixmapTransform);
            p.drawImage(t.rect.translated(offset), t.image);
        }
        const double aspect = cx.size.width() > 0 ? double(cx.size.height()) / cx.size.width() : 1.0;
        Mesh m = makePlane(1.0, aspect);
        m.model = parent * transformMatrix(n->params, f);
        m.material = materialOf(n->params, f, false);
        m.image = canvas;
        m.textured = true;
        m.node = n->id;
        cx.scene.meshes << m;
    } else if (n->type == nodetypes::PointCloud3D) {
        Cloud cloud;
        cloud.model = parent * transformMatrix(n->params, f);
        cloud.size = float(std::clamp(num(n->params, k::PointSize, f, 4.0), 1.0, 20.0));
        const QStringList parts = n->params.staticValue(k::Points).toString().split(
            QLatin1Char(';'), Qt::SkipEmptyParts);
        for (const QString& part : parts) {
            const QStringList xyz = part.split(QLatin1Char(' '));
            if (xyz.size() == 3)
                cloud.points << QVector3D(xyz[0].toFloat(), xyz[1].toFloat(), xyz[2].toFloat());
        }
        cx.scene.clouds << cloud;
    } else if (n->type == nodetypes::Model3D) {
        addModel(cx, *n, parent);
    } else if (n->type == nodetypes::Camera3D) {
        cx.scene.cameras << cameraOf(*n, f, parent);
        cx.scene.cameras.last().node = n->id;
    } else if (n->type == nodetypes::AmbientLight || n->type == nodetypes::DirectionalLight
        || n->type == nodetypes::PointLight || n->type == nodetypes::SpotLight) {
        Light l;
        l.type = n->type == nodetypes::AmbientLight ? LightType::Ambient
            : n->type == nodetypes::DirectionalLight ? LightType::Directional
            : n->type == nodetypes::PointLight ? LightType::Point
                                                : LightType::Spot;
        l.color = colorOf(n->params, k::LightColor, QColor(Qt::white));
        l.intensity = float(std::max(0.0, num(n->params, k::Intensity, f,
            l.type == LightType::Ambient ? 0.3 : 1.0)));
        l.coneAngle = float(std::clamp(num(n->params, k::ConeAngle, f, 30.0), 1.0, 89.0));
        l.penumbra = float(std::clamp(num(n->params, k::Penumbra, f, 0.2), 0.0, 1.0));
        l.model = parent * transformMatrix(n->params, f, false);
        l.node = n->id;
        if (l.type != LightType::Ambient) {
            l.shadows = n->params.staticValue(k::Shadows, false).toBool();
            l.softness = float(std::clamp(num(n->params, k::ShadowSoftness, f, 0.3), 0.0, 1.0));
            const int size
                = n->params.staticValue(k::ShadowMapSize, QStringLiteral("1024")).toString().toInt();
            l.shadowSize = std::clamp(size, 256, 2048);
        }
        cx.scene.lights << l;
    }
}

// ---- Rasterizer ----

struct Vtx
{
    QVector4D clip;
    QVector3D world;
    QVector3D normal;
    QVector2D uv;
};

struct Tri
{
    Vtx v[3];
    int mesh = 0;
    float depth = 0; ///< distance along the view axis of the nearest corner (sort key)
};

Vtx mixVtx(const Vtx& a, const Vtx& b, float t)
{
    Vtx r;
    r.clip = a.clip + (b.clip - a.clip) * t;
    r.world = a.world + (b.world - a.world) * t;
    r.normal = a.normal + (b.normal - a.normal) * t;
    r.uv = a.uv + (b.uv - a.uv) * t;
    return r;
}

/// One triangle clipped to the near plane (z >= -w): 0, 1 or 2 triangles into @p out.
void clipNear(const Tri& in, QVector<Tri>& out)
{
    std::array<Vtx, 4> poly;
    int count = 0;
    for (int i = 0; i < 3; ++i) {
        const Vtx& a = in.v[i];
        const Vtx& b = in.v[(i + 1) % 3];
        const float da = a.clip.z() + a.clip.w();
        const float db = b.clip.z() + b.clip.w();
        if (da >= 0 && count < 4)
            poly[size_t(count++)] = a;
        if ((da >= 0) != (db >= 0) && count < 4)
            poly[size_t(count++)] = mixVtx(a, b, da / (da - db));
    }
    for (int i = 1; i + 1 < count; ++i) {
        Tri t = in;
        t.v[0] = poly[0];
        t.v[1] = poly[size_t(i)];
        t.v[2] = poly[size_t(i + 1)];
        out << t;
    }
}

/// A texture: premultiplied ARGB32 sampled bilinearly, clamped at the edges.
struct Texture
{
    QImage image;
    int w = 0, h = 0;
    bool repeat = false;

    [[nodiscard]] bool valid() const { return w > 0; }
    void set(const QImage& img)
    {
        image = img.format() == QImage::Format_ARGB32_Premultiplied
            ? img
            : img.convertToFormat(QImage::Format_ARGB32_Premultiplied);
        w = image.width();
        h = image.height();
    }

    void sample(float u, float v, float rgba[4]) const
    {
        if (repeat) {
            u -= std::floor(u);
            v -= std::floor(v);
        }
        const float x = u * float(w) - 0.5f;
        const float y = (1.0f - v) * float(h) - 0.5f;
        const int x0 = int(std::floor(x)), y0 = int(std::floor(y));
        const float fx = x - float(x0), fy = y - float(y0);
        rgba[0] = rgba[1] = rgba[2] = rgba[3] = 0;
        for (int j = 0; j < 2; ++j) {
            const int yy = std::clamp(y0 + j, 0, h - 1);
            const QRgb* row = reinterpret_cast<const QRgb*>(image.constScanLine(yy));
            for (int i = 0; i < 2; ++i) {
                const int xx = std::clamp(x0 + i, 0, w - 1);
                const float wgt = (i ? fx : 1 - fx) * (j ? fy : 1 - fy);
                const QRgb c = row[xx];
                rgba[0] += wgt * float(qRed(c));
                rgba[1] += wgt * float(qGreen(c));
                rgba[2] += wgt * float(qBlue(c));
                rgba[3] += wgt * float(qAlpha(c));
            }
        }
        for (int c = 0; c < 4; ++c)
            rgba[c] *= 1.0f / 255.0f;
    }
};

struct LightWorld
{
    Light light;
    QVector3D position; ///< Point, Spot
    QVector3D direction; ///< Directional, Spot: the way the light travels (unit)
    float cosOuter = 0, cosInner = 0;
    int shadow = -1; ///< index into Frame::shadows
};

/// The depths one light sees: along its axis, in scene units.
struct ShadowMap
{
    QMatrix4x4 viewProj;
    int size = 0;
    bool ortho = false;
    float nearZ = 0.01f, farZ = 100;
    float texel = 0; ///< scene units per texel (perspective: at distance 1)
    std::shared_ptr<const std::vector<float>> depth;
};

/// One map (Directional, Spot) or the six sides of a cube (Point).
struct Shadow
{
    std::vector<ShadowMap> maps;
    QVector3D position;
    float radius = 0; ///< soft edge, texels
};

struct ScreenVtx
{
    double x, y, z, iw;
    QVector3D world, normal; ///< divided by w
    QVector2D uv; ///< divided by w
};

struct MeshCtx
{
    const Mesh* mesh = nullptr;
    Texture texture;
    bool hasTexture = false;
    Texture roughness, normal, emissive;
};

struct Frame
{
    int width = 0, height = 0; ///< supersampled size
    QVector3D eye;
    const QVector<LightWorld>* lights = nullptr;
    const std::vector<Shadow>* shadows = nullptr;
    bool lit = false;
    bool blinn = false;
};

/// The part of a light that reaches @p P (normal @p N): 0 in shadow, 1 in the open, between
/// in the soft edge.
float shadowAt(const Shadow& s, const QVector3D& P, const QVector3D& N, float facing)
{
    size_t face = 0;
    if (s.maps.size() == 6) {
        const QVector3D d = P - s.position;
        const float x = std::abs(d.x()), y = std::abs(d.y()), z = std::abs(d.z());
        face = x >= y && x >= z ? (d.x() > 0 ? 0 : 1) : y >= z ? (d.y() > 0 ? 2 : 3)
                                                                : (d.z() > 0 ? 4 : 5);
    }
    const ShadowMap& m = s.maps[face];
    const QVector4D at = m.viewProj.map(QVector4D(P, 1));
    const float texel = m.ortho ? m.texel : m.texel * std::max(at.w(), m.nearZ);
    // Looked up a little off the surface (more where the light grazes it), so a lit face does
    // not shade itself.
    const float off = texel * (1.5f + 2.0f * (1.0f - std::min(1.0f, facing))) + texel * s.radius * 0.25f;
    const QVector4D c = m.viewProj.map(QVector4D(P + N * off, 1));
    if (!m.ortho && c.w() <= m.nearZ)
        return 1;
    const float iw = 1.0f / c.w();
    const float x = (c.x() * iw * 0.5f + 0.5f) * float(m.size) - 0.5f;
    const float y = (0.5f - c.y() * iw * 0.5f) * float(m.size) - 0.5f;
    if (x < -0.5f || y < -0.5f || x > float(m.size) - 0.5f || y > float(m.size) - 0.5f)
        return 1;
    const float d = (m.ortho ? (c.z() * 0.5f + 0.5f) * (m.farZ - m.nearZ) + m.nearZ : c.w())
        - texel * 0.5f;
    const float* depth = m.depth->data();
    const int last = m.size - 1;
    // The four texels around a spot, each compared, then mixed: smooth steps between texels.
    const auto lit = [&](float u, float v) {
        const int x0 = int(std::floor(u)), y0 = int(std::floor(v));
        const float fx = u - float(x0), fy = v - float(y0);
        const int xa = std::clamp(x0, 0, last), xb = std::clamp(x0 + 1, 0, last);
        const size_t ya = size_t(std::clamp(y0, 0, last)) * size_t(m.size);
        const size_t yb = size_t(std::clamp(y0 + 1, 0, last)) * size_t(m.size);
        const float a = d <= depth[ya + size_t(xa)] ? 1.f : 0.f;
        const float b = d <= depth[ya + size_t(xb)] ? 1.f : 0.f;
        const float c2 = d <= depth[yb + size_t(xa)] ? 1.f : 0.f;
        const float e = d <= depth[yb + size_t(xb)] ? 1.f : 0.f;
        return (a * (1 - fx) + b * fx) * (1 - fy) + (c2 * (1 - fx) + e * fx) * fy;
    };
    const float r = s.radius;
    if (r < 1)
        return lit(x, y);
    // Far from an edge the corners agree: no need for the other taps.
    const float corners = lit(x - r, y - r) + lit(x + r, y - r) + lit(x - r, y + r) + lit(x + r, y + r);
    if (corners <= 0.001f || corners >= 3.999f)
        return corners / 4;
    float sum = 0;
    for (int j = 0; j < 4; ++j)
        for (int i = 0; i < 4; ++i)
            sum += lit(x + (float(i) / 1.5f - 1) * r, y + (float(j) / 1.5f - 1) * r);
    return sum / 16;
}

/// Where light @p lw reaches @p P from (@p L) and how strongly (cone and shadow), for a surface
/// with normal @p N. False when it does not light it.
bool lightReaches(const Frame& fr, const LightWorld& lw, const QVector3D& P, const QVector3D& N,
    QVector3D& L, float& nl, float& atten)
{
    const Light& l = lw.light;
    atten = 1;
    if (l.type == LightType::Directional) {
        L = -lw.direction;
    } else {
        L = lw.position - P;
        if (L.lengthSquared() < 1e-12f)
            return false;
        L.normalize();
        if (l.type == LightType::Spot) {
            const float cosA = QVector3D::dotProduct(-L, lw.direction);
            const float t = std::clamp(
                (cosA - lw.cosOuter) / std::max(lw.cosInner - lw.cosOuter, 1e-6f), 0.0f, 1.0f);
            atten = t * t * (3 - 2 * t);
        }
    }
    nl = QVector3D::dotProduct(N, L);
    if (nl <= 0 || atten <= 0)
        return false;
    if (lw.shadow >= 0)
        atten *= shadowAt((*fr.shadows)[size_t(lw.shadow)], P, N, nl);
    return atten > 0;
}

float lightFactor(const Frame& fr, const Material& mat, const QVector3D& P, QVector3D N,
    QVector3D rgbOut[2])
{
    // rgbOut[0] receives the diffuse + ambient light, rgbOut[1] the specular highlight.
    const QVector3D V = (fr.eye - P).normalized();
    if (QVector3D::dotProduct(N, V) < 0)
        N = -N;
    QVector3D diffuse(0, 0, 0), specular(0, 0, 0);
    for (const LightWorld& lw : *fr.lights) {
        const Light& l = lw.light;
        const QVector3D lc = l.color * l.intensity;
        if (l.type == LightType::Ambient) {
            diffuse += lc;
            continue;
        }
        QVector3D L;
        float nl = 0, atten = 1;
        if (!lightReaches(fr, lw, P, N, L, nl, atten))
            continue;
        diffuse += lc * (nl * atten);
        if (fr.blinn && mat.specular > 0) {
            const QVector3D H = (L + V).normalized();
            const float nh = std::max(0.0f, QVector3D::dotProduct(N, H));
            specular += lc * (std::pow(nh, mat.shininess) * mat.specular * atten);
        }
    }
    rgbOut[0] = diffuse;
    rgbOut[1] = specular;
    return 1;
}

float toLinear(float v)
{
    return std::pow(std::max(0.0f, v), 2.2f);
}

float toDisplay(float v)
{
    return std::pow(std::clamp(v, 0.0f, 1.0f), 1.0f / 2.2f);
}

/// The standard material: metalness / roughness, GGX highlights, shaded in linear light.
/// @p base is the surface colour (display values, not premultiplied); returns display values.
QVector3D shadeStandard(const Frame& fr, const QVector3D& base, float metallic, float roughness,
    const QVector3D& emission, const QVector3D& P, QVector3D N)
{
    const QVector3D V = (fr.eye - P).normalized();
    if (QVector3D::dotProduct(N, V) < 0)
        N = -N;
    const QVector3D albedo(toLinear(base.x()), toLinear(base.y()), toLinear(base.z()));
    const QVector3D f0 = QVector3D(0.04f, 0.04f, 0.04f) * (1 - metallic) + albedo * metallic;
    const float nv = std::max(1e-4f, QVector3D::dotProduct(N, V));
    const float a2 = roughness * roughness * roughness * roughness;
    const float k = (roughness + 1) * (roughness + 1) / 8;
    QVector3D out = emission;
    for (const LightWorld& lw : *fr.lights) {
        const Light& l = lw.light;
        const QVector3D lc = l.color * l.intensity;
        if (l.type == LightType::Ambient) {
            out += lc * (albedo * (1 - metallic) + f0);
            continue;
        }
        QVector3D L;
        float nl = 0, atten = 1;
        if (!lightReaches(fr, lw, P, N, L, nl, atten))
            continue;
        const QVector3D H = (L + V).normalized();
        const float nh = std::max(0.0f, QVector3D::dotProduct(N, H));
        const float vh = std::max(0.0f, QVector3D::dotProduct(V, H));
        const float denom = nh * nh * (a2 - 1) + 1;
        const float D = a2 / std::max(1e-7f, denom * denom); // times 1 / pi, left out below
        const float G = (nl / (nl * (1 - k) + k)) * (nv / (nv * (1 - k) + k));
        const float fresnel = std::pow(1 - vh, 5.0f);
        const QVector3D F = f0 + (QVector3D(1, 1, 1) - f0) * fresnel;
        const QVector3D diffuse = (QVector3D(1, 1, 1) - F) * albedo * (1 - metallic);
        const QVector3D specular = F * (D * G / (4 * nl * nv));
        out += lc * (diffuse + specular) * (nl * atten);
    }
    return QVector3D(toDisplay(out.x()), toDisplay(out.y()), toDisplay(out.z()));
}

/// A triangle projected to the (supersampled) screen once, shared by all bands: vertices in the
/// winding order the edge functions need, the bounding box in rows / columns, and which edges it
/// owns. Built by prepareTri(); the maths is exactly what each band used to repeat per triangle.
struct ScreenTri
{
    ScreenVtx a, b, c;
    double area = 0;
    bool own0 = false, own1 = false, own2 = false;
    int ya = 0, yb = -1, xa = 0, xb = -1; ///< pixel bounding box (whole picture); empty when ya > yb
    int mesh = 0;
    QVector3D tangent, bitangent; ///< the scene directions of the picture's u and v
};

/// The edge tests and the depth of pixel (x, y) in @p t; false when it is not covered.
inline bool cover(const ScreenTri& t, int x, int y, double& l0, double& l1, double& l2, double& z)
{
    const auto edge = [](const ScreenVtx& a, const ScreenVtx& b, double px, double py) {
        return (px - a.x) * (b.y - a.y) - (py - a.y) * (b.x - a.x);
    };
    const double px = x + 0.5, py = y + 0.5;
    const double e0 = edge(t.b, t.c, px, py);
    const double e1 = edge(t.c, t.a, px, py);
    const double e2 = edge(t.a, t.b, px, py);
    if (e0 < 0 || e1 < 0 || e2 < 0 || (e0 == 0 && !t.own0) || (e1 == 0 && !t.own1)
        || (e2 == 0 && !t.own2))
        return false;
    l0 = e0 / t.area;
    l1 = e1 / t.area;
    l2 = e2 / t.area;
    z = l0 * t.a.z + l1 * t.b.z + l2 * t.c.z;
    return z <= 1.0; // beyond the far plane otherwise
}

ScreenTri prepareTri(const Frame& fr, const Tri& t)
{
    ScreenTri out;
    out.mesh = t.mesh;
    const int W = fr.width;
    ScreenVtx s[3];
    for (int i = 0; i < 3; ++i) {
        const Vtx& v = t.v[i];
        const double iw = 1.0 / double(v.clip.w());
        s[i].x = (double(v.clip.x()) * iw * 0.5 + 0.5) * W;
        s[i].y = (1.0 - (double(v.clip.y()) * iw * 0.5 + 0.5)) * fr.height;
        s[i].z = double(v.clip.z()) * iw;
        s[i].iw = iw;
        s[i].world = v.world * float(iw);
        s[i].normal = v.normal * float(iw);
        s[i].uv = v.uv * float(iw);
    }
    const double minY = std::min({s[0].y, s[1].y, s[2].y});
    const double maxY = std::max({s[0].y, s[1].y, s[2].y});
    const double minX = std::min({s[0].x, s[1].x, s[2].x});
    const double maxX = std::max({s[0].x, s[1].x, s[2].x});
    out.ya = std::max(0, int(std::floor(minY - 0.5)));
    out.yb = std::min(fr.height - 1, int(std::ceil(maxY - 0.5)));
    out.xa = std::max(0, int(std::floor(minX - 0.5)));
    out.xb = std::min(W - 1, int(std::ceil(maxX - 0.5)));
    if (out.ya > out.yb || out.xa > out.xb) {
        out.yb = -1;
        return out;
    }
    const auto edge = [](const ScreenVtx& a, const ScreenVtx& b, double px, double py) {
        return (px - a.x) * (b.y - a.y) - (py - a.y) * (b.x - a.x);
    };
    double area = edge(s[0], s[1], s[2].x, s[2].y);
    if (std::abs(area) < 1e-12) {
        out.yb = -1;
        return out;
    }
    const ScreenVtx* a = &s[0];
    const ScreenVtx* b = &s[1];
    const ScreenVtx* c = &s[2];
    if (area < 0) {
        std::swap(b, c);
        area = -area;
    }
    // Inclusive edges: the top and left ones only (no pixel is drawn twice).
    const auto owns = [](const ScreenVtx& p, const ScreenVtx& q) {
        const double dy = q.y - p.y, dx = q.x - p.x;
        return dy > 0 || (dy == 0 && dx < 0);
    };
    out.own0 = owns(*b, *c);
    out.own1 = owns(*c, *a);
    out.own2 = owns(*a, *b);
    out.a = *a;
    out.b = *b;
    out.c = *c;
    out.area = area;
    return out;
}

/// The columns of row @p y that the triangle can cover: the span where all three edge functions
/// are non-negative (each is linear in x), widened by a whole pixel on both sides so rounding can
/// never exclude a pixel the exact per-pixel test would have drawn. Always inside the bounding
/// box. False when no pixel of the row can be inside. Thin diagonal triangles (letters, bevels)
/// have bounding boxes many times their area; this is what keeps the per-pixel test off them.
bool rowRange(const ScreenTri& t, int y, int& x0, int& x1)
{
    const double py = y + 0.5;
    double lo = double(t.xa) + 0.5, hi = double(t.xb) + 0.5;
    const ScreenVtx* edges[3][2] = {{&t.b, &t.c}, {&t.c, &t.a}, {&t.a, &t.b}};
    for (const auto& e : edges) {
        const ScreenVtx& p = *e[0];
        const ScreenVtx& q = *e[1];
        const double slope = q.y - p.y; // d(edge)/d(px)
        const double dy = py - p.y;
        if (slope == 0.0) {
            if (-dy * (q.x - p.x) < 0)
                return false;
            continue;
        }
        const double root = p.x + dy * (q.x - p.x) / slope;
        if (slope > 0)
            lo = std::max(lo, root - 1.0);
        else
            hi = std::min(hi, root + 1.0);
    }
    x0 = std::max(t.xa, int(std::ceil(lo - 0.5)));
    x1 = std::min(t.xb, int(std::floor(hi - 0.5)));
    return x0 <= x1;
}

/// Draws the triangles of one band (supersampled rows [y0, y1)) into @p color / @p depth. Only
/// the pixel span of each row that some triangle can touch is cleared (and later resolved): the
/// rest of the band is empty, which is what clearing it would have produced.
/// @p span receives, per row, the first and one past the last column that may hold a pixel
/// (first >= last: the row is empty).
void drawBand(const Frame& fr, const std::vector<ScreenTri>& tris, const std::vector<int>& order,
    const QVector<MeshCtx>& meshes, int y0, int y1, std::vector<float>& color,
    std::vector<float>& depth, std::vector<std::pair<int, int>>& span)
{
    const int W = fr.width;
    span.assign(size_t(y1 - y0), {W, 0});
    for (int idx : order) {
        const ScreenTri& t = tris[size_t(idx)];
        const int ya = std::max(y0, t.ya), yb = std::min(y1 - 1, t.yb);
        for (int y = ya; y <= yb; ++y) {
            int rx0 = 0, rx1 = 0;
            if (!rowRange(t, y, rx0, rx1))
                continue;
            auto& sp = span[size_t(y - y0)];
            sp.first = std::min(sp.first, rx0);
            sp.second = std::max(sp.second, rx1 + 1);
        }
    }
    for (int y = y0; y < y1; ++y) {
        const auto& sp = span[size_t(y - y0)];
        if (sp.first >= sp.second)
            continue;
        const size_t row = size_t(y - y0) * size_t(W);
        std::fill(color.begin() + std::ptrdiff_t((row + size_t(sp.first)) * 4),
            color.begin() + std::ptrdiff_t((row + size_t(sp.second)) * 4), 0.0f);
        std::fill(depth.begin() + std::ptrdiff_t(row + size_t(sp.first)),
            depth.begin() + std::ptrdiff_t(row + size_t(sp.second)), 1e30f);
    }
    // Whether every picture element drawn here is fully opaque (opacity 1, no texture): then the
    // result at a pixel is the shading of the nearest triangle alone, whatever the drawing order
    // (the first of equal depths wins, as the depth test below keeps it), so shading is done once
    // per pixel after a depth-only pass instead of once for every triangle that passes the test
    // (text: front, sides and back overlap).
    bool opaque = true;
    for (int idx : order) {
        const MeshCtx& mc = meshes[tris[size_t(idx)].mesh];
        if (mc.hasTexture || mc.mesh->material.opacity < 1.0f) {
            opaque = false;
            break;
        }
    }
    // The colour of a covered pixel; false when it is fully transparent.
    const auto shade = [&fr](const ScreenTri& t, const MeshCtx& mc, double l0, double l1, double l2,
                           float rgb[3], float& alpha) {
        const ScreenVtx* a = &t.a;
        const ScreenVtx* b = &t.b;
        const ScreenVtx* c = &t.c;
        const double iw = l0 * a->iw + l1 * b->iw + l2 * c->iw;
        const float inv = float(1.0 / iw);
        const QVector3D P = (a->world * float(l0) + b->world * float(l1) + c->world * float(l2)) * inv;
        float tex[4] = {1, 1, 1, 1};
        if (mc.hasTexture) {
            const QVector2D uv = (a->uv * float(l0) + b->uv * float(l1) + c->uv * float(l2)) * inv;
            mc.texture.sample(uv.x(), uv.y(), tex);
        }
        const Material& mat = mc.mesh->material;
        const float alphaBase = mat.opacity;
        alpha = tex[3] * alphaBase;
        if (alpha <= 0)
            return false;
        rgb[0] = tex[0] * mat.color.x() * alphaBase;
        rgb[1] = tex[1] * mat.color.y() * alphaBase;
        rgb[2] = tex[2] * mat.color.z() * alphaBase;
        QVector2D uv;
        if (mc.roughness.valid() || mc.normal.valid() || mc.emissive.valid())
            uv = (a->uv * float(l0) + b->uv * float(l1) + c->uv * float(l2)) * inv;
        QVector3D glow = mat.emission;
        if (mc.emissive.valid()) {
            float e[4];
            mc.emissive.sample(uv.x(), uv.y(), e);
            glow *= QVector3D(e[0], e[1], e[2]);
        }
        QVector3D N;
        if (fr.lit) {
            N = ((a->normal * float(l0) + b->normal * float(l1) + c->normal * float(l2)) * inv)
                    .normalized();
            if (mc.normal.valid()) {
                float n[4];
                mc.normal.sample(uv.x(), uv.y(), n);
                const QVector3D T = (t.tangent - N * QVector3D::dotProduct(N, t.tangent)).normalized();
                QVector3D B = QVector3D::crossProduct(N, T);
                if (QVector3D::dotProduct(B, t.bitangent) < 0)
                    B = -B;
                const QVector3D bent = T * (n[0] * 2 - 1) + B * (n[1] * 2 - 1) + N * (n[2] * 2 - 1);
                if (bent.lengthSquared() > 1e-6f)
                    N = bent.normalized();
            }
        }
        if (mat.pbr) {
            float metallic = mat.metallic, roughness = mat.roughness;
            if (mc.roughness.valid()) {
                float m[4];
                mc.roughness.sample(uv.x(), uv.y(), m);
                roughness = std::clamp(roughness * m[1], 0.04f, 1.0f);
                metallic *= m[2];
            }
            const float over = tex[3] > 0 ? 1.0f / tex[3] : 0.0f;
            const QVector3D base(tex[0] * over * mat.color.x(), tex[1] * over * mat.color.y(),
                tex[2] * over * mat.color.z());
            QVector3D out = base;
            if (fr.lit)
                out = shadeStandard(fr, base, metallic, roughness, glow, P, N);
            else
                out += glow;
            rgb[0] = std::min(1.0f, out.x()) * alpha;
            rgb[1] = std::min(1.0f, out.y()) * alpha;
            rgb[2] = std::min(1.0f, out.z()) * alpha;
            return true;
        }
        if (fr.lit) {
            QVector3D lum[2];
            lightFactor(fr, mat, P, N, lum);
            rgb[0] = rgb[0] * lum[0].x() + lum[1].x() * alpha;
            rgb[1] = rgb[1] * lum[0].y() + lum[1].y() * alpha;
            rgb[2] = rgb[2] * lum[0].z() + lum[1].z() * alpha;
        }
        rgb[0] += glow.x() * alpha;
        rgb[1] += glow.y() * alpha;
        rgb[2] += glow.z() * alpha;
        return true;
    };

    if (opaque) {
        std::vector<int> winner(size_t(y1 - y0) * size_t(W));
        for (int y = y0; y < y1; ++y) {
            const auto& sp = span[size_t(y - y0)];
            if (sp.first < sp.second)
                std::fill(winner.begin() + std::ptrdiff_t(size_t(y - y0) * size_t(W) + size_t(sp.first)),
                    winner.begin() + std::ptrdiff_t(size_t(y - y0) * size_t(W) + size_t(sp.second)), -1);
        }
        for (int idx : order) {
            const ScreenTri& t = tris[size_t(idx)];
            const int ya = std::max(y0, t.ya), yb = std::min(y1 - 1, t.yb);
            for (int y = ya; y <= yb; ++y) {
                int rx0 = 0, rx1 = 0;
                if (!rowRange(t, y, rx0, rx1))
                    continue;
                for (int x = rx0; x <= rx1; ++x) {
                    double l0, l1, l2, z;
                    if (!cover(t, x, y, l0, l1, l2, z))
                        continue;
                    const size_t di = size_t(y - y0) * size_t(W) + size_t(x);
                    if (z >= double(depth[di]))
                        continue;
                    depth[di] = float(z);
                    winner[di] = idx;
                }
            }
        }
        for (int y = y0; y < y1; ++y) {
            const auto& sp = span[size_t(y - y0)];
            for (int x = sp.first; x < sp.second; ++x) {
                const size_t di = size_t(y - y0) * size_t(W) + size_t(x);
                if (winner[di] < 0)
                    continue;
                const ScreenTri& t = tris[size_t(winner[di])];
                double l0, l1, l2, z;
                if (!cover(t, x, y, l0, l1, l2, z))
                    continue; // cannot happen: it passed above with the same numbers
                float rgb[3], alpha;
                if (!shade(t, meshes[t.mesh], l0, l1, l2, rgb, alpha))
                    continue;
                float* dst = &color[di * 4];
                const float keep = 1.0f - alpha;
                dst[0] = rgb[0] + dst[0] * keep;
                dst[1] = rgb[1] + dst[1] * keep;
                dst[2] = rgb[2] + dst[2] * keep;
                dst[3] = alpha + dst[3] * keep;
            }
        }
        return;
    }

    for (int idx : order) {
        const ScreenTri& t = tris[size_t(idx)];
        const MeshCtx& mc = meshes[t.mesh];
        const int ya = std::max(y0, t.ya), yb = std::min(y1 - 1, t.yb);
        for (int y = ya; y <= yb; ++y) {
            int rx0 = 0, rx1 = 0;
            if (!rowRange(t, y, rx0, rx1))
                continue;
            for (int x = rx0; x <= rx1; ++x) {
                double l0, l1, l2, z;
                if (!cover(t, x, y, l0, l1, l2, z))
                    continue;
                const size_t di = size_t(y - y0) * size_t(W) + size_t(x);
                if (z >= double(depth[di]))
                    continue;
                float rgb[3], alpha;
                if (!shade(t, mc, l0, l1, l2, rgb, alpha))
                    continue;
                float* dst = &color[di * 4];
                const float keep = 1.0f - alpha;
                dst[0] = rgb[0] + dst[0] * keep;
                dst[1] = rgb[1] + dst[1] * keep;
                dst[2] = rgb[2] + dst[2] * keep;
                dst[3] = alpha + dst[3] * keep;
                if (alpha >= 0.999f)
                    depth[di] = float(z);
            }
        }
    }
}

quint8 to8(float v)
{
    return quint8(std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f));
}

} // namespace

// ---- Picture inputs ----

std::pair<quint64, QString> textureInput(quint64 key)
{
    const quint64 slot = key >> 56;
    return {key & ((quint64(1) << 56) - 1),
        slot == RoughnessSlot ? nodeports::RoughnessMap
            : slot == NormalSlot ? nodeports::NormalMap
                                 : nodeports::Texture};
}

// ---- Matrices ----

QMatrix4x4 transformMatrix(const ParamSet& p, int64_t frame, bool withScale)
{
    QMatrix4x4 m;
    m.translate(float(num(p, k::TranslateX, frame, 0)), float(num(p, k::TranslateY, frame, 0)),
        float(num(p, k::TranslateZ, frame, 0)));
    m.rotate(float(num(p, k::RotateZ, frame, 0)), 0, 0, 1);
    m.rotate(float(num(p, k::RotateY, frame, 0)), 0, 1, 0);
    m.rotate(float(num(p, k::RotateX, frame, 0)), 1, 0, 0);
    if (withScale) {
        const double s = num(p, k::ScaleUniform, frame, 1);
        m.scale(float(s * num(p, k::ScaleX, frame, 1)), float(s * num(p, k::ScaleY, frame, 1)),
            float(s * num(p, k::ScaleZ, frame, 1)));
    }
    return m;
}

double angleOfViewOf(const ParamSet& p, int64_t frame)
{
    if (p.staticValue(k::ViewBy, cameraviews::AngleOfView).toString() == cameraviews::FocalLength) {
        const double f = std::max(0.01, num(p, k::FocalLength, frame, 50.0));
        return 2.0 * std::atan(kFilmWidth / 2.0 / f) * 180.0 / kPi;
    }
    return std::clamp(num(p, k::AngleOfView, frame, kDefaultAngleOfView), 1.0, 170.0);
}

Camera cameraOf(const CompNode& n, int64_t frame, const QMatrix4x4& parent)
{
    Camera c;
    c.model = parent * transformMatrix(n.params, frame, false);
    c.angleOfView = angleOfViewOf(n.params, frame);
    c.nearClip = std::max(1e-5, num(n.params, k::NearClip, frame, 0.05));
    c.farClip = std::max(c.nearClip * 1.001, num(n.params, k::FarClip, frame, 1000));
    return c;
}

QMatrix4x4 viewMatrix(const Camera& camera)
{
    // The camera's axes without any scale it inherited: the inverse of a rotation and a move.
    QVector3D x = camera.model.column(0).toVector3D().normalized();
    QVector3D y = camera.model.column(1).toVector3D().normalized();
    QVector3D z = camera.model.column(2).toVector3D().normalized();
    const QVector3D t = camera.model.column(3).toVector3D();
    QMatrix4x4 v(x.x(), x.y(), x.z(), -QVector3D::dotProduct(x, t), y.x(), y.y(), y.z(),
        -QVector3D::dotProduct(y, t), z.x(), z.y(), z.z(), -QVector3D::dotProduct(z, t), 0, 0, 0, 1);
    return v;
}

QMatrix4x4 projectionMatrix(const Camera& camera, double aspect)
{
    const double n = camera.nearClip, fa = camera.farClip;
    if (camera.orthographic) {
        const double w = 2.0 / std::max(1e-6, camera.orthoWidth);
        return QMatrix4x4(float(w), 0, 0, 0, 0, float(w * aspect), 0, 0, 0, 0,
            float(-2 / (fa - n)), float(-(fa + n) / (fa - n)), 0, 0, 0, 1);
    }
    const double f = 1.0 / std::tan(camera.angleOfView * kPi / 360.0);
    return QMatrix4x4(float(f), 0, 0, 0, 0, float(f * aspect), 0, 0, 0, 0, float((fa + n) / (n - fa)),
        float(2 * fa * n / (n - fa)), 0, 0, -1, 0);
}

Camera defaultCamera()
{
    Camera c;
    c.model.translate(0, 0, float(kDefaultCameraZ));
    return c;
}

// ---- Geometry ----

Mesh makePlane(double width, double height, int nx, int ny)
{
    Mesh m;
    nx = std::max(1, nx);
    ny = std::max(1, ny);
    for (int j = 0; j <= ny; ++j) {
        for (int i = 0; i <= nx; ++i) {
            const double fu = double(i) / nx, fv = double(j) / ny;
            m.positions << QVector3D(float((fu - 0.5) * width), float((fv - 0.5) * height), 0);
            m.normals << QVector3D(0, 0, 1);
            m.uvs << QVector2D(float(fu), float(fv));
        }
    }
    addGrid(m, quint32(nx), quint32(ny));
    return m;
}

namespace {

Mesh makeTorus(double size, double thickness, int seg, int rings)
{
    Mesh m;
    const double tube = std::clamp(thickness, 0.01, 1.0) * size / 4;
    const double major = size / 2 - tube;
    for (int j = 0; j <= rings; ++j) {
        // Inwards over the top, so the faces wind outwards like the other shapes.
        const double t = -2 * kPi * j / rings;
        for (int i = 0; i <= seg; ++i) {
            const double p = 2 * kPi * i / seg;
            const float s = float(std::sin(p)), c = float(std::cos(p));
            const QVector3D n(float(std::cos(t)) * s, float(std::sin(t)), float(std::cos(t)) * c);
            m.positions << QVector3D(s, 0, c) * float(major) + n * float(tube);
            m.normals << n;
            m.uvs << QVector2D(float(double(i) / seg), float(double(j) / rings));
        }
    }
    addGrid(m, quint32(seg), quint32(rings));
    return m;
}

Mesh buildShape(const QString& shape, double size, int n, int h, double thickness)
{
    if (shape == shapes3d::Plane)
        return makePlane(size, size, n, n);
    if (shape == shapes3d::Sphere)
        return makeSphere(size, std::max(3, n), std::max(2, h));
    if (shape == shapes3d::Cylinder)
        return makeRound(size, std::max(3, n), h, false);
    if (shape == shapes3d::Cone)
        return makeRound(size, std::max(3, n), h, true);
    if (shape == shapes3d::Torus)
        return makeTorus(size, thickness, std::max(3, n), std::max(3, h));
    Mesh m; // cube
    addFace(m, {0, 0, 1}, {1, 0, 0}, {0, 1, 0}, size, n);
    addFace(m, {0, 0, -1}, {-1, 0, 0}, {0, 1, 0}, size, n);
    addFace(m, {1, 0, 0}, {0, 0, -1}, {0, 1, 0}, size, n);
    addFace(m, {-1, 0, 0}, {0, 0, 1}, {0, 1, 0}, size, n);
    addFace(m, {0, 1, 0}, {1, 0, 0}, {0, 0, -1}, size, n);
    addFace(m, {0, -1, 0}, {1, 0, 0}, {0, 0, 1}, size, n);
    return m;
}

} // namespace

Mesh makeShape(const QString& shape, double size, int subdivisions, int subdivisionsHeight,
    double thickness)
{
    const int n = std::clamp(subdivisions, 1, 128);
    const int h = std::clamp(subdivisionsHeight, 1, 128);
    static std::mutex lock;
    static QList<QPair<QString, Mesh>> cache;
    const QString key = QStringLiteral("%1|%2|%3|%4|%5")
                            .arg(shape).arg(size, 0, 'g', 12).arg(n).arg(h).arg(thickness, 0, 'g', 12);
    {
        const std::lock_guard<std::mutex> g(lock);
        for (const auto& entry : std::as_const(cache))
            if (entry.first == key)
                return entry.second;
    }
    Mesh m = buildShape(shape, size, n, h, thickness);
    const std::lock_guard<std::mutex> g(lock);
    cache.prepend({key, m});
    while (cache.size() > 16)
        cache.removeLast();
    return m;
}

// ---- Scene ----

bool isSceneNode(const QString& type)
{
    return type == nodetypes::ImagePlane3D || type == nodetypes::Shape3D
        || type == nodetypes::Text3D || type == nodetypes::Merge3D || type == nodetypes::Camera3D
        || type == nodetypes::PointCloud3D || type == nodetypes::Duplicate3D
        || type == nodetypes::Model3D
        || type == nodetypes::AmbientLight || type == nodetypes::DirectionalLight
        || type == nodetypes::PointLight || type == nodetypes::SpotLight;
}

Scene buildScene(const Composition& comp, quint64 sceneNode, int64_t frame, QSize size,
    QSizeF frameSize, double scale, double fps)
{
    BuildCtx cx {comp, frame, size, frameSize, scale, fps > 0 ? fps : 25.0, {}};
    collect(cx, sceneNode, QMatrix4x4(), 0);
    return std::move(cx.scene);
}

QVector<quint64> textureNodes(const Composition& comp, quint64 sceneNode)
{
    QVector<quint64> out;
    QVector<quint64> todo {sceneNode};
    QSet<quint64> seen;
    while (!todo.isEmpty()) {
        const quint64 id = todo.takeLast();
        const CompNode* n = comp.node(id);
        if (!n || seen.contains(id))
            continue;
        seen.insert(id);
        if ((n->type == nodetypes::ImagePlane3D || n->type == nodetypes::Shape3D)
            && (n->inputs.value(nodeports::Texture).isConnected()
                || n->inputs.value(nodeports::RoughnessMap).isConnected()
                || n->inputs.value(nodeports::NormalMap).isConnected()))
            out << id;
        for (const QString& port : {nodeports::Scene1, nodeports::Scene2, nodeports::Scene3,
                 nodeports::Scene4}) {
            const NodeLink l = n->inputs.value(port);
            if (l.isConnected())
                todo << l.nodeId;
        }
    }
    return out;
}

// ---- Rendering ----

QByteArray sceneKey(const Scene& scene, const Camera& camera, QSize size, const RenderOptions& o)
{
    QByteArray key;
    const auto put = [&key](const void* data, qsizetype n) {
        key.append(static_cast<const char*>(data), n);
    };
    const auto matrix = [&put](const QMatrix4x4& m) { put(m.constData(), 16 * sizeof(float)); };
    const int head[] = {size.width(), size.height(), o.samples, int(o.lighting), int(o.blinnPhong)};
    put(head, sizeof head);
    matrix(camera.model);
    const double cam[] = {camera.angleOfView, camera.nearClip, camera.farClip,
        camera.orthographic ? camera.orthoWidth : 0.0};
    put(cam, sizeof cam);
    for (const Light& l : scene.lights) {
        const float v[] = {float(l.type), l.color.x(), l.color.y(), l.color.z(), l.intensity,
            l.coneAngle, l.penumbra, float(l.shadows), l.softness, float(l.shadowSize)};
        put(v, sizeof v);
        matrix(l.model);
    }
    key.append('|');
    for (const Mesh& m : scene.meshes) {
        if (m.textureNode || m.roughnessNode || m.normalNode)
            return {};
        const void* arrays[] = {m.positions.constData(), m.normals.constData(), m.uvs.constData(),
            m.indices.constData()};
        put(arrays, sizeof arrays);
        const qsizetype sizes[] = {m.positions.size(), m.normals.size(), m.uvs.size(), m.indices.size()};
        put(sizes, sizeof sizes);
        matrix(m.model);
        const float mat[] = {m.material.color.x(), m.material.color.y(), m.material.color.z(),
            m.material.opacity, m.material.specular, m.material.shininess, float(m.material.pbr),
            m.material.metallic, m.material.roughness, m.material.emission.x(),
            m.material.emission.y(), m.material.emission.z(), float(m.material.repeat)};
        put(mat, sizeof mat);
        const qint64 maps[] = {m.roughnessImage.cacheKey(), m.normalImage.cacheKey(),
            m.emissiveImage.cacheKey()};
        put(maps, sizeof maps);
        const qint64 img[] = {m.textured ? m.image.cacheKey() : 0, m.textured};
        put(img, sizeof img);
    }
    return key;
}

namespace {

struct DrawnScene
{
    QByteArray key;
    Scene scene; ///< keeps the arrays the key's addresses name alive
    QImage image;
};

/// A shadow map: the triangles of every object that casts, seen from the light.
std::shared_ptr<const std::vector<float>> drawDepth(const Scene& scene,
    const QVector<MeshCtx>& meshes, const ShadowMap& map)
{
    auto out = std::make_shared<std::vector<float>>(size_t(map.size) * size_t(map.size), 1e30f);
    Frame fr;
    fr.width = fr.height = map.size;
    for (int mi = 0; mi < scene.meshes.size(); ++mi) {
        const Mesh& m = scene.meshes[mi];
        if (m.material.opacity < 0.5f)
            continue; // mostly see-through: casts no shadow
        const Texture* cut = meshes[mi].hasTexture ? &meshes[mi].texture : nullptr;
        const QMatrix4x4 mvp = map.viewProj * m.model;
        QVector<Vtx> vs(m.positions.size());
        for (qsizetype i = 0; i < vs.size(); ++i) {
            vs[i].clip = mvp.map(QVector4D(m.positions[i], 1));
            vs[i].uv = m.uvs[i];
        }
        QVector<Tri> tris;
        for (qsizetype i = 0; i + 2 < m.indices.size(); i += 3) {
            Tri t;
            t.v[0] = vs[m.indices[i]];
            t.v[1] = vs[m.indices[i + 1]];
            t.v[2] = vs[m.indices[i + 2]];
            clipNear(t, tris);
        }
        for (const Tri& tri : std::as_const(tris)) {
            const ScreenTri t = prepareTri(fr, tri);
            for (int y = t.ya; y <= t.yb; ++y) {
                int x0 = 0, x1 = 0;
                if (!rowRange(t, y, x0, x1))
                    continue;
                for (int x = x0; x <= x1; ++x) {
                    double l0, l1, l2, z;
                    if (!cover(t, x, y, l0, l1, l2, z))
                        continue;
                    const double iw = l0 * t.a.iw + l1 * t.b.iw + l2 * t.c.iw;
                    const float d = map.ortho
                        ? float((z * 0.5 + 0.5) * (map.farZ - map.nearZ) + map.nearZ)
                        : float(1.0 / iw);
                    float& at = (*out)[size_t(y) * size_t(map.size) + size_t(x)];
                    if (d >= at)
                        continue;
                    if (cut) {
                        const QVector2D uv = (t.a.uv * float(l0) + t.b.uv * float(l1)
                                                 + t.c.uv * float(l2))
                            * float(1.0 / iw);
                        float tex[4];
                        cut->sample(uv.x(), uv.y(), tex);
                        if (tex[3] < 0.5f)
                            continue; // a hole in the picture lets the light through
                    }
                    at = d;
                }
            }
        }
    }
    return out;
}

std::atomic<int64_t> g_shadowBuilds {0};

struct CachedShadows
{
    QByteArray key;
    Scene scene; ///< keeps the arrays the key's addresses name alive
    std::vector<Shadow> shadows;
};
std::mutex g_shadowLock;
QList<CachedShadows> g_shadowCache; ///< newest first

/// The shadows of every light of @p scene that casts them, and which light has which.
std::vector<Shadow> shadowsOf(const Scene& scene, const QVector<MeshCtx>& meshes,
    QVector<LightWorld>& lights)
{
    std::vector<Shadow> out;
    bool any = false;
    for (const LightWorld& lw : std::as_const(lights))
        any = any || (lw.light.shadows && lw.light.type != LightType::Ambient);
    if (!any)
        return out;
    int index = 0;
    for (LightWorld& lw : lights) {
        if (lw.light.shadows && lw.light.type != LightType::Ambient)
            lw.shadow = index++;
    }
    // The maps do not depend on the camera: kept while lights and objects stay.
    Camera none;
    none.model = QMatrix4x4();
    const QByteArray key = sceneKey(scene, none, QSize(), RenderOptions());
    if (!key.isEmpty()) {
        const std::lock_guard<std::mutex> g(g_shadowLock);
        for (const CachedShadows& c : std::as_const(g_shadowCache))
            if (c.key == key)
                return c.shadows;
    }
    // A sphere around everything that casts.
    QVector3D lo(1e30f, 1e30f, 1e30f), hi(-1e30f, -1e30f, -1e30f);
    for (const Mesh& m : scene.meshes) {
        for (const QVector3D& p : m.positions) {
            const QVector3D w = m.model.map(p);
            for (int i = 0; i < 3; ++i) {
                lo[i] = std::min(lo[i], w[i]);
                hi[i] = std::max(hi[i], w[i]);
            }
        }
    }
    const QVector3D centre = (lo + hi) * 0.5f;
    const float radius = std::max(1e-3f, (hi - lo).length() * 0.5f);
    out.resize(size_t(index));
    for (const LightWorld& lw : std::as_const(lights)) {
        if (lw.shadow < 0)
            continue;
        Shadow& s = out[size_t(lw.shadow)];
        const Light& l = lw.light;
        s.position = lw.position;
        s.radius = l.softness * 8.0f * float(l.shadowSize) / 1024.0f;
        const auto make = [&](const QVector3D& eye, const QVector3D& dir, ShadowMap map,
                              const QMatrix4x4& projection) {
            const QVector3D up = std::abs(dir.y()) > 0.99f ? QVector3D(0, 0, 1) : QVector3D(0, 1, 0);
            QMatrix4x4 view;
            view.lookAt(eye, eye + dir, up);
            map.viewProj = projection * view;
            map.size = l.shadowSize;
            map.depth = drawDepth(scene, meshes, map);
            g_shadowBuilds.fetch_add(1);
            s.maps.push_back(std::move(map));
        };
        ShadowMap map;
        QMatrix4x4 projection;
        if (l.type == LightType::Directional) {
            map.ortho = true;
            map.nearZ = radius * 0.5f;
            map.farZ = radius * 3.5f;
            map.texel = 2 * radius / float(l.shadowSize);
            projection.ortho(-radius, radius, -radius, radius, map.nearZ, map.farZ);
            make(centre - lw.direction * (radius * 2), lw.direction, map, projection);
            continue;
        }
        const float fov = l.type == LightType::Spot ? std::min(170.0f, 2 * l.coneAngle + 2) : 95.0f;
        map.farZ = (centre - lw.position).length() + radius * 1.1f;
        map.nearZ = std::max(1e-3f, map.farZ * 0.002f);
        map.texel = 2 * float(std::tan(double(fov) * kPi / 360.0)) / float(l.shadowSize);
        projection.perspective(fov, 1, map.nearZ, map.farZ);
        if (l.type == LightType::Spot) {
            make(lw.position, lw.direction, map, projection);
            continue;
        }
        for (const QVector3D& dir : {QVector3D(1, 0, 0), QVector3D(-1, 0, 0), QVector3D(0, 1, 0),
                 QVector3D(0, -1, 0), QVector3D(0, 0, 1), QVector3D(0, 0, -1)})
            make(lw.position, dir, map, projection);
    }
    if (!key.isEmpty()) {
        const std::lock_guard<std::mutex> g(g_shadowLock);
        g_shadowCache.prepend({key, scene, out});
        while (g_shadowCache.size() > 3)
            g_shadowCache.removeLast();
    }
    return out;
}

std::mutex g_drawnLock;
std::atomic<int64_t> g_drawnHits {0};
QList<DrawnScene> g_drawn; ///< newest first

} // namespace

static QImage rasterizeUncached(const Scene& scene, const Camera& camera, QSize size,
    const RenderOptions& options, const TextureFn& textureFn);

int64_t shadowMapBuilds()
{
    return g_shadowBuilds.load();
}

int64_t rasterizeCacheHits()
{
    return g_drawnHits.load();
}

QImage rasterize(const Scene& scene, const Camera& camera, QSize size, const RenderOptions& options,
    const TextureFn& textureFn)
{
    // A scene that did not change since the last frame (static 3D text over a moving video) is
    // not drawn again.
    const QByteArray key = sceneKey(scene, camera, size, options);
    if (!key.isEmpty()) {
        const std::lock_guard<std::mutex> g(g_drawnLock);
        for (const DrawnScene& d : std::as_const(g_drawn)) {
            if (d.key == key) {
                g_drawnHits.fetch_add(1);
                return d.image;
            }
        }
    }
    const QImage out = rasterizeUncached(scene, camera, size, options, textureFn);
    if (!key.isEmpty() && !out.isNull()) {
        const std::lock_guard<std::mutex> g(g_drawnLock);
        g_drawn.prepend({key, scene, out});
        while (g_drawn.size() > 4)
            g_drawn.removeLast();
    }
    return out;
}

static QImage rasterizeUncached(const Scene& scene, const Camera& camera, QSize size,
    const RenderOptions& options, const TextureFn& textureFn)
{
    QImage out(size, QImage::Format_ARGB32_Premultiplied);
    out.fill(Qt::transparent);
    if (size.isEmpty() || scene.meshes.isEmpty())
        return out;
    int S = options.samples >= 4 ? 4 : options.samples >= 2 ? 2 : 1;
    // Huge pictures at a high sample count are drawn with fewer samples instead of exhausting memory.
    while (S > 1 && qint64(size.width()) * size.height() * S * S > 40000000)
        S /= 2;
    Frame fr;
    fr.width = size.width() * S;
    fr.height = size.height() * S;
    const QMatrix4x4 view = viewMatrix(camera);
    const QMatrix4x4 proj = projectionMatrix(camera, double(size.width()) / size.height());
    const QMatrix4x4 viewProj = proj * view;
    fr.eye = camera.model.column(3).toVector3D();
    QVector<LightWorld> lights;
    for (const Light& l : scene.lights) {
        LightWorld w;
        w.light = l;
        w.position = l.model.column(3).toVector3D();
        w.direction = (-l.model.column(2).toVector3D()).normalized();
        w.cosOuter = float(std::cos(double(l.coneAngle) * kPi / 180.0));
        w.cosInner = float(std::cos(double(l.coneAngle) * (1.0 - double(l.penumbra)) * kPi / 180.0));
        lights << w;
    }
    fr.lights = &lights;
    fr.lit = options.lighting && !lights.isEmpty();
    fr.blinn = options.blinnPhong;

    // Meshes: textures fetched once, vertices transformed once.
    QVector<MeshCtx> meshes(scene.meshes.size());
    QHash<quint64, QImage> fetched;
    QVector<Tri> tris;
    for (int mi = 0; mi < scene.meshes.size(); ++mi) {
        const Mesh& m = scene.meshes[mi];
        MeshCtx& mc = meshes[mi];
        mc.mesh = &m;
        const auto fetch = [&](quint64 key) {
            const auto it = fetched.constFind(key);
            if (it != fetched.constEnd())
                return *it;
            const QImage img = textureFn ? textureFn(key) : QImage();
            fetched.insert(key, img);
            return img;
        };
        const auto load = [&](Texture& t, quint64 key, const QImage& own) {
            const QImage img = key ? fetch(key) : own;
            if (!img.isNull()) {
                t.set(img);
                t.repeat = m.material.repeat;
            }
        };
        load(mc.roughness, m.roughnessNode, m.roughnessImage);
        load(mc.normal, m.normalNode, m.normalImage);
        load(mc.emissive, 0, m.emissiveImage);
        if (m.textured) {
            load(mc.texture, m.textureNode, m.image);
            mc.hasTexture = mc.texture.valid();
            if (!mc.hasTexture && m.textureNode)
                continue; // its picture is missing: the object is not drawn
        }
        const QMatrix4x4 mvp = viewProj * m.model;
        const QMatrix4x4 nm = m.model.inverted().transposed();
        QVector<Vtx> vs(m.positions.size());
        const auto transform = [&](qsizetype from, qsizetype to) {
            for (qsizetype i = from; i < to; ++i) {
                vs[i].clip = mvp.map(QVector4D(m.positions[i], 1));
                vs[i].world = m.model.map(m.positions[i]);
                vs[i].normal = nm.mapVector(m.normals[i]).normalized();
                vs[i].uv = m.uvs[i];
            }
        };
        if (vs.size() < 4096) {
            transform(0, vs.size());
        } else {
            // Big meshes (extruded text): the vertices in parallel chunks.
            QVector<qsizetype> chunks;
            for (qsizetype i = 0; i < vs.size(); i += 2048)
                chunks << i;
            QtConcurrent::blockingMap(chunks, [&](qsizetype from) {
                transform(from, std::min<qsizetype>(vs.size(), from + 2048));
            });
        }
        for (qsizetype i = 0; i + 2 < m.indices.size(); i += 3) {
            Tri t;
            t.mesh = mi;
            t.v[0] = vs[m.indices[i]];
            t.v[1] = vs[m.indices[i + 1]];
            t.v[2] = vs[m.indices[i + 2]];
            // Wholly outside one side of the view volume: dropped now.
            bool out2 = false;
            for (int plane = 0; plane < 4 && !out2; ++plane) {
                bool all = true;
                for (int v = 0; v < 3 && all; ++v) {
                    const QVector4D& c = t.v[v].clip;
                    const float comp = plane < 2 ? c.x() : c.y();
                    all = plane % 2 == 0 ? comp < -c.w() : comp > c.w();
                }
                out2 = all;
            }
            if (out2)
                continue;
            const size_t before = size_t(tris.size());
            clipNear(t, tris);
            for (size_t q = before; q < size_t(tris.size()); ++q) {
                Tri& c = tris[qsizetype(q)];
                c.depth = std::min({c.v[0].clip.w(), c.v[1].clip.w(), c.v[2].clip.w()});
            }
        }
    }
    // Far first, so translucent pixels blend over what is behind; the depth buffer orders the rest.
    std::vector<int> sorted(size_t(tris.size()));
    std::iota(sorted.begin(), sorted.end(), 0);
    std::stable_sort(sorted.begin(), sorted.end(),
        [&tris](int a, int b) { return tris[a].depth > tris[b].depth; });

    std::vector<Shadow> shadows;
    if (fr.lit) {
        shadows = shadowsOf(scene, meshes, lights);
        fr.shadows = &shadows;
    }

    // Horizontal bands of the (supersampled) picture, drawn in parallel.
    const int bandRows = std::max(S, int(kBandSamples / std::max(1, fr.width)) / S * S);
    QVector<int> bands;
    for (int y = 0; y < fr.height; y += bandRows)
        bands << y;
    // Every triangle projected once; each band gets the (sorted) triangles that reach its rows.
    std::vector<ScreenTri> screen(size_t(tris.size()));
    {
        QVector<qsizetype> chunks;
        for (qsizetype i = 0; i < tris.size(); i += 2048)
            chunks << i;
        QtConcurrent::blockingMap(chunks, [&](qsizetype from) {
            for (qsizetype i = from; i < std::min<qsizetype>(tris.size(), from + 2048); ++i)
            {
                const Tri& t = tris[sorted[size_t(i)]];
                ScreenTri& s = screen[size_t(i)];
                s = prepareTri(fr, t);
                if (!meshes[t.mesh].normal.valid())
                    continue;
                // How the scene position changes along the picture's u and v.
                const QVector3D e1 = t.v[1].world - t.v[0].world, e2 = t.v[2].world - t.v[0].world;
                const QVector2D d1 = t.v[1].uv - t.v[0].uv, d2 = t.v[2].uv - t.v[0].uv;
                const float det = d1.x() * d2.y() - d2.x() * d1.y();
                if (std::abs(det) > 1e-12f) {
                    s.tangent = (e1 * d2.y() - e2 * d1.y()) / det;
                    s.bitangent = (e2 * d1.x() - e1 * d2.x()) / det;
                }
            }
        });
    }
    std::vector<std::vector<int>> perBand(size_t(bands.size()));
    for (size_t i = 0; i < screen.size(); ++i) {
        const ScreenTri& t = screen[i];
        if (t.ya > t.yb)
            continue;
        for (int bi = t.ya / bandRows; bi <= t.yb / bandRows; ++bi)
            perBand[size_t(bi)].push_back(int(i));
    }
    QtConcurrent::blockingMap(bands, [&](int y0) {
        const int y1 = std::min(fr.height, y0 + bandRows);
        const std::vector<int>& order = perBand[size_t(y0 / bandRows)];
        if (order.empty())
            return; // nothing drawn here: the picture stays transparent
        std::vector<float> color(size_t(y1 - y0) * size_t(fr.width) * 4);
        std::vector<float> depth(size_t(y1 - y0) * size_t(fr.width));
        std::vector<std::pair<int, int>> span;
        drawBand(fr, screen, order, meshes, y0, y1, color, depth, span);
        const float norm = 1.0f / float(S * S);
        for (int oy = y0 / S; oy < y1 / S; ++oy) {
            // The columns of this output row that any of its sample rows touched.
            int first = fr.width, last = 0;
            for (int sy = 0; sy < S; ++sy) {
                const auto& sp = span[size_t(oy * S + sy - y0)];
                first = std::min(first, sp.first);
                last = std::max(last, sp.second);
            }
            if (first >= last)
                continue;
            auto* dst = reinterpret_cast<QRgb*>(out.scanLine(oy));
            for (int ox = first / S; ox < std::min(size.width(), (last + S - 1) / S); ++ox) {
                float acc[4] = {0, 0, 0, 0};
                for (int sy = 0; sy < S; ++sy) {
                    for (int sx = 0; sx < S; ++sx) {
                        const auto& sp = span[size_t(oy * S + sy - y0)];
                        const int col = ox * S + sx;
                        if (col < sp.first || col >= sp.second)
                            continue; // not cleared, so not drawn: transparent
                        const float* px
                            = &color[(size_t(oy * S + sy - y0) * size_t(fr.width) + size_t(col)) * 4];
                        for (int c = 0; c < 4; ++c)
                            acc[c] += px[c];
                    }
                }
                const quint8 a = to8(acc[3] * norm);
                dst[ox] = qRgba(std::min(to8(acc[0] * norm), a), std::min(to8(acc[1] * norm), a),
                    std::min(to8(acc[2] * norm), a), a);
            }
        }
    });
    return out;
}

RenderOptions optionsOf(const CompNode& renderer)
{
    RenderOptions o;
    o.lighting = renderer.params.staticValue(k::Lighting, true).toBool();
    o.blinnPhong
        = renderer.params.staticValue(k::Shading, shadings3d::Lambert).toString() == shadings3d::BlinnPhong;
    o.samples = renderer.params.staticValue(k::AntiAlias, QStringLiteral("2")).toString().toInt();
    o.lensK1 = std::clamp(renderer.params.value(nodekeys::LensK1, 0, 0.0), -0.5, 0.5);
    return o;
}

namespace {

/// The picture seen through a lens with radial distortion: a wider straight picture is drawn
/// and bent, so the corners of a barrel lens have something to show.
QImage distorted(const Scene& scene, Camera camera, QSize size, const RenderOptions& options,
    const TextureFn& texture)
{
    const double k1 = options.lensK1;
    const double half = std::tan(camera.angleOfView * std::numbers::pi / 360.0);
    const double f = size.width() / (2 * half); // focal length in pixels
    // The straight radius that lands on the distorted radius rd.
    const auto straight = [k1](double rd) {
        double r = rd;
        for (int i = 0; i < 10; ++i)
            r = rd / std::max(0.4, 1 + k1 * r * r);
        return r;
    };
    const double corner = std::hypot(size.width(), size.height()) / (2 * f);
    const double wider = std::clamp(straight(corner) / corner, 1.0, 1.6);
    const QSize big(int(std::ceil(size.width() * wider)), int(std::ceil(size.height() * wider)));
    camera.angleOfView = 360.0 / std::numbers::pi * std::atan(half * big.width() / size.width());
    const QImage source = rasterize(scene, camera, big, options, texture);
    QImage out(size, QImage::Format_ARGB32_Premultiplied);
    out.fill(Qt::transparent);
    for (int y = 0; y < size.height(); ++y) {
        QRgb* line = reinterpret_cast<QRgb*>(out.scanLine(y));
        for (int x = 0; x < size.width(); ++x) {
            const double u = (x + 0.5 - size.width() / 2.0) / f, v = (y + 0.5 - size.height() / 2.0) / f;
            const double rd = std::hypot(u, v);
            const double s = rd > 1e-9 ? straight(rd) / rd : 1.0;
            const double sx = u * s * f + big.width() / 2.0 - 0.5, sy = v * s * f + big.height() / 2.0 - 0.5;
            if (sx < 0 || sy < 0 || sx > big.width() - 1 || sy > big.height() - 1)
                continue;
            const int x0 = std::min(int(sx), big.width() - 2), y0 = std::min(int(sy), big.height() - 2);
            const int fx = int((sx - x0) * 256), fy = int((sy - y0) * 256);
            const QRgb* a = reinterpret_cast<const QRgb*>(source.constScanLine(y0)) + x0;
            const QRgb* b = reinterpret_cast<const QRgb*>(source.constScanLine(y0 + 1)) + x0;
            const auto mix = [&](int shift) {
                const int top = int((a[0] >> shift) & 0xff) * (256 - fx) + int((a[1] >> shift) & 0xff) * fx;
                const int bottom = int((b[0] >> shift) & 0xff) * (256 - fx) + int((b[1] >> shift) & 0xff) * fx;
                return uint((top * (256 - fy) + bottom * fy) >> 16) << shift;
            };
            line[x] = mix(0) | mix(8) | mix(16) | mix(24);
        }
    }
    return out;
}

} // namespace

std::optional<Drawing> drawingOf(const Composition& comp, const CompNode& renderer, int64_t frame,
    QSize size, QSizeF frameSize, double scale, double fps)
{
    const NodeLink link = renderer.inputs.value(nodeports::Input);
    if (!link.isConnected() || size.isEmpty())
        return std::nullopt;
    Drawing d;
    d.scene = buildScene(comp, link.nodeId, frame, size, frameSize, scale, fps);
    d.camera = d.scene.cameras.isEmpty() ? defaultCamera() : d.scene.cameras.first();
    d.options = optionsOf(renderer);
    return d;
}

QImage rasterizeDrawing(const Drawing& d, QSize size, const TextureFn& texture)
{
    if (d.options.lensK1 != 0)
        return distorted(d.scene, d.camera, size, d.options, texture);
    return rasterize(d.scene, d.camera, size, d.options, texture);
}

QImage renderNode(const Composition& comp, const CompNode& renderer, int64_t frame, QSize size,
    QSizeF frameSize, double scale, const TextureFn& texture, double fps)
{
    const std::optional<Drawing> d
        = drawingOf(comp, renderer, frame, size, frameSize, scale, fps);
    if (d)
        return rasterizeDrawing(*d, size, texture);
    QImage blank(size, QImage::Format_ARGB32_Premultiplied);
    blank.fill(Qt::transparent);
    return blank;
}

// ---- The 3D viewer ----

namespace {
std::mutex g_orbitLock;
Orbit g_orbit;
} // namespace

Orbit orbited(Orbit o, double dx, double dy)
{
    o.yaw -= dx * 0.5;
    o.pitch = std::clamp(o.pitch + dy * 0.5, -89.0, 89.0);
    return o;
}

Orbit panned(Orbit o, double dx, double dy, double viewportWidth)
{
    const Camera cam = orbitCamera(o);
    const double perPixel
        = 2.0 * o.distance * std::tan(cam.angleOfView * kPi / 360.0) / std::max(1.0, viewportWidth);
    const QVector3D right = cam.model.column(0).toVector3D().normalized();
    const QVector3D up = cam.model.column(1).toVector3D().normalized();
    o.target += float(perPixel) * (-float(dx) * right + float(dy) * up);
    return o;
}

Orbit zoomed(Orbit o, double steps)
{
    o.distance = std::clamp(o.distance * std::pow(0.9, steps), 0.05, 5000.0);
    return o;
}

Camera orbitCamera(const Orbit& o)
{
    const double y = o.yaw * kPi / 180.0, p = o.pitch * kPi / 180.0;
    QVector3D back(float(std::cos(p) * std::sin(y)), float(std::sin(p)),
        float(std::cos(p) * std::cos(y)));
    QVector3D up(0, 1, 0);
    if (o.view == TopView) {
        back = {0, 1, 0};
        up = {0, 0, -1};
    } else if (o.view == FrontView) {
        back = {0, 0, 1};
    } else if (o.view == RightView) {
        back = {1, 0, 0};
    }
    // Orthographic views look from far enough that nothing near the target is cut off.
    const bool flat = o.view != PerspectiveView;
    const double distance = flat ? std::max(o.distance, 1000.0) : o.distance;
    QMatrix4x4 view;
    view.lookAt(o.target + float(distance) * back, o.target, up);
    Camera c;
    c.model = view.inverted();
    c.nearClip = 0.02;
    c.farClip = 5000;
    if (flat) {
        c.orthographic = true;
        c.orthoWidth = 2.0 * o.distance * std::tan(c.angleOfView * kPi / 360.0);
    }
    return c;
}

Camera viewerCamera(const Scene& scene, const Orbit& o)
{
    if (o.cameraNode) {
        for (const Camera& c : scene.cameras)
            if (c.node == o.cameraNode)
                return c;
    }
    return orbitCamera(o);
}

namespace {

bool findPlacement(const Composition& comp, quint64 id, quint64 target, int64_t frame,
    const QMatrix4x4& parent, int depth, Placement& out)
{
    const CompNode* n = comp.node(id);
    if (!n || depth > kMaxDepth)
        return false;
    const bool camera = n->type == nodetypes::Camera3D || n->type == nodetypes::AmbientLight
        || n->type == nodetypes::DirectionalLight || n->type == nodetypes::PointLight
        || n->type == nodetypes::SpotLight;
    const QMatrix4x4 world = parent * transformMatrix(n->params, frame, !camera);
    if (id == target) {
        out = {parent, world};
        return true;
    }
    if (n->type != nodetypes::Merge3D && n->type != nodetypes::Duplicate3D)
        return false;
    for (const QString& port : {nodeports::Scene1, nodeports::Scene2, nodeports::Scene3,
             nodeports::Scene4}) {
        const NodeLink l = n->inputs.value(port);
        if (l.isConnected()
            && findPlacement(comp, l.nodeId, target, frame, n->enabled ? world : parent, depth + 1, out))
            return true;
    }
    return false;
}

void findFixtures(const Composition& comp, quint64 id, int64_t frame, const QMatrix4x4& parent,
    int depth, Scene& out)
{
    const CompNode* n = comp.node(id);
    if (!n || depth > kMaxDepth)
        return;
    if (n->type == nodetypes::Merge3D || n->type == nodetypes::Duplicate3D) {
        const QMatrix4x4 world = n->enabled ? parent * transformMatrix(n->params, frame) : parent;
        for (const QString& port : {nodeports::Scene1, nodeports::Scene2, nodeports::Scene3,
                 nodeports::Scene4}) {
            const NodeLink l = n->inputs.value(port);
            if (l.isConnected())
                findFixtures(comp, l.nodeId, frame, world, depth + 1, out);
        }
    } else if (n->enabled && (n->type == nodetypes::Camera3D || n->type == nodetypes::AmbientLight
                   || n->type == nodetypes::DirectionalLight || n->type == nodetypes::PointLight
                   || n->type == nodetypes::SpotLight)) {
        // Cameras and lights are cheap to build: the same code as the whole scene.
        BuildCtx cx {comp, frame, QSize(16, 9), QSizeF(16, 9), 1.0, 25.0, {}};
        collect(cx, id, parent, depth);
        out.cameras << cx.scene.cameras;
        out.lights << cx.scene.lights;
    }
}

} // namespace

Scene fixturesOf(const Composition& comp, quint64 root, int64_t frame)
{
    Scene out;
    findFixtures(comp, root, frame, QMatrix4x4(), 0, out);
    return out;
}

std::optional<Placement> placementOf(const Composition& comp, quint64 root, quint64 node,
    int64_t frame)
{
    Placement out;
    if (!findPlacement(comp, root, node, frame, QMatrix4x4(), 0, out))
        return std::nullopt;
    return out;
}

std::optional<SceneBox> boundsOf(const Composition& comp, quint64 root, quint64 node, int64_t frame,
    QSize size, QSizeF frameSize, double scale)
{
    const std::optional<Placement> at = placementOf(comp, root, node, frame);
    if (!at)
        return std::nullopt;
    // The node's own scene, moved to where it hangs under the root.
    BuildCtx cx {comp, frame, size, frameSize, scale, 25.0, {}};
    collect(cx, node, at->parent, 0);
    SceneBox box;
    bool any = false;
    const auto add = [&](const QVector3D& p) {
        if (!any) {
            box.min = box.max = p;
            any = true;
            return;
        }
        box.min = QVector3D(std::min(box.min.x(), p.x()), std::min(box.min.y(), p.y()),
            std::min(box.min.z(), p.z()));
        box.max = QVector3D(std::max(box.max.x(), p.x()), std::max(box.max.y(), p.y()),
            std::max(box.max.z(), p.z()));
    };
    for (const Mesh& m : std::as_const(cx.scene.meshes))
        for (const QVector3D& p : m.positions)
            add(m.model.map(p));
    for (const Cloud& c : std::as_const(cx.scene.clouds))
        for (const QVector3D& p : c.points)
            add(c.model.map(p));
    if (!any)
        add(at->world.column(3).toVector3D());
    return box;
}

Orbit framed(Orbit o, const SceneBox& box, double aspect)
{
    o.cameraNode = 0;
    o.target = box.centre();
    const double half = std::tan(kDefaultAngleOfView * kPi / 360.0) / std::max(1.0, aspect);
    o.distance = std::clamp(std::max(0.05f, box.radius()) / half * 1.1, 0.05, 5000.0);
    return o;
}

Orbit viewerOrbit()
{
    std::lock_guard<std::mutex> lock(g_orbitLock);
    return g_orbit;
}

void setViewerOrbit(const Orbit& o)
{
    std::lock_guard<std::mutex> lock(g_orbitLock);
    g_orbit = o;
}

Drawing viewerDrawing(const Composition& comp, quint64 sceneNode, int64_t frame, QSize size,
    QSizeF frameSize, double scale, const Orbit& orbit, double fps)
{
    Drawing d;
    d.scene = buildScene(comp, sceneNode, frame, size, frameSize, scale, fps);
    d.camera = viewerCamera(d.scene, orbit);
    d.options.lighting = true;
    d.options.samples = 2;
    return d;
}

QImage viewerBackground(const Drawing& drawing, QSize size, const Orbit& orbit)
{
    QImage out(size, QImage::Format_ARGB32_Premultiplied);
    out.fill(QColor(36, 36, 40));
    if (size.isEmpty())
        return out;
    const Camera& camera = drawing.camera;
    const QMatrix4x4 viewProj
        = projectionMatrix(camera, double(size.width()) / size.height()) * viewMatrix(camera);
    {
        // The ground grid: lines every unit on the XZ plane, the X and Z axes coloured.
        QPainter p(&out);
        p.setRenderHint(QPainter::Antialiasing);
        const auto line = [&](QVector3D a, QVector3D b, const QColor& color) {
            QVector4D ca = viewProj.map(QVector4D(a, 1)), cb = viewProj.map(QVector4D(b, 1));
            const float da = ca.z() + ca.w(), db = cb.z() + cb.w();
            if (da < 0 && db < 0)
                return;
            if (da < 0)
                ca = ca + (cb - ca) * (da / (da - db));
            else if (db < 0)
                cb = cb + (ca - cb) * (db / (db - da));
            const auto toPx = [&](const QVector4D& c) {
                return QPointF((c.x() / c.w() * 0.5 + 0.5) * size.width(),
                    (1.0 - (c.y() / c.w() * 0.5 + 0.5)) * size.height());
            };
            p.setPen(QPen(color, 1));
            p.drawLine(toPx(ca), toPx(cb));
        };
        constexpr int kHalf = 10;
        // The front and side views draw the grid in the plane they look at.
        const int view = camera.node ? PerspectiveView : orbit.view;
        const auto at = [view](float a, float b) {
            if (view == FrontView)
                return QVector3D(a, b, 0);
            if (view == RightView)
                return QVector3D(0, b, a);
            return QVector3D(a, 0, b);
        };
        const QColor red(190, 80, 80), green(90, 160, 90), blue(70, 100, 190);
        for (int i = -kHalf; i <= kHalf; ++i) {
            const QColor grid(86, 86, 94);
            line(at(float(i), -kHalf), at(float(i), kHalf),
                i != 0 ? grid : view == FrontView || view == RightView ? green : blue);
            line(at(-kHalf, float(i)), at(kHalf, float(i)),
                i != 0 ? grid : view == RightView ? blue : red);
        }
    }
    return out;
}

void paintViewerOverlay(QPainter& p, const Drawing& drawing, QSize size)
{
    const Scene& scene = drawing.scene;
    const Camera& camera = drawing.camera;
    const QMatrix4x4 viewProj
        = projectionMatrix(camera, double(size.width()) / size.height()) * viewMatrix(camera);
    p.setRenderHint(QPainter::Antialiasing);
    if (!scene.errors.isEmpty()) {
        QFont font = p.font();
        font.setPixelSize(std::max(12, size.height() / 36));
        p.setFont(font);
        p.setPen(QColor(255, 170, 90));
        p.drawText(QRect(QPoint(12, 12), size - QSize(24, 24)), Qt::TextWordWrap,
            scene.errors.join(QLatin1Char('\n')));
    }
    for (const Cloud& cloud : scene.clouds) {
        p.setPen(QPen(QColor(120, 220, 140), cloud.size, Qt::SolidLine, Qt::RoundCap));
        const QMatrix4x4 m = viewProj * cloud.model;
        for (const QVector3D& point : cloud.points) {
            const QVector4D c = m.map(QVector4D(point, 1));
            if (c.w() > 0 && c.z() + c.w() >= 0) {
                p.drawPoint(QPointF((c.x() / c.w() * 0.5 + 0.5) * size.width(),
                    (1.0 - (c.y() / c.w() * 0.5 + 0.5)) * size.height()));
            }
        }
    }
}

QImage viewerNode(const Composition& comp, quint64 sceneNode, int64_t frame, QSize size,
    QSizeF frameSize, double scale, const Orbit& orbit, const TextureFn& texture, double fps)
{
    if (size.isEmpty())
        return QImage(size, QImage::Format_ARGB32_Premultiplied);
    const Drawing d
        = viewerDrawing(comp, sceneNode, frame, size, frameSize, scale, orbit, fps);
    QImage out = viewerBackground(d, size, orbit);
    const QImage drawn = rasterize(d.scene, d.camera, size, d.options, texture);
    QPainter p(&out);
    p.drawImage(0, 0, drawn);
    paintViewerOverlay(p, d, size);
    return out;
}

} // namespace kk::render::scene3d
