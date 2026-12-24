// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/ShadertoyShader.h"

#include "core/Animation.h"
#include "core/VideoEffectKeys.h"

#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>

#include <algorithm>
#include <utility>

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
uniform int kkOpaque;
vec2 kkFragCoord;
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
#define dFdy(v) (-dFdy(v))
#define iGlobalTime iTime
#define iGlobalDelta iTimeDelta
#define iGlobalFrame iFrame
const vec2 iChannelOffset[4] = vec2[4](vec2(0.0), vec2(0.0), vec2(0.0), vec2(0.0));
)";

// main() follows the shader's text (whatever mainImage's signature is, it is declared by then),
// after its macros have been removed, so a shader's #define of a short name cannot reach it (#46).
const char kBufferMain[] = R"(
void main()
{
    // Zero to start with, as in the browser.
    vec4 shaderColor = vec4(0.0);
    kkFragCoord = vec2(vUv.x, 1.0 - vUv.y) * iResolution.xy;
    mainImage(shaderColor, kkFragCoord);
    fragColor = shaderColor;
}
)";

const char kMain[] = R"(
void main()
{
    // Opaque to start with: most shaders only write the colour and never the alpha.
    vec4 shaderColor = vec4(0.0, 0.0, 0.0, 1.0);
    kkFragCoord = vec2(vUv.x, 1.0 - vUv.y) * iResolution.xy;
    mainImage(shaderColor, kkFragCoord);
    // Opaque as on shadertoy.com (the alpha of most shaders there is left over data), or the
    // shader's own (as in Natron's Shadertoy plugin, openfx-misc) for a shader working on the
    // clip: the result is premultiplied, so a colour above its alpha is brought down to it.
    float alpha = kkOpaque != 0 ? 1.0 : clamp(shaderColor.a, 0.0, 1.0);
    fragColor = vec4(min(clamp(shaderColor.rgb, 0.0, 1.0), vec3(alpha)), alpha);
}
)";

/// "#undef" for every macro @p text defines.
QString undefines(const QString& text)
{
    static const QRegularExpression kDefine(
        QStringLiteral("^[ \\t]*#[ \\t]*define[ \\t]+([A-Za-z_]\\w*)"), QRegularExpression::MultilineOption);
    QStringList names;
    for (auto it = kDefine.globalMatch(text); it.hasNext();) {
        const QString name = it.next().captured(1);
        if (!name.startsWith(QLatin1String("gl_")) && !name.startsWith(QLatin1String("__")) && !names.contains(name))
            names << name;
    }
    QString out;
    for (const QString& name : std::as_const(names))
        out += QLatin1String("#undef ") + name + QLatin1Char('\n');
    return out;
}

} // namespace

void pointerDown(ParamSet& params, int64_t frame, double x, double y)
{
    pointerMove(params, frame, x, y);
    params.setBase(fxkeys::ShadertoyClickX, std::clamp(x, 0.0, 100.0));
    params.setBase(fxkeys::ShadertoyClickY, std::clamp(y, 0.0, 100.0));
    params.setBase(fxkeys::ShadertoyClickFrame, double(frame));
    params.setStatic(fxkeys::ShadertoyMouseDown, true);
}

void pointerMove(ParamSet& params, int64_t frame, double x, double y)
{
    // A parameter with keyframes gets a key here, like an edit in the Inspector.
    const double cx = std::clamp(x, 0.0, 100.0);
    const double cy = std::clamp(y, 0.0, 100.0);
    params.animated(fxkeys::ShadertoyMouseX, 50.0).setValue(frame, cx);
    params.animated(fxkeys::ShadertoyMouseY, 50.0).setValue(frame, cy);
}

void pointerUp(ParamSet& params)
{
    params.setStatic(fxkeys::ShadertoyMouseDown, false);
}

std::array<float, 4> mouseUniform(
    const ParamSet& params, int64_t frame, double width, double height)
{
    const double x = params.value(fxkeys::ShadertoyMouseX, frame, 50.0);
    const double y = params.value(fxkeys::ShadertoyMouseY, frame, 50.0);
    const bool down = params.staticValue(fxkeys::ShadertoyMouseDown, false).toBool();
    const double clickX = params.value(fxkeys::ShadertoyClickX, frame, -1.0);
    const bool clicked = clickX >= 0.0;
    // The pointer as it comes (centre, not pressed) is Shadertoy's "never clicked".
    if (!down && !clicked && x == 50.0 && y == 50.0)
        return {0.f, 0.f, 0.f, 0.f};
    const float mx = float(x / 100.0 * width);
    const float my = float(y / 100.0 * height);
    if (!clicked) // set by hand in the Inspector: pressed where the pointer is
        return {mx, my, down ? mx : -mx, down ? my : -my};
    // Never exactly 0: the sign is what says "down".
    const float zx = std::max(0.5f, float(clickX / 100.0 * width));
    const float zy = std::max(
        0.5f, float(params.value(fxkeys::ShadertoyClickY, frame, 50.0) / 100.0 * height));
    const bool first
        = down && double(frame) == params.value(fxkeys::ShadertoyClickFrame, frame, -1.0);
    return {mx, my, down ? zx : -zx, first ? zy : -zy};
}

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

QString zeroInitialise(const QString& source, const QString& macros)
{
    // Browsers (WebGL) start every variable at zero and shaders on the site rely on it; a desktop
    // driver leaves whatever was there. Adds "= T(0)" to declarations without a value.
    QStringList types {QStringLiteral("float"), QStringLiteral("int"), QStringLiteral("uint"), QStringLiteral("bool")};
    for (const char* prefix : {"vec", "ivec", "uvec", "bvec", "mat"}) {
        for (int n = 2; n <= 4; ++n)
            types << QLatin1String(prefix) + QString::number(n);
    }
    for (int n = 2; n <= 4; ++n) {
        for (int m = 2; m <= 4; ++m)
            types << QStringLiteral("mat%1x%2").arg(n).arg(m);
    }
    // Short names for types ("#define V vec3").
    static const QRegularExpression kAlias(
        QStringLiteral("^[ \\t]*#[ \\t]*define[ \\t]+([A-Za-z_]\\w*)[ \\t]+([A-Za-z_]\\w*)[ \\t]*(?://.*)?$"),
        QRegularExpression::MultilineOption);
    for (auto it = kAlias.globalMatch(macros); it.hasNext();) {
        const auto m = it.next();
        if (types.contains(m.captured(2)))
            types << m.captured(1);
    }

    // Comments and preprocessor lines are not tokens.
    static const QRegularExpression kToken(QStringLiteral(
        "//[^\\n]*|/\\*.*?\\*/|(?m:^[ \\t]*#(?:[^\\n]*\\\\\\n)*[^\\n]*)|[A-Za-z_]\\w*|[0-9.]+\\w*|==|<=|>=|!=|\\S"),
        QRegularExpression::DotMatchesEverythingOption);
    struct Token
    {
        QString text;
        qsizetype end;
    };
    QList<Token> tokens;
    for (auto it = kToken.globalMatch(source); it.hasNext();) {
        const auto m = it.next();
        const QString t = m.captured();
        if (t.startsWith(QLatin1String("//")) || t.startsWith(QLatin1String("/*")) || t.trimmed().startsWith(QLatin1Char('#')))
            continue;
        tokens.append({t, m.capturedEnd()});
    }
    const auto at = [&](qsizetype i) { return i < tokens.size() ? tokens[i].text : QString(); };
    const auto opens = [](const QString& t) { return t == QLatin1String("(") || t == QLatin1String("[") || t == QLatin1String("{"); };
    const auto closes = [](const QString& t) { return t == QLatin1String(")") || t == QLatin1String("]") || t == QLatin1String("}"); };

    QList<std::pair<qsizetype, QString>> inserts;
    QList<bool> structBraces; // one entry per open brace: is it a struct's body?
    bool start = true; // at the start of a statement
    for (qsizetype i = 0; i < tokens.size(); ++i) {
        const QString t = tokens[i].text;
        if (t == QLatin1String("{")) {
            structBraces.append(at(i - 1) == QLatin1String("struct") || at(i - 2) == QLatin1String("struct"));
            start = true;
            continue;
        }
        if (t == QLatin1String("}")) {
            if (!structBraces.isEmpty())
                structBraces.removeLast();
            start = true;
            continue;
        }
        if (t == QLatin1String(";") || (t == QLatin1String("(") && at(i - 1) == QLatin1String("for"))) {
            start = true;
            continue;
        }
        if (start && (t == QLatin1String("highp") || t == QLatin1String("mediump") || t == QLatin1String("lowp")))
            continue;
        const bool declaration = start && types.contains(t) && !structBraces.contains(true);
        start = false;
        if (!declaration)
            continue;
        qsizetype j = i + 1;
        while (j < tokens.size()) {
            const QString name = tokens[j].text;
            if (!(name.at(0).isLetter() || name.at(0) == QLatin1Char('_')) || at(j + 1) == QLatin1String("("))
                break;
            const QString next = at(j + 1);
            if (next == QLatin1String(",") || next == QLatin1String(";"))
                inserts.append({tokens[j].end, QLatin1Char('=') + t + QLatin1String("(0)")});
            // On to the next name of the list, past an array size or an initialiser.
            int depth = 0;
            for (++j; j < tokens.size(); ++j) {
                const QString u = tokens[j].text;
                if (depth == 0 && (u == QLatin1String(",") || u == QLatin1String(";")))
                    break;
                depth += opens(u) ? 1 : closes(u) ? -1 : 0;
            }
            if (at(j) != QLatin1String(","))
                break;
            ++j;
        }
        i = j - 1; // the ";" is seen again
    }
    QString out = source;
    for (qsizetype i = inserts.size(); i-- > 0;)
        out.insert(inserts[i].first, inserts[i].second);
    return out;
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
    // `out` leaves the colour undefined on entry; `inout` hands over the start value of main()
    // (a shader that writes only the colour keeps alpha 1, as on shadertoy.com). The type may be
    // the shader's own short name for vec4.
    static const QRegularExpression kOut(QStringLiteral("\\bmainImage\\s*\\(\\s*out\\b"));
    out.replace(kOut, QStringLiteral("mainImage(inout"));
    // The target's rows run downwards: gl_FragCoord is Shadertoy's, from the bottom.
    static const QRegularExpression kFragCoord(QStringLiteral("\\bgl_FragCoord\\b"));
    out.replace(kFragCoord, QStringLiteral("vec4(kkFragCoord, 0.5, 1.0)"));
    return out;
}

QString composePass(const QString& common, const QString& code, bool image, bool zeroed)
{
    const QString both = common + QLatin1Char('\n') + code;
    const auto prepare = [&](const QString& text) {
        return zeroed ? zeroInitialise(sanitize(text), both) : sanitize(text);
    };
    return QString::fromLatin1(kPrelude) + prepare(common) + QLatin1Char('\n') + prepare(code)
        + QLatin1Char('\n') + undefines(both) + QString::fromLatin1(image ? kMain : kBufferMain);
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

/// True when the text names its short readers A to D after the channels they read
/// ("#define B(U) texture(iChannel1, ...)"): such a shader is wired Buffer A on iChannel0,
/// Buffer B on iChannel1 and so on in every pass.
bool lettersNameBuffers(const QString& text)
{
    static const QRegularExpression kReader(QStringLiteral(
        "^[ \\t]*#[ \\t]*define[ \\t]+([ABCD])\\([^)\\n]*\\)[^\\n]*\\biChannel([0-3])\\b"),
        QRegularExpression::MultilineOption);
    bool beyondFirst = false;
    for (auto it = kReader.globalMatch(text); it.hasNext();) {
        const auto m = it.next();
        if (m.captured(1).at(0).unicode() - u'A' != m.captured(2).toInt())
            return false;
        beyondFirst = beyondFirst || m.captured(2).toInt() > 0;
    }
    return beyondFirst;
}

/// True when @p text reads @p channel through a macro named after keys: there it is the keyboard
/// texture of the site, which Kinoklip does not have.
bool isKeyboard(const QString& text, int channel)
{
    const QRegularExpression re(QStringLiteral(
        "^[ \\t]*#[ \\t]*define[ \\t]+\\w*[Kk]ey\\w*[^\\n]*\\biChannel%1\\b").arg(channel),
        QRegularExpression::MultilineOption);
    return text.contains(re);
}

/// Default of a channel that nothing was chosen for. The Image reads the first buffer that has
/// code on iChannel0 (the usual wiring), else the clip there; iChannel1-3 are the pictures. A buffer
/// reads itself on iChannel0 (feedback) unless the text came from an export, which names every
/// input; the other channels of a buffer are empty.
Source resolved(Source s, int pass, int channel, const bool used[5], bool fromExport,
    bool byLetter)
{
    if (s != Source::Default)
        return s;
    if (byLetter && !fromExport && used[channel])
        return Source(int(Source::BufferA) + channel);
    if (byLetter && pass != 4)
        return Source::None;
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
    QString all = plan.common;
    for (const QString& code : plan.code)
        all += QLatin1Char('\n') + code;
    const bool byLetter = !plan.fromExport && lettersNameBuffers(all);
    for (int pass = 0; pass < 5; ++pass) {
        for (int ch = 0; ch < 4; ++ch) {
            const bool keys = plan.source[pass][ch] == Source::Default
                && isKeyboard(plan.common + QLatin1Char('\n') + plan.code[pass], ch);
            plan.source[pass][ch] = keys
                ? Source::None
                : resolved(plan.source[pass][ch], pass, ch, plan.used, plan.fromExport, byLetter);
        }
    }
    // Only the buffers the Image reads, itself or through other buffers, are run: a tab left over
    // from another shader can then neither show nor stop the new one by not compiling.
    bool wanted[5] = {false, false, false, false, true};
    for (int round = 0; round < 5; ++round) {
        for (int pass = 0; pass < 5; ++pass) {
            if (!wanted[pass])
                continue;
            for (int ch = 0; ch < 4; ++ch) {
                const int b = int(plan.source[pass][ch]) - int(Source::BufferA);
                const QString name = QStringLiteral("iChannel%1").arg(ch);
                if (b >= 0 && plan.used[b] && (plan.code[pass].contains(name) || plan.common.contains(name)))
                    wanted[b] = true;
            }
        }
    }
    for (int i = 0; i < 4; ++i)
        plan.used[i] = wanted[i];
    return plan;
}

} // namespace kk::shadertoy
