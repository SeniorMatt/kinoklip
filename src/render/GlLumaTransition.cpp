// SPDX-License-Identifier: GPL-3.0-or-later
// GlLumaTransition — the luma (custom image) wipe on the GPU. The mask picture is uploaded once
// per pattern or file (a one-channel texture, filtered linearly, stretched over the frame); the
// shader applies render/LumaWipe.h's formula per pixel.
#include "render/GlShaderTransition.h"
#include "render/LumaWipe.h"

#include <QDateTime>
#include <QFileInfo>

namespace kk::render {

namespace {

const char* const kLumaWipe = R"(
uniform sampler2D uA;
uniform sampler2D uB;
uniform sampler2D uMask;
uniform float uProgress;
uniform float uSoft;   // 0..1
uniform int uInvert;
void main()
{
    float l = texture(uMask, vUv).r;
    if (uInvert != 0)
        l = 1.0 - l;
    float m;
    if (uProgress <= 0.0) {
        m = 0.0;
    } else if (uProgress >= 1.0) {
        m = 1.0;
    } else {
        float p = uProgress * (1.0 + uSoft);
        m = uSoft <= 0.000001 ? step(l, p) : smoothstep(l, l + uSoft, p);
    }
    fragColor = mix(texture(uA, vUv), texture(uB, vUv), m);
}
)";

class LumaWipeTransition final : public GlTransition
{
public:
    bool initialize(GlKit& kit, QString* why) override
    {
        if (!m_program.build(kit.gl(), "luma_wipe", kLumaWipe, why))
            return false;
        GlFunctions* gl = kit.gl();
        gl->glUseProgram(m_program.id);
        gl->glUniform1i(m_program.uniform(gl, "uA"), 0);
        gl->glUniform1i(m_program.uniform(gl, "uB"), 1);
        gl->glUniform1i(m_program.uniform(gl, "uMask"), 2);
        gl->glUseProgram(0);
        return true;
    }

    void destroy(GlKit& kit) override
    {
        m_program.destroy(kit.gl());
        if (m_mask) {
            kit.gl()->glDeleteTextures(1, &m_mask);
            m_mask = 0;
        }
    }

    void draw(GlKit& kit, const TransitionInput& in) override
    {
        GlFunctions* gl = kit.gl();
        const QString pattern = staticChoice(*in.params, luma::kPatternKey, QStringLiteral("radial"));
        const QString file = staticChoice(*in.params, luma::kImageKey);
        uploadMask(gl, pattern, file);
        gl->glUseProgram(m_program.id);
        kit.setFullscreen(m_program);
        setFloat(kit, m_program, "uProgress", in.progress);
        setFloat(kit, m_program, "uSoft",
            std::clamp(numberParam(in, tkeys::Softness, 20), 0.0, 100.0) / 100.0);
        setInt(kit, m_program, "uInvert", staticBool(*in.params, tkeys::Invert, false) ? 1 : 0);
        kit.bindTexture(0, in.a);
        kit.bindTexture(1, in.b);
        kit.bindTexture(2, m_mask);
        kit.drawQuad();
        gl->glActiveTexture(GL_TEXTURE0);
    }

private:
    /// (Re)uploads the mask when the pattern or the file (or its time stamp) changed.
    void uploadMask(GlFunctions* gl, const QString& pattern, const QString& file)
    {
        const QFileInfo info(file);
        const QString key = pattern == QLatin1String(luma::kImagePattern)
            ? pattern + QLatin1Char('|') + file + QLatin1Char('|')
                + QString::number(info.lastModified().toMSecsSinceEpoch()) + QLatin1Char('|')
                + QString::number(info.size())
            : pattern;
        if (m_mask && key == m_key)
            return;
        const QImage image = luma::maskFor(pattern, file);
        if (!m_mask) {
            gl->glGenTextures(1, &m_mask);
            gl->glBindTexture(GL_TEXTURE_2D, m_mask);
            gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        } else {
            gl->glBindTexture(GL_TEXTURE_2D, m_mask);
        }
        // QImage rows are padded to 4 bytes, which is GL's default unpack alignment; row 0 is the
        // top of the picture, like every texture of the compositor.
        gl->glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
        gl->glTexImage2D(GL_TEXTURE_2D, 0, GL_R8, image.width(), image.height(), 0, GL_RED,
            GL_UNSIGNED_BYTE, image.constBits());
        gl->glBindTexture(GL_TEXTURE_2D, 0);
        m_key = key;
    }

    GlProgram m_program;
    GLuint m_mask = 0;
    QString m_key;
};

} // namespace

void appendLumaTransition(std::vector<GlTransitionFactory>& out)
{
    out.push_back({QLatin1String(luma::kTransitionId),
        [] { return std::unique_ptr<GlTransition>(std::make_unique<LumaWipeTransition>()); }});
}

} // namespace kk::render
