// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/ShadertoyShader.h"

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
uniform float iChannelTime[4];
uniform vec3 iChannelResolution[4];
vec4 kkTexture(sampler2D s, vec2 uv) { return texture(s, vec2(uv.x, 1.0 - uv.y)); }
vec4 kkTexture(sampler2D s, vec2 uv, float bias) { return texture(s, vec2(uv.x, 1.0 - uv.y), bias); }
vec4 kkTextureLod(sampler2D s, vec2 uv, float lod) { return textureLod(s, vec2(uv.x, 1.0 - uv.y), lod); }
vec4 kkTexelFetch(sampler2D s, ivec2 p, int lod) { return texelFetch(s, ivec2(p.x, textureSize(s, lod).y - 1 - p.y), lod); }
#define texture kkTexture
#define textureLod kkTextureLod
#define texelFetch kkTexelFetch
)";

const char kMain[] = R"(
void main()
{
    vec4 shaderColor = vec4(0.0);
    vec2 fragCoord = vec2(vUv.x, 1.0 - vUv.y) * iResolution.xy;
    mainImage(shaderColor, fragCoord);
    // Shadertoy ignores the alpha of the result; the clip keeps its own shape.
    float coverage = kkTexture(iChannel0, vec2(vUv.x, 1.0 - vUv.y)).a;
    fragColor = vec4(clamp(shaderColor.rgb, 0.0, 1.0) * coverage, coverage);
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
        "    vec3 col = texture(iChannel0, uv + wave).rgb;\n"
        "    col *= 0.75 + 0.25 * cos(iTime + uv.xyx * 4.0 + vec3(0.0, 2.0, 4.0));\n"
        "    fragColor = vec4(col, 1.0);\n"
        "}\n");
}

QString compose(const QString& source)
{
    return QString::fromLatin1(kPrelude) + source + QString::fromLatin1(kMain);
}

} // namespace kk::shadertoy
