// SPDX-License-Identifier: GPL-3.0-or-later
// GlPluginEffect — see GlPluginEffect.h.
#include "render/GlPluginEffect.h"

#include "core/NodeRegistry.h"
#include "media/ImageLoader.h"
#include "plugins/PluginRegistry.h"
#include "render/GlOfxEffect.h"
#include "render/GlEffectBase.h"
#include "render/GlShaderTransition.h"
#include "render/PluginShader.h"

#include <QColor>
#include <QFileInfo>

#include <algorithm>
#include <cmath>

namespace kk::render {

namespace {

using plugins::ParamKind;
using plugins::PluginParam;
using plugins::PluginShaderSpec;

QColor colorOf(const ParamSet& set, const PluginParam& p)
{
    const auto it = set.statics.constFind(p.key);
    if (it == set.statics.constEnd())
        return p.colorDefault;
    QColor c = it->value<QColor>();
    if (!c.isValid())
        c = QColor::fromString(it->toString());
    return c.isValid() ? c : p.colorDefault;
}

int choiceIndex(const ParamSet& set, const PluginParam& p)
{
    const QString value = set.statics.value(p.key, p.stringDefault).toString();
    int index = int(p.choices.indexOf(value));
    if (index < 0)
        index = int(std::max<qsizetype>(0, p.choices.indexOf(p.stringDefault)));
    return index;
}

/// Writes parameter @p p of @p set at @p frame into uniform @p loc of the current program.
/// Numbers are clamped to the manifest's min..max: a keyframe curve may overshoot, a shader
/// should never see a value its author did not plan for.
void setParam(GlFunctions* gl, GLint loc, const PluginParam& p, const ParamSet& set, int64_t frame)
{
    if (loc < 0)
        return;
    switch (p.type) {
    case ParamKind::Number: {
        const double v = std::clamp(set.value(p.key, frame, p.def), p.min, p.max);
        gl->glUniform1f(loc, float(v));
        break;
    }
    case ParamKind::Integer: {
        const double v = std::clamp(set.value(p.key, frame, p.def), p.min, p.max);
        gl->glUniform1i(loc, int(std::lround(v)));
        break;
    }
    case ParamKind::Boolean:
        gl->glUniform1i(loc, set.statics.value(p.key, p.boolDefault).toBool() ? 1 : 0);
        break;
    case ParamKind::Choice:
        gl->glUniform1i(loc, choiceIndex(set, p));
        break;
    case ParamKind::Color: {
        const QColor c = colorOf(set, p);
        gl->glUniform4f(
            loc, float(c.redF()), float(c.greenF()), float(c.blueF()), float(c.alphaF()));
        break;
    }
    case ParamKind::String:
    case ParamKind::Point: // two numbers: set by the effect
    case ParamKind::Image: // textures
    case ParamKind::Mask:
        break;
    }
}

/// The picture of an image or mask parameter's file, uploaded.
struct InputTexture
{
    GLuint texture = 0;
    QString key;
};

/// A video effect made of the plugin's fragment shader, or of its passes.
class PluginShaderEffect final : public GlEffect
{
public:
    explicit PluginShaderEffect(std::shared_ptr<const PluginShaderSpec> spec)
        : m_spec(std::move(spec))
    { }

    bool initialize(GlKit& kit, QString* why) override
    {
        GlFunctions* gl = kit.gl();
        for (const PluginParam& p : m_spec->params) {
            if (p.type == ParamKind::Image || p.type == ParamKind::Mask)
                m_inputs.append(p);
        }
        QStringList names;
        for (const plugins::PluginShaderPass& pass : m_spec->passes) {
            if (!pass.name.isEmpty() && !names.contains(pass.name))
                names.append(pass.name);
        }
        const QVector<PluginShaderSpec> specs = pluginshader::passSpecs(*m_spec);
        for (int i = 0; i < specs.size(); ++i) {
            Pass pass;
            if (!m_spec->passes.isEmpty()) {
                pass.scale = m_spec->passes[i].scale;
                pass.repeat = m_spec->passes[i].repeat;
                pass.buffer = int(names.indexOf(m_spec->passes[i].name));
            }
            const std::string source = pluginshader::composeEffect(specs[i]);
            const std::string name = m_spec->fullId.toStdString();
            // The prelude already carries the common helpers.
            if (!pass.program.build(gl, name.c_str(), source.c_str(), why)) {
                if (why && !m_spec->passes.isEmpty())
                    *why = specs[i].file + QStringLiteral(": ") + *why;
                plugins::PluginRegistry::instance().reportShaderError(
                    m_spec->fullId, why ? *why : QString());
                destroy(kit);
                return false;
            }
            const GlProgram& pr = pass.program;
            gl->glUseProgram(pr.id);
            gl->glUniform1i(pr.uniform(gl, "uTex"), 0);
            gl->glUniform1i(pr.uniform(gl, "uSource"), 1);
            for (int k = 0; k < m_inputs.size(); ++k)
                gl->glUniform1i(
                    pr.uniform(gl, uniformOf(m_inputs[k]).constData()), kFirstInputUnit + k);
            for (int k = 0; k < names.size(); ++k)
                gl->glUniform1i(pr.uniform(gl, ("buf_" + names[k].toUtf8()).constData()),
                    kFirstBufferUnit + k);
            gl->glUseProgram(0);
            pass.resolution = pr.uniform(gl, "uResolution");
            pass.scaleLoc = pr.uniform(gl, "uScale");
            pass.time = pr.uniform(gl, "uTime");
            pass.frame = pr.uniform(gl, "uFrame");
            pass.fps = pr.uniform(gl, "uFps");
            pass.content = pr.uniform(gl, "uContent");
            pass.iteration = pr.uniform(gl, "uIteration");
            for (const PluginParam& p : m_spec->params)
                pass.loc.push_back(pr.uniform(gl, uniformOf(p).constData()));
            for (const PluginParam& p : std::as_const(m_inputs))
                pass.connected.push_back(
                    pr.uniform(gl, (uniformOf(p) + "Connected").constData()));
            m_passes.push_back(std::move(pass));
        }
        plugins::PluginRegistry::instance().reportShaderError(m_spec->fullId, {});
        return true;
    }

    void destroy(GlKit& kit) override
    {
        for (Pass& pass : m_passes)
            pass.program.destroy(kit.gl());
        m_passes.clear();
        for (const InputTexture& t : std::as_const(m_textures))
            kit.gl()->glDeleteTextures(1, &t.texture);
        m_textures.clear();
    }

    double paddingPx(const ParamSet&, int64_t) const override { return m_spec->paddingPx; }

    QStringList channelPorts() const override
    {
        QStringList ports;
        for (const PluginParam& p : m_spec->params) {
            if (p.type == ParamKind::Image || p.type == ParamKind::Mask)
                ports << nodeports::pluginInput(p.key);
        }
        return ports;
    }

    PooledTarget apply(GlKit& kit, const EffectInput& in) override
    {
        GlFunctions* gl = kit.gl();
        const fx::LayerGeometry g = fx::layerGeometry(in);
        // A wired node wins over the parameter's file.
        std::vector<GLuint> inputs(size_t(m_inputs.size()), 0);
        for (int k = 0; k < m_inputs.size(); ++k) {
            if (in.channels[k])
                inputs[size_t(k)] = in.channels[k]->texture;
            else
                inputs[size_t(k)] = fileTexture(gl, m_inputs[k], *in.params);
        }

        std::vector<PooledTarget> outputs(m_passes.size());
        const RenderTarget* previous = in.layer;
        const RenderTarget* buffers[plugins::kMaxNamedPasses] = {};
        for (size_t i = 0; i < m_passes.size(); ++i) {
            const Pass& pass = m_passes[i];
            const QSize size(std::max(1, int(std::lround(in.layer->size.width() * pass.scale))),
                std::max(1, int(std::lround(in.layer->size.height() * pass.scale))));
            for (int r = 0; r < pass.repeat; ++r) {
                PooledTarget out = kit.acquire(size, in.layer->format);
                kit.bindTarget(*out);
                kit.setBlendOver(false);
                gl->glUseProgram(pass.program.id);
                kit.setFullscreen(pass.program);
                gl->glUniform2f(pass.resolution, float(g.width * pass.scale),
                    float(g.height * pass.scale));
                gl->glUniform1f(pass.scaleLoc, float(in.scale * pass.scale));
                gl->glUniform1f(pass.time, float(double(in.localFrame) / in.fps));
                gl->glUniform1f(pass.frame, float(in.localFrame));
                gl->glUniform1f(pass.fps, float(in.fps));
                gl->glUniform4f(pass.content, g.x0, g.y0, g.x1, g.y1);
                gl->glUniform1f(pass.iteration, float(r));
                for (size_t k = 0; k < pass.loc.size(); ++k) {
                    const PluginParam& p = m_spec->params[qsizetype(k)];
                    if (p.type == ParamKind::Point) {
                        // Fractions of the picture, mapped into the layer with its margin.
                        const double x = in.params->value(
                            p.key + QLatin1Char('X'), in.localFrame, p.defX);
                        const double y = in.params->value(
                            p.key + QLatin1Char('Y'), in.localFrame, p.defY);
                        gl->glUniform2f(pass.loc[k], float(g.x0 + x * (g.x1 - g.x0)),
                            float(g.y0 + y * (g.y1 - g.y0)));
                    } else {
                        setParam(gl, pass.loc[k], p, *in.params, in.localFrame);
                    }
                }
                kit.bindTexture(0, previous->texture);
                kit.bindTexture(1, in.layer->texture);
                for (size_t k = 0; k < inputs.size(); ++k) {
                    gl->glUniform1i(pass.connected[k], inputs[k] ? 1 : 0);
                    kit.bindTexture(kFirstInputUnit + int(k),
                        inputs[k] ? inputs[k] : kit.transparentTexture());
                }
                for (int k = 0; k < plugins::kMaxNamedPasses; ++k) {
                    // Never the picture being drawn into: `out` is a new target.
                    kit.bindTexture(kFirstBufferUnit + k,
                        buffers[k] ? buffers[k]->texture : kit.transparentTexture());
                }
                kit.drawQuad();
                outputs[i] = std::move(out);
                previous = outputs[i].get();
                if (pass.buffer >= 0)
                    buffers[pass.buffer] = previous;
            }
            // A later pass of the same name replaced the buffer: the older picture stays alive
            // in `outputs` until the effect is done.
        }
        return std::move(outputs.back());
    }

private:
    static constexpr int kFirstInputUnit = 2;
    static constexpr int kFirstBufferUnit = 5;

    struct Pass
    {
        GlProgram program;
        double scale = 1.0;
        int repeat = 1;
        int buffer = -1; ///< index of its buf_ name
        std::vector<GLint> loc;
        std::vector<GLint> connected;
        GLint resolution = -1, scaleLoc = -1, time = -1, frame = -1, fps = -1, content = -1,
              iteration = -1;
    };

    static QByteArray uniformOf(const PluginParam& p)
    {
        return pluginshader::uniformName(p.key).toUtf8();
    }

    /// The parameter's picture file as a texture (0: none). Premultiplied; a mask's coverage is
    /// its brightness times its alpha, in the alpha channel like a mask node's.
    GLuint fileTexture(GlFunctions* gl, const PluginParam& p, const ParamSet& set)
    {
        const QString path = set.statics.value(p.key).toString();
        if (path.isEmpty())
            return 0;
        const bool mask = p.type == ParamKind::Mask;
        const QFileInfo info(path);
        const QString key = path + QLatin1Char('|')
            + QString::number(info.lastModified().toMSecsSinceEpoch()) + QLatin1Char('|')
            + QString::number(info.size()) + (mask ? QStringLiteral("|m") : QString());
        for (const InputTexture& t : std::as_const(m_textures)) {
            if (t.key == key)
                return t.texture;
        }
        QImage image = media::ImageLoader::loadCached(path).image;
        if (image.isNull())
            return 0;
        image = image.convertToFormat(QImage::Format_RGBA8888_Premultiplied);
        if (mask) {
            for (int y = 0; y < image.height(); ++y) {
                uchar* line = image.scanLine(y);
                for (int x = 0; x < image.width(); ++x) {
                    uchar* px = line + 4 * x;
                    // Premultiplied, so the luma already carries the alpha.
                    px[3] = uchar((px[0] * 54 + px[1] * 183 + px[2] * 19 + 128) >> 8);
                }
            }
        }
        InputTexture t;
        t.key = key;
        gl->glGenTextures(1, &t.texture);
        gl->glActiveTexture(GL_TEXTURE0);
        gl->glBindTexture(GL_TEXTURE_2D, t.texture);
        gl->glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
        gl->glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, image.width(), image.height(), 0, GL_RGBA,
            GL_UNSIGNED_BYTE, image.constBits());
        gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        // Several clips may use different pictures: keep a few, the oldest goes first.
        if (m_textures.size() >= 8) {
            gl->glDeleteTextures(1, &m_textures.first().texture);
            m_textures.removeFirst();
        }
        m_textures.append(t);
        return t.texture;
    }

    std::shared_ptr<const PluginShaderSpec> m_spec;
    std::vector<Pass> m_passes;
    QVector<PluginParam> m_inputs; ///< the image and mask parameters, in channel order
    QVector<InputTexture> m_textures;
};

/// A transition made of the plugin's fragment shader; the plain ShaderTransition runs it.
class PluginShaderTransition final : public GlTransition
{
public:
    explicit PluginShaderTransition(std::shared_ptr<const PluginShaderSpec> spec)
        : m_spec(std::move(spec))
    {
        m_inner = std::make_unique<ShaderTransition>(m_spec->fullId.toStdString(),
            pluginshader::composeTransition(*m_spec),
            [spec = m_spec](GlKit& kit, const GlProgram& program, const TransitionInput& in) {
                GlFunctions* gl = kit.gl();
                gl->glUniform2f(program.uniform(gl, "uResolution"), float(in.size.width()),
                    float(in.size.height()));
                for (const PluginParam& p : spec->params)
                    setParam(gl,
                        program.uniform(gl, pluginshader::uniformName(p.key).toUtf8().constData()),
                        p, *in.params, in.localFrame);
            });
    }
    bool initialize(GlKit& kit, QString* why) override
    {
        const bool ok = m_inner->initialize(kit, why);
        plugins::PluginRegistry::instance().reportShaderError(
            m_spec->fullId, ok ? QString() : *why);
        return ok;
    }
    void destroy(GlKit& kit) override { m_inner->destroy(kit); }
    void draw(GlKit& kit, const TransitionInput& in) override { m_inner->draw(kit, in); }

private:
    std::shared_ptr<const PluginShaderSpec> m_spec;
    std::unique_ptr<ShaderTransition> m_inner;
};

} // namespace

bool isPluginId(const QString& id)
{
    return id.startsWith(QLatin1String(plugins::kIdPrefix)) || isOfxId(id);
}

std::unique_ptr<GlEffect> makePluginEffect(const QString& fullId)
{
    if (isOfxId(fullId))
        return makeOfxEffect(fullId);
    const auto spec = plugins::PluginRegistry::instance().shaderSpec(fullId);
    if (!spec || spec->transition)
        return nullptr;
    return std::make_unique<PluginShaderEffect>(spec);
}

std::unique_ptr<GlTransition> makePluginTransition(const QString& fullId)
{
    if (isOfxId(fullId))
        return makeOfxTransition(fullId);
    const auto spec = plugins::PluginRegistry::instance().shaderSpec(fullId);
    if (!spec || !spec->transition)
        return nullptr;
    return std::make_unique<PluginShaderTransition>(spec);
}

} // namespace kk::render
