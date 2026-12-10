// SPDX-License-Identifier: GPL-3.0-or-later
// GlShadertoy — the Shadertoy effect (spec 242, issue 46): the shader the user pasted from
// shadertoy.com is wrapped by core/ShadertoyShader.cpp, compiled when its text changes and run over
// the layer with Shadertoy's uniforms: iChannel0 is the layer, iChannel1-3 the pictures chosen in
// the Inspector. A shader that does not compile leaves the picture as it is and writes the
// compiler's message to the log once. Reference for the uniforms and conventions: Shadertoy
// (shadertoy.com/howto) and Natron's Shadertoy plugin (openfx-misc, GPL).
#include "core/ShadertoyShader.h"
#include "core/VideoEffectKeys.h"
#include "media/ImageLoader.h"
#include "render/GlEffectBase.h"

#include <QDate>
#include <QFileInfo>
#include <QImage>
#include <QTime>

#include <algorithm>

namespace kk::render {

namespace {

using namespace fx;
namespace k = fxkeys;

/// One picture of iChannel1-3, uploaded again when its file or time stamp changes.
struct Channel
{
    GLuint texture = 0;
    QString key;
    QSize size {1, 1};
};

class ShadertoyEffect final : public PassEffect
{
public:
    bool initialize(GlKit&, QString*) override { return true; } // built when the text is known

    void destroy(GlKit& kit) override
    {
        PassEffect::destroy(kit);
        for (Channel& c : m_channels) {
            if (c.texture)
                kit.gl()->glDeleteTextures(1, &c.texture);
            c = {};
        }
    }

    bool isIdentity(const ParamSet& p, int64_t) const override
    {
        return p.staticValue(k::ShadertoyCode).toString().trimmed().isEmpty();
    }

    PooledTarget apply(GlKit& kit, const EffectInput& in) override
    {
        GlFunctions* gl = kit.gl();
        const ParamSet& p = *in.params;
        const QString code = p.staticValue(k::ShadertoyCode).toString();
        if (!m_ready || code != m_code) {
            m_program.destroy(gl);
            m_ready = false;
            m_code = code;
            QString why;
            const QByteArray source = shadertoy::compose(code).toUtf8();
            if (build(kit, "shadertoy", source.constData(), &why)) {
                m_ready = true;
                m_error.clear();
                gl->glUseProgram(m_program.id);
                for (int i = 0; i < 4; ++i)
                    gl->glUniform1i(
                        uniform(kit, ("iChannel" + std::to_string(i)).c_str()), i);
                gl->glUseProgram(0);
            } else if (why != m_error) {
                m_error = why;
                qWarning("Shadertoy: %s", qPrintable(why));
            }
        }
        if (!m_ready)
            return {};

        for (int i = 1; i <= 3; ++i)
            upload(gl, i, p.staticValue(k::shadertoyChannel(i)).toString());

        const float width = float(in.layer->size.width());
        const float height = float(in.layer->size.height());
        const double speed = p.value(k::ShadertoySpeed, in.localFrame, 1.0);
        const double offset = p.value(k::ShadertoyTimeOffset, in.localFrame, 0.0);
        const double seconds = double(in.localFrame) / std::max(1.0, in.fps) * speed + offset;
        const float mx = float(p.value(k::ShadertoyMouseX, in.localFrame, 50.0) / 100.0 * width);
        const float my = float(p.value(k::ShadertoyMouseY, in.localFrame, 50.0) / 100.0 * height);
        const bool down = fxmath::boolParam(p, k::ShadertoyMouseDown, false);

        PooledTarget out = begin(kit, *in.layer);
        gl->glUniform3f(uniform(kit, "iResolution"), width, height, 1.f);
        gl->glUniform1f(uniform(kit, "iTime"), float(seconds));
        gl->glUniform1f(uniform(kit, "iTimeDelta"), float(1.0 / std::max(1.0, in.fps)));
        gl->glUniform1i(uniform(kit, "iFrame"), int(in.localFrame));
        // Shadertoy: xy the pointer, zw the click position (negative while not pressed).
        gl->glUniform4f(uniform(kit, "iMouse"), mx, my, down ? mx : -mx, down ? my : -my);
        const QDate date = QDate::currentDate();
        gl->glUniform4f(uniform(kit, "iDate"), float(date.year()), float(date.month() - 1),
            float(date.day()), float(QTime(0, 0).secsTo(QTime::currentTime())));
        gl->glUniform1f(uniform(kit, "iSampleRate"), 44100.f);
        gl->glUniform1f(uniform(kit, "iFrameRate"), float(std::max(1.0, in.fps)));
        const float times[4] = {0.f, 0.f, 0.f, 0.f};
        gl->glUniform1fv(uniform(kit, "iChannelTime"), 4, times);
        float sizes[12] = {width, height, 1.f}; // iChannel0 is the layer
        for (int i = 1; i <= 3; ++i) {
            sizes[i * 3] = float(m_channels[i - 1].size.width());
            sizes[i * 3 + 1] = float(m_channels[i - 1].size.height());
            sizes[i * 3 + 2] = 1.f;
        }
        gl->glUniform3fv(uniform(kit, "iChannelResolution"), 4, sizes);
        for (int i = 1; i <= 3; ++i)
            kit.bindTexture(i, m_channels[i - 1].texture);
        draw(kit, *in.layer);
        return out;
    }

private:
    /// Puts the picture of @p path (or one black pixel) into iChannel@p unit.
    void upload(GlFunctions* gl, int unit, const QString& path)
    {
        Channel& c = m_channels[unit - 1];
        const QFileInfo info(path);
        const QString key = path.isEmpty()
            ? QString()
            : path + QLatin1Char('|') + QString::number(info.lastModified().toMSecsSinceEpoch())
                + QLatin1Char('|') + QString::number(info.size());
        if (c.texture && key == c.key)
            return;
        QImage image;
        if (!path.isEmpty())
            image = media::ImageLoader::loadCached(path).image;
        if (image.isNull()) {
            image = QImage(1, 1, QImage::Format_RGBA8888);
            image.fill(Qt::black);
        } else {
            image = image.convertToFormat(QImage::Format_RGBA8888); // straight alpha, like Shadertoy
        }
        if (!c.texture)
            gl->glGenTextures(1, &c.texture);
        gl->glBindTexture(GL_TEXTURE_2D, c.texture);
        gl->glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
        gl->glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, image.width(), image.height(), 0, GL_RGBA,
            GL_UNSIGNED_BYTE, image.constBits());
        gl->glGenerateMipmap(GL_TEXTURE_2D);
        // Shadertoy's default for a picture: mipmapped, linear, repeating.
        gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
        gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
        gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
        gl->glBindTexture(GL_TEXTURE_2D, 0);
        c.key = key;
        c.size = image.size();
    }

    Channel m_channels[3];
    QString m_code;
    QString m_error;
    bool m_ready = false;
};

const GlEffectFactory kTable[] = {
    {fxid::Shadertoy, &make<ShadertoyEffect>},
};

} // namespace

std::span<const GlEffectFactory> shadertoyGlEffects()
{
    return kTable;
}

} // namespace kk::render
