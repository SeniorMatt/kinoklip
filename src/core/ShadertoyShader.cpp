// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/ShadertoyShader.h"

#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>

namespace kk::shadertoy {

namespace {

// Shadertoy's origin is the bottom-left corner and the pictures of the renderer have their first
// row at the top: every texture function of the pasted code flips the y of its coordinate.
const char kPrelude[] = R"(uniform sampler2D iChannel0;
uniform sampler2D iChannel1;
uniform sampler2D iChannel2;
uniform sampler2D iChannel3;
uniform vec3 iResolution;
uniform float iTime;
uniform float iTimeDelta;
uniform int iFrame;
uniform vec4 iMouse;
uniform vec4 iDate;
uniform float iSampleRate;
uniform float iFrameRate;
uniform float iChannelTime[4];
uniform vec3 iChannelResolution[4];
vec4 kkTexture(sampler2D s, vec2 uv) { return texture(s, vec2(uv.x, 1.0 - uv.y)); }
vec4 kkTexture(sampler2D s, vec2 uv, float bias) { return texture(s, vec2(uv.x, 1.0 - uv.y), bias); }
vec4 kkTextureLod(sampler2D s, vec2 uv, float lod) { return textureLod(s, vec2(uv.x, 1.0 - uv.y), lod); }
vec4 kkTextureGrad(sampler2D s, vec2 uv, vec2 dx, vec2 dy) { return textureGrad(s, vec2(uv.x, 1.0 - uv.y), vec2(dx.x, -dx.y), vec2(dy.x, -dy.y)); }
vec4 kkTexelFetch(sampler2D s, ivec2 p, int lod) { return texelFetch(s, ivec2(p.x, textureSize(s, lod).y - 1 - p.y), lod); }
#define texture kkTexture
#define textureLod kkTextureLod
#define textureGrad kkTextureGrad
#define texelFetch kkTexelFetch
#define texture2D kkTexture
#define texture2DLod kkTextureLod
#define iGlobalTime iTime
#define iGlobalDelta iTimeDelta
#define iGlobalFrame iFrame
const vec2 iChannelOffset[4] = vec2[4](vec2(0.0), vec2(0.0), vec2(0.0), vec2(0.0));
)";

const char kBufferMain[] = R"(
void main()
{
    // Opaque to start with: most shaders only write the colour and never the alpha.
    vec4 shaderColor = vec4(0.0, 0.0, 0.0, 1.0);
    vec2 fragCoord = vec2(vUv.x, 1.0 - vUv.y) * iResolution.xy;
    mainImage(shaderColor, fragCoord);
    fragColor = shaderColor;
}
)";

const char kMain[] = R"(
void main()
{
    // Opaque to start with: most shaders only write the colour and never the alpha.
    vec4 shaderColor = vec4(0.0, 0.0, 0.0, 1.0);
    vec2 fragCoord = vec2(vUv.x, 1.0 - vUv.y) * iResolution.xy;
    mainImage(shaderColor, fragCoord);
    // The alpha of the result is the shader's own (as in Natron's Shadertoy plugin, openfx-misc):
    // the picture of iChannel0 is premultiplied, so is the result; a colour above its alpha is
    // brought down to it.
    float alpha = clamp(shaderColor.a, 0.0, 1.0);
    fragColor = vec4(min(clamp(shaderColor.rgb, 0.0, 1.0), vec3(alpha)), alpha);
}
)";

} // namespace

QString defaultSource()
{
    return QStringLiteral(
        "// Paste a shader from shadertoy.com here (the text of its \"Image\" tab).\n"
        "// iChannel0 is the clip; iChannel1-3 are the pictures chosen below.\n"
        "void mainImage(out vec4 fragColor, in vec2 fragCoord)\n"
        "{\n"
        "    vec2 uv = fragCoord / iResolution.xy;\n"
        "    vec2 wave = vec2(0.0, 0.012 * sin(uv.x * 20.0 + iTime * 3.0));\n"
        "    vec4 clip = texture(iChannel0, uv + wave);\n"
        "    vec3 col = clip.rgb;\n"
        "    col *= 0.75 + 0.25 * cos(iTime + uv.xyx * 4.0 + vec3(0.0, 2.0, 4.0));\n"
        "    fragColor = vec4(col, clip.a);\n"
        "}\n");
}

QString sanitize(const QString& source)
{
    // Lines a Shadertoy page never shows but pasted code often carries: a version line and
    // extension lines (the host sets the version; the derivatives are built in), and the uniforms
    // the prelude already declares (Natron's shader examples declare them again).
    static const QRegularExpression kStrip(
        QStringLiteral("^[ \\t]*(#version\\b.*|#extension\\b.*"
                       "|uniform[ \\t]+\\w+[ \\t]+(iResolution|iTime|iTimeDelta|iFrame|iFrameRate|iMouse|iDate"
                       "|iSampleRate|iChannelTime|iChannelResolution|iChannel[0-3])[ \\t]*(\\[[^\\]]*\\])?[ \\t]*;.*"
                       "|const[ \\t]+vec2[ \\t]+iChannelOffset\\b.*)$"),
        QRegularExpression::MultilineOption);
    QString out = source;
    out.replace(kStrip, QString());
    // `out vec4` leaves the colour undefined on entry; `inout` hands over the opaque start value
    // of main() (a shader that writes only the colour keeps alpha 1, as on shadertoy.com).
    static const QRegularExpression kOut(QStringLiteral("\\bmainImage\\s*\\(\\s*out\\s+vec4\\b"));
    out.replace(kOut, QStringLiteral("mainImage(inout vec4"));
    return out;
}

QString composePass(const QString& common, const QString& code, bool image)
{
    // main() comes before the shader's own text, with mainImage declared ahead: a shader's
    // #define of a short name (R, A, alpha, ...) then cannot reach the host's code (#46).
    return QString::fromLatin1(kPrelude) + QLatin1String("void mainImage(inout vec4, in vec2);\n")
        + QString::fromLatin1(image ? kMain : kBufferMain) + sanitize(common) + QLatin1Char('\n')
        + sanitize(code);
}

QString compose(const QString& source)
{
    return composePass(QString(), source, true);
}

QStringList sourceIds()
{
    return {QStringLiteral("default"), QStringLiteral("none"), QStringLiteral("clip"),
        QStringLiteral("picture1"), QStringLiteral("picture2"), QStringLiteral("picture3"),
        QStringLiteral("bufferA"), QStringLiteral("bufferB"), QStringLiteral("bufferC"),
        QStringLiteral("bufferD")};
}

Source sourceFromId(const QString& id)
{
    const int i = sourceIds().indexOf(id);
    return i < 0 ? Source::Default : Source(i);
}

namespace {

/// Default of a channel that nothing was chosen for. The Image reads the first buffer that has
/// code on iChannel0 (the usual wiring), else the clip there; iChannel1-3 are the pictures. A buffer
/// reads itself on iChannel0 (feedback) unless the text came from an export, which names every
/// input; the other channels of a buffer are empty.
Source resolved(Source s, int pass, int channel, const bool used[5], bool fromExport)
{
    if (s != Source::Default)
        return s;
    if (pass != 4) {
        return channel == 0 && !fromExport ? Source(int(Source::BufferA) + pass) : Source::None;
    }
    if (channel == 0) {
        for (int i = 0; i < 4; ++i) {
            if (used[i] && !fromExport)
                return Source(int(Source::BufferA) + i);
        }
        return Source::Clip;
    }
    return Source(int(Source::Picture1) + channel - 1);
}

/// "Buffer A" .. "Buffer D" (or "A" .. "D") to 0 .. 3, else -1.
int bufferIndex(const QString& name)
{
    const QString n = name.trimmed();
    if (n.size() == 8 && n.startsWith(QLatin1String("Buffer "), Qt::CaseInsensitive))
    {
        const int i = int(n.at(7).toUpper().unicode()) - int(u'A');
        return i >= 0 && i < 4 ? i : -1;
    }
    return -1;
}

} // namespace

bool importExport(const QString& text, Tabs* tabs, QString* error)
{
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(text.trimmed().toUtf8(), &err);
    QJsonObject root = doc.object();
    // The export of the page is {"ver":..,"info":..,"renderpass":[..]}; the API answer wraps it
    // in "Shader", and a list of shaders in an array.
    if (doc.isArray() && !doc.array().isEmpty())
        root = doc.array().first().toObject();
    if (root.contains(QStringLiteral("Shader")))
        root = root.value(QStringLiteral("Shader")).toObject();
    const QJsonArray passes = root.value(QStringLiteral("renderpass")).toArray();
    if (err.error != QJsonParseError::NoError || passes.isEmpty()) {
        if (error)
            *error = QStringLiteral("not a Shadertoy export");
        return false;
    }
    Tabs t;
    for (int p = 0; p < 5; ++p)
        for (int ch = 0; ch < 4; ++ch)
            t.binding[p][ch] = QStringLiteral("default");
    // Output ids of the buffers, to resolve the inputs of type "buffer".
    QHash<int, int> bufferOfOutput;
    for (const QJsonValue& v : passes) {
        const QJsonObject o = v.toObject();
        const int b = bufferIndex(o.value(QStringLiteral("name")).toString());
        const QJsonArray outs = o.value(QStringLiteral("outputs")).toArray();
        if (b >= 0 && !outs.isEmpty())
            bufferOfOutput.insert(outs.first().toObject().value(QStringLiteral("id")).toInt(), b);
    }
    for (const QJsonValue& v : passes) {
        const QJsonObject o = v.toObject();
        const QString type = o.value(QStringLiteral("type")).toString();
        const QString code = o.value(QStringLiteral("code")).toString();
        int pass = -1;
        if (type == QLatin1String("common")) {
            t.common = code;
            continue;
        }
        if (type == QLatin1String("image"))
            pass = 4;
        else if (type == QLatin1String("buffer"))
            pass = bufferIndex(o.value(QStringLiteral("name")).toString());
        if (pass < 0)
            continue; // sound, cubemap: not supported
        (pass == 4 ? t.image : t.buffers[pass]) = code;
        for (const QJsonValue& iv : o.value(QStringLiteral("inputs")).toArray()) {
            const QJsonObject in = iv.toObject();
            const int ch = in.value(QStringLiteral("channel")).toInt(-1);
            if (ch < 0 || ch > 3)
                continue;
            const QString ctype = in.value(QStringLiteral("ctype")).toString();
            if (ctype == QLatin1String("buffer")) {
                const int b = bufferOfOutput.value(in.value(QStringLiteral("id")).toInt(), -1);
                if (b >= 0)
                    t.binding[pass][ch] = sourceIds().at(int(Source::BufferA) + b);
            } else if (pass != 4 || ch != 0) {
                // A texture, video, cube map or the like: Shadertoy's own pictures are not
                // available here, so it reads the picture channel; a buffer has none.
                t.binding[pass][ch] = pass == 4 ? sourceIds().at(int(Source::Picture1) + ch - 1)
                                                : QStringLiteral("none");
            }
        }
    }
    *tabs = t;
    return true;
}

Plan makePlan(const QString& image, const QString& common, const QStringList& buffers,
    const QStringList& bindings)
{
    Plan plan;
    plan.common = common;
    plan.code[4] = image;
    for (int i = 0; i < 4; ++i)
        plan.code[i] = i < buffers.size() ? buffers[i] : QString();
    for (int pass = 0; pass < 5; ++pass) {
        for (int ch = 0; ch < 4; ++ch) {
            const int at = pass * 4 + ch;
            plan.source[pass][ch] = Source::Default;
            if (at < bindings.size())
                plan.source[pass][ch] = sourceFromId(bindings[at]);
        }
    }
    if (image.trimmed().startsWith(QLatin1Char('{'))) {
        Tabs tabs;
        if (!importExport(image, &tabs, &plan.error)) {
            plan.code[4].clear();
            return plan;
        }
        plan.fromExport = true;
        plan.common = tabs.common;
        for (int i = 0; i < 4; ++i)
            plan.code[i] = tabs.buffers[i];
        plan.code[4] = tabs.image;
        for (int pass = 0; pass < 5; ++pass)
            for (int ch = 0; ch < 4; ++ch)
                plan.source[pass][ch] = sourceFromId(tabs.binding[pass][ch]);
    }
    for (int i = 0; i < 4; ++i)
        plan.used[i] = !plan.code[i].trimmed().isEmpty();
    plan.used[4] = true;
    for (int pass = 0; pass < 5; ++pass) {
        for (int ch = 0; ch < 4; ++ch)
            plan.source[pass][ch] = resolved(plan.source[pass][ch], pass, ch, plan.used, plan.fromExport);
    }
    return plan;
}

} // namespace kk::shadertoy
