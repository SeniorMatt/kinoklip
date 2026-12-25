// SPDX-License-Identifier: GPL-3.0-or-later
// GlShadertoy — the Shadertoy effect (spec 242, issue 46): the shader the user pasted from
// shadertoy.com is wrapped by core/ShadertoyShader.cpp, compiled when its text changes and run over
// the layer with Shadertoy's uniforms: iChannel0 is the layer, iChannel1-3 the pictures chosen in
// the Inspector. A shader that does not compile leaves the picture as it is and writes the
// compiler's message to the log once. Reference for the uniforms and conventions: Shadertoy
// (shadertoy.com/howto) and Natron's Shadertoy plugin (openfx-misc, GPL).
#include "core/NodeRegistry.h"
#include "core/ShadertoyShader.h"
#include "core/VideoEffectKeys.h"
#include "media/ImageLoader.h"
#include "render/GlEffectBase.h"

#include <QDate>
#include <QFileInfo>
#include <QImage>
#include <QTime>

#include <algorithm>
#include <array>
#include <memory>
#include <string>
#include <utility>
#include <vector>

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

/// One compiled Shadertoy of one effect instance (the text of all its tabs and bindings is the
/// key) with the buffers it keeps from frame to frame. Every instance has its own, so two clips
/// with the same shader never feed each other, and a change of the text drops the old one.
struct Compiled
{
    quint64 instance = 0;
    QString key;
    shadertoy::Plan plan;
    GlProgram program[5]; ///< Buffer A to D, Image
    bool ok = false;
    PooledTarget cur[4]; ///< the buffers of the last frame drawn
    PooledTarget prev[4]; ///< the buffers of the frame before
    int64_t lastFrame = -1;
    std::array<float, 4> mouse {}; ///< iMouse of the last frame drawn
    int64_t startFrame = 0; ///< the frame the buffers were last reset at: iFrame 0
    QSize bufferSize;
    uint64_t used = 0;
};

class ShadertoyEffect final : public GlEffect
{
public:
    bool initialize(GlKit&, QString*) override { return true; } // built when the text is known

    void destroy(GlKit& kit) override
    {
        for (auto& c : m_cache)
            release(kit, *c);
        m_cache.clear();
        for (Channel& c : m_channels) {
            if (c.texture)
                kit.gl()->glDeleteTextures(1, &c.texture);
            c = {};
        }
    }

    QStringList channelPorts() const override
    {
        return {nodeports::iChannel(1), nodeports::iChannel(2), nodeports::iChannel(3)};
    }

    bool isIdentity(const ParamSet& p, int64_t) const override
    {
        return p.staticValue(k::ShadertoyCode).toString().trimmed().isEmpty();
    }

    PooledTarget apply(GlKit& kit, const EffectInput& in) override
    {
        GlFunctions* gl = kit.gl();
        const ParamSet& p = *in.params;
        Compiled* c = compiled(kit, p, in.instance);
        if (!c || !c->ok)
            return {};

        for (int i = 1; i <= 3; ++i)
            upload(gl, i, p.staticValue(k::shadertoyChannel(i)).toString());

        const QSize size = in.layer->size;
        const int64_t frame = in.localFrame;
        bool anyBuffer = false;
        for (int i = 0; i < 4; ++i)
            anyBuffer = anyBuffer || c->plan.used[i];
        const auto mouse = shadertoy::mouseUniform(p, frame, size.width(), size.height());
        if (anyBuffer) {
            if (!(c->lastFrame == frame && c->bufferSize == size && c->cur[firstUsed(*c)])) {
                drawBuffers(kit, in, *c, frame);
            } else if (mouse != c->mouse) {
                // The pointer moved on a still frame: that frame again, from the one before.
                for (int i = 0; i < 4; ++i) {
                    if (c->plan.used[i])
                        drawPass(kit, in, *c, i, *c->cur[i], frame);
                }
            }
            c->mouse = mouse;
        }

        PooledTarget out = kit.acquire(size, in.layer->format);
        drawPass(kit, in, *c, 4, *out, frame);
        return out;
    }

private:
    static int firstUsed(const Compiled& c)
    {
        for (int i = 0; i < 4; ++i) {
            if (c.plan.used[i])
                return i;
        }
        return 0;
    }

    static void release(GlKit& kit, Compiled& c)
    {
        for (GlProgram& pr : c.program)
            pr.destroy(kit.gl());
        for (int i = 0; i < 4; ++i) {
            c.cur[i] = {};
            c.prev[i] = {};
        }
    }

    /// The compiled shader of the parameters (built on first use, the least recently used of more
    /// than sixteen is dropped).
    Compiled* compiled(GlKit& kit, const ParamSet& p, quint64 instance)
    {
        GlFunctions* gl = kit.gl();
        QStringList buffers, bindings;
        for (int i = 0; i < 4; ++i)
            buffers << p.staticValue(k::shadertoyBuffer(i)).toString();
        for (int pass = 0; pass < 5; ++pass) {
            for (int ch = 0; ch < 4; ++ch)
                bindings << p.staticValue(k::shadertoyBinding(pass, ch)).toString();
        }
        const QString image = p.staticValue(k::ShadertoyCode).toString();
        const QString common = p.staticValue(k::ShadertoyCommon).toString();
        const QString key = image + QChar(0x1f) + common + QChar(0x1f) + buffers.join(QChar(0x1e))
            + QChar(0x1f) + bindings.join(QChar(','));
        ++m_clock;
        for (auto& c : m_cache) {
            if (c->instance == instance && c->key == key) {
                c->used = m_clock;
                return c.get();
            }
        }
        // The text of this instance changed: what it kept (programs, buffers) is of no use any
        // more, and must never show in the new shader.
        for (size_t i = m_cache.size(); i-- > 0;) {
            if (m_cache[i]->instance == instance) {
                release(kit, *m_cache[i]);
                m_cache.erase(m_cache.begin() + std::ptrdiff_t(i));
            }
        }
        if (m_cache.size() >= 16) {
            size_t oldest = 0;
            for (size_t i = 1; i < m_cache.size(); ++i) {
                if (m_cache[i]->used < m_cache[oldest]->used)
                    oldest = i;
            }
            release(kit, *m_cache[oldest]);
            m_cache.erase(m_cache.begin() + std::ptrdiff_t(oldest));
        }
        auto c = std::make_unique<Compiled>();
        c->instance = instance;
        c->key = key;
        c->used = m_clock;
        c->plan = shadertoy::makePlan(image, common, buffers, bindings);
        QString why = c->plan.error;
        c->ok = why.isEmpty();
        for (int pass = 0; pass < 5 && c->ok; ++pass) {
            if (!c->plan.used[pass])
                continue;
            const auto build = [&](bool zeroed) {
                const QByteArray source
                    = shadertoy::composePass(c->plan.common, c->plan.code[pass], pass == 4, zeroed).toUtf8();
                return c->program[pass].build(gl, pass == 4 ? "shadertoy" : "shadertoy buffer",
                    source.constData(), &why);
            };
            // Should the added zero values ever be in the way, the text as it is.
            if (!build(true) && !build(false)) {
                c->ok = false;
                break;
            }
            gl->glUseProgram(c->program[pass].id);
            for (int i = 0; i < 4; ++i)
                gl->glUniform1i(c->program[pass].uniform(gl, ("iChannel" + std::to_string(i)).c_str()), i);
            gl->glUseProgram(0);
        }
        if (!c->ok) {
            qWarning("Shadertoy: %s", qPrintable(why));
            for (GlProgram& pr : c->program)
                pr.destroy(gl);
        }
        m_cache.push_back(std::move(c));
        return m_cache.back().get();
    }

    /// The texture and size iChannel@p ch of pass @p pass reads.
    std::pair<GLuint, QSize> sourceOf(GlKit& kit, const EffectInput& in, const Compiled& c, int pass, int ch) const
    {
        const shadertoy::Source s = c.plan.source[pass][ch];
        using S = shadertoy::Source;
        const std::pair<GLuint, QSize> nothing {kit.transparentTexture(), QSize(1, 1)};
        if (s == S::Clip)
            return {in.layer->texture, in.layer->size};
        if (s == S::Picture1 || s == S::Picture2 || s == S::Picture3) {
            const int i = int(s) - int(S::Picture1);
            if (in.channels[i])
                return {in.channels[i]->texture, in.channels[i]->size};
            return {m_channels[i].texture ? m_channels[i].texture : kit.transparentTexture(),
                m_channels[i].size};
        }
        if (s >= S::BufferA) {
            const int j = int(s) - int(S::BufferA);
            if (!c.plan.used[j])
                return nothing;
            // A buffer that comes earlier is read as drawn in this frame, itself and later ones as
            // of the frame before; the Image reads them all as drawn now.
            const PooledTarget& t = pass == 4 || j < pass ? c.cur[j] : c.prev[j];
            if (t)
                return {t->texture, t->size};
        }
        return nothing;
    }

    /// Frames up to this one are replayed from the first when the playhead jumps, so a feedback
    /// shader reaches the state it would have after playing from the start.
    static constexpr int64_t kReplayFrames = 150;

    void drawBuffers(GlKit& kit, const EffectInput& in, Compiled& c, int64_t frame)
    {
        const QSize size = in.layer->size;
        // Playing on, or jumping a little forward: the buffers go on from where they are.
        const bool sameSize = c.bufferSize == size && c.cur[firstUsed(c)];
        if (c.lastFrame >= 0 && sameSize && frame > c.lastFrame
            && frame - c.lastFrame <= kReplayFrames) {
            for (int64_t f = c.lastFrame + 1; f <= frame; ++f)
                stepBuffers(kit, in, c, f, false);
            return;
        }
        // A jump (or the first frame): the buffers start empty, like Shadertoy's first frame, and
        // iFrame counts from there, so the shader's own start-up code (`if (iFrame == 0)`) runs.
        const int64_t from = frame >= 0 && frame <= kReplayFrames ? 0 : frame;
        c.startFrame = from;
        c.bufferSize = size;
        for (int64_t f = from; f <= frame; ++f)
            stepBuffers(kit, in, c, f, f == from);
    }

    /// Draws every buffer of frame @p frame; @p first starts them empty.
    void stepBuffers(GlKit& kit, const EffectInput& in, Compiled& c, int64_t frame, bool first)
    {
        const QSize size = in.layer->size;
        for (int i = 0; i < 4; ++i) {
            if (!c.plan.used[i]) {
                c.cur[i] = {};
                c.prev[i] = {};
                continue;
            }
            if (first) {
                c.prev[i] = kit.acquire(size, GL_RGBA32F);
                kit.bindTarget(*c.prev[i]);
                kit.clearTransparent();
            } else {
                c.prev[i] = std::move(c.cur[i]);
            }
            c.cur[i] = kit.acquire(size, GL_RGBA32F);
        }
        c.lastFrame = frame;
        for (int i = 0; i < 4; ++i) {
            if (c.plan.used[i])
                drawPass(kit, in, c, i, *c.cur[i], frame);
        }
    }

    void drawPass(GlKit& kit, const EffectInput& in, const Compiled& c, int pass,
        const RenderTarget& target, int64_t frame)
    {
        GlFunctions* gl = kit.gl();
        const GlProgram& program = c.program[pass];
        kit.bindTarget(target);
        kit.clearTransparent(); // a shader that discards must not show another shader's leftovers
        kit.setBlendOver(false);
        gl->glUseProgram(program.id);
        kit.setFullscreen(program);
        const ParamSet& p = *in.params;
        const auto at = [&](const char* name) { return program.uniform(gl, name); };

        bool anyBuffer = false;
        for (int i = 0; i < 4; ++i)
            anyBuffer = anyBuffer || c.plan.used[i];
        const float width = float(in.layer->size.width());
        const float height = float(in.layer->size.height());
        const double speed = p.value(k::ShadertoySpeed, frame, 1.0);
        const double offset = p.value(k::ShadertoyTimeOffset, frame, 0.0);
        const double seconds = double(frame) / std::max(1.0, in.fps) * speed + offset;
        gl->glUniform3f(at("iResolution"), width, height, 1.f);
        gl->glUniform1f(at("iTime"), float(seconds));
        gl->glUniform1f(at("iTimeDelta"), float(1.0 / std::max(1.0, in.fps)));
        // With buffers iFrame counts from the last reset of the buffers (0 on the first frame).
        gl->glUniform1i(at("iFrame"), int(anyBuffer ? frame - c.startFrame : frame));
        const auto m = shadertoy::mouseUniform(p, frame, width, height);
        gl->glUniform4f(at("iMouse"), m[0], m[1], m[2], m[3]);
        // Alpha: "auto" takes the shader's only when the Image works on the clip.
        const QString alphaMode = p.staticValue(k::ShadertoyAlpha).toString();
        bool readsClip = false;
        for (int ch = 0; ch < 4; ++ch) {
            const QString name = QStringLiteral("iChannel%1").arg(ch);
            readsClip = readsClip
                || (c.plan.source[4][ch] == shadertoy::Source::Clip
                    && (c.plan.code[4].contains(name) || c.plan.common.contains(name)));
        }
        const bool opaque = alphaMode == QLatin1String("opaque") || (alphaMode != QLatin1String("shader") && !readsClip);
        gl->glUniform1i(at("kkOpaque"), opaque ? 1 : 0);
        const QDate date = QDate::currentDate();
        gl->glUniform4f(at("iDate"), float(date.year()), float(date.month() - 1),
            float(date.day()), float(QTime(0, 0).secsTo(QTime::currentTime())));
        gl->glUniform1f(at("iSampleRate"), 44100.f);
        gl->glUniform1f(at("iFrameRate"), float(std::max(1.0, in.fps)));
        const float times[4] = {0.f, 0.f, 0.f, 0.f};
        gl->glUniform1fv(at("iChannelTime"), 4, times);
        float sizes[12] = {};
        for (int ch = 0; ch < 4; ++ch) {
            const auto [texture, size] = sourceOf(kit, in, c, pass, ch);
            sizes[ch * 3] = float(size.width());
            sizes[ch * 3 + 1] = float(size.height());
            sizes[ch * 3 + 2] = 1.f;
            kit.bindTexture(ch, texture);
        }
        gl->glUniform3fv(at("iChannelResolution"), 4, sizes);
        kit.drawQuad();
    }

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
    std::vector<std::unique_ptr<Compiled>> m_cache;
    uint64_t m_clock = 0;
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
