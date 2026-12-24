// SPDX-License-Identifier: GPL-3.0-or-later
// GlScene3D implementation (spec 371). Every step mirrors render/CompScene3D.cpp; change both.
#include "render/GlScene3D.h"

#include "app/GraphicsCheck.h"
#include "core/MemoryBudget.h"
#include "render/GlApi.h"
#include "render/RenderLog.h"

#include <QHash>
#include <QList>
#include <QOpenGLContext>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <numbers>
#include <vector>

namespace kk::render {

namespace s3 = scene3d;

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr int kMaxLights = 8; ///< lights other than ambient ones
constexpr int kMaxMaps = 24; ///< shadow maps (a point light takes six)
constexpr qint64 kMaxShadowBytes = 256LL << 20;
constexpr qint64 kMaxMixedTriangles = 20000; ///< each costs two draw calls
constexpr int kMaxFlatCheck = 4096; ///< meshes above this many vertices are no flat cards
constexpr int kIdleFrames = 120;

std::atomic<int64_t> g_drawn {0};

const char* const kSceneVertex = R"(
layout(location = 0) in vec3 aPos;
layout(location = 1) in vec3 aNormal;
layout(location = 2) in vec2 aTex;
uniform mat4 uMvp;
uniform mat4 uModel;
uniform mat3 uNormalMatrix;
out vec2 vUv;
out vec2 vQuad;
out vec3 vWorld;
out vec3 vNormal;
void main()
{
    vec4 p = uMvp * vec4(aPos, 1.0);
    gl_Position = vec4(p.x, -p.y, p.z, p.w); // row 0 = the top of the picture
    vWorld = (uModel * vec4(aPos, 1.0)).xyz;
    vec3 n = uNormalMatrix * aNormal;
    float len = length(n);
    vNormal = len > 0.0 ? n / len : vec3(0.0);
    vUv = aTex;
    vQuad = vec2(0.5);
}
)";

// shade() of CompScene3D.cpp with shadowAt(), lightReaches(), lightFactor() and shadeStandard().
const char* const kSceneFragment = R"(
precision highp sampler2D;
precision highp sampler2DArray;
in vec3 vWorld;
in vec3 vNormal;
uniform sampler2D uTex;
uniform sampler2D uRoughMap;
uniform sampler2D uNormalMap;
uniform sampler2D uEmissiveMap;
uniform sampler2DArray uShadowMaps;
uniform int uHas;     // 1 picture, 2 roughness / metalness, 4 normal, 8 emissive
uniform int uRepeat;
uniform int uPass;    // 0 every sample, 1 the opaque ones, 2 the see-through ones
uniform int uPbr;
uniform int uLit;
uniform int uBlinn;
uniform vec3 uColor;
uniform float uOpacity;
uniform float uSpecular;
uniform float uShininess;
uniform float uMetallic;
uniform float uRoughness;
uniform vec3 uEmission;
uniform vec3 uEye;
uniform vec3 uAmbient;
uniform int uLights;
uniform ivec4 uLightInfo[8];     // type, first shadow map, maps (0 = none)
uniform vec3 uLightColor[8];     // colour x intensity
uniform vec3 uLightPos[8];
uniform vec3 uLightDir[8];
uniform vec2 uLightCos[8];       // outer, inner
uniform float uShadowRadius[8];
uniform mat4 uMapViewProj[24];
uniform vec4 uMapInfo[24];       // size, ortho, near, far
uniform float uMapTexel[24];

vec4 pic(sampler2D t, vec2 uv)
{
    if (uRepeat == 1)
        uv = fract(uv);
    return clamp(texture(t, vec2(uv.x, 1.0 - uv.y)), 0.0, 1.0);
}

float shadowDepth(int layer, int x, int y, int last)
{
    return texelFetch(uShadowMaps, ivec3(clamp(x, 0, last), clamp(y, 0, last), layer), 0).r;
}

float shadowTap(int layer, vec2 at, float d, int last)
{
    vec2 base = floor(at);
    vec2 f = at - base;
    int x = int(base.x), y = int(base.y);
    float a = d <= shadowDepth(layer, x, y, last) ? 1.0 : 0.0;
    float b = d <= shadowDepth(layer, x + 1, y, last) ? 1.0 : 0.0;
    float c = d <= shadowDepth(layer, x, y + 1, last) ? 1.0 : 0.0;
    float e = d <= shadowDepth(layer, x + 1, y + 1, last) ? 1.0 : 0.0;
    return mix(mix(a, b, f.x), mix(c, e, f.x), f.y);
}

float shadowAt(int light, vec3 P, vec3 N, float facing)
{
    int layer = uLightInfo[light].y;
    if (uLightInfo[light].z == 6) {
        vec3 d = P - uLightPos[light];
        vec3 a = abs(d);
        layer += a.x >= a.y && a.x >= a.z ? (d.x > 0.0 ? 0 : 1)
            : a.y >= a.z ? (d.y > 0.0 ? 2 : 3) : (d.z > 0.0 ? 4 : 5);
    }
    vec4 info = uMapInfo[layer];
    float size = info.x, nearZ = info.z, farZ = info.w;
    bool ortho = info.y > 0.5;
    float radius = uShadowRadius[light];
    vec4 at = uMapViewProj[layer] * vec4(P, 1.0);
    float texel = ortho ? uMapTexel[layer] : uMapTexel[layer] * max(at.w, nearZ);
    float off = texel * (1.5 + 2.0 * (1.0 - min(1.0, facing))) + texel * radius * 0.25;
    vec4 c = uMapViewProj[layer] * vec4(P + N * off, 1.0);
    if (!ortho && c.w <= nearZ)
        return 1.0;
    float iw = 1.0 / c.w;
    float x = (c.x * iw * 0.5 + 0.5) * size - 0.5;
    float y = (0.5 - c.y * iw * 0.5) * size - 0.5;
    if (x < -0.5 || y < -0.5 || x > size - 0.5 || y > size - 0.5)
        return 1.0;
    float d = (ortho ? (c.z * 0.5 + 0.5) * (farZ - nearZ) + nearZ : c.w) - texel * 0.5;
    int last = int(size) - 1;
    float r = radius;
    if (r < 1.0)
        return shadowTap(layer, vec2(x, y), d, last);
    float corners = shadowTap(layer, vec2(x - r, y - r), d, last)
        + shadowTap(layer, vec2(x + r, y - r), d, last)
        + shadowTap(layer, vec2(x - r, y + r), d, last)
        + shadowTap(layer, vec2(x + r, y + r), d, last);
    if (corners <= 0.001 || corners >= 3.999)
        return corners / 4.0;
    float sum = 0.0;
    for (int j = 0; j < 4; ++j)
        for (int i = 0; i < 4; ++i)
            sum += shadowTap(layer,
                vec2(x + (float(i) / 1.5 - 1.0) * r, y + (float(j) / 1.5 - 1.0) * r), d, last);
    return sum / 16.0;
}

bool lightReaches(int i, vec3 P, vec3 N, out vec3 L, out float nl, out float atten)
{
    int type = uLightInfo[i].x;
    atten = 1.0;
    nl = 0.0;
    if (type == 1) {
        L = -uLightDir[i];
    } else {
        L = uLightPos[i] - P;
        if (dot(L, L) < 1e-12)
            return false;
        L = normalize(L);
        if (type == 3) {
            float cosA = dot(-L, uLightDir[i]);
            float t = clamp((cosA - uLightCos[i].x) / max(uLightCos[i].y - uLightCos[i].x, 1e-6),
                0.0, 1.0);
            atten = t * t * (3.0 - 2.0 * t);
        }
    }
    nl = dot(N, L);
    if (nl <= 0.0 || atten <= 0.0)
        return false;
    if (uLightInfo[i].z > 0)
        atten *= shadowAt(i, P, N, nl);
    return atten > 0.0;
}

vec3 shadeStandard(vec3 base, float metallic, float roughness, vec3 glow, vec3 P, vec3 N)
{
    vec3 V = normalize(uEye - P);
    if (dot(N, V) < 0.0)
        N = -N;
    vec3 albedo = pow(max(base, vec3(0.0)), vec3(2.2));
    vec3 f0 = vec3(0.04) * (1.0 - metallic) + albedo * metallic;
    float nv = max(1e-4, dot(N, V));
    float a2 = roughness * roughness * roughness * roughness;
    float k = (roughness + 1.0) * (roughness + 1.0) / 8.0;
    vec3 sum = glow + uAmbient * (albedo * (1.0 - metallic) + f0);
    for (int i = 0; i < uLights; ++i) {
        vec3 L;
        float nl, atten;
        if (!lightReaches(i, P, N, L, nl, atten))
            continue;
        vec3 H = normalize(L + V);
        float nh = max(0.0, dot(N, H));
        float vh = max(0.0, dot(V, H));
        float denom = nh * nh * (a2 - 1.0) + 1.0;
        float D = a2 / max(1e-7, denom * denom);
        float G = (nl / (nl * (1.0 - k) + k)) * (nv / (nv * (1.0 - k) + k));
        float fresnel = pow(max(0.0, 1.0 - vh), 5.0);
        vec3 F = f0 + (vec3(1.0) - f0) * fresnel;
        vec3 diffuse = (vec3(1.0) - F) * albedo * (1.0 - metallic);
        vec3 specular = F * (D * G / (4.0 * nl * nv));
        sum += uLightColor[i] * (diffuse + specular) * (nl * atten);
    }
    return pow(clamp(sum, 0.0, 1.0), vec3(1.0 / 2.2));
}

void main()
{
    vec3 dPx = dFdx(vWorld), dPy = dFdy(vWorld);
    vec2 dUx = dFdx(vUv), dUy = dFdy(vUv);
    vec4 tex = (uHas & 1) != 0 ? pic(uTex, vUv) : vec4(1.0);
    float alpha = tex.a * uOpacity;
    if (alpha <= 0.0 || (uPass == 1 && alpha < 0.999) || (uPass == 2 && alpha >= 0.999))
        discard;
    vec3 rgb = tex.rgb * uColor * uOpacity;
    vec3 glow = uEmission;
    if ((uHas & 8) != 0)
        glow *= pic(uEmissiveMap, vUv).rgb;
    vec3 N = vec3(0.0);
    if (uLit == 1) {
        N = normalize(vNormal);
        if ((uHas & 4) != 0) {
            vec3 n = pic(uNormalMap, vUv).rgb;
            float det = dUx.x * dUy.y - dUy.x * dUx.y;
            vec3 tangent = vec3(0.0), bitangent = vec3(0.0);
            if (abs(det) > 1e-20) {
                tangent = (dPx * dUy.y - dPy * dUx.y) / det;
                bitangent = (dPy * dUx.x - dPx * dUy.x) / det;
            }
            vec3 T = tangent - N * dot(N, tangent);
            float len = length(T);
            T = len > 0.0 ? T / len : vec3(0.0);
            vec3 B = cross(N, T);
            if (dot(B, bitangent) < 0.0)
                B = -B;
            vec3 bent = T * (n.x * 2.0 - 1.0) + B * (n.y * 2.0 - 1.0) + N * (n.z * 2.0 - 1.0);
            if (dot(bent, bent) > 1e-6)
                N = normalize(bent);
        }
    }
    vec3 P = vWorld;
    if (uPbr == 1) {
        float metallic = uMetallic, roughness = uRoughness;
        if ((uHas & 2) != 0) {
            vec4 m = pic(uRoughMap, vUv);
            roughness = clamp(roughness * m.g, 0.04, 1.0);
            metallic *= m.b;
        }
        vec3 base = (tex.a > 0.0 ? tex.rgb / tex.a : vec3(0.0)) * uColor;
        vec3 lit = uLit == 1 ? shadeStandard(base, metallic, roughness, glow, P, N) : base + glow;
        fragColor = vec4(min(vec3(1.0), lit) * alpha, alpha);
        return;
    }
    if (uLit == 1) {
        vec3 V = normalize(uEye - P);
        if (dot(N, V) < 0.0)
            N = -N;
        vec3 diffuse = uAmbient, specular = vec3(0.0);
        for (int i = 0; i < uLights; ++i) {
            vec3 L;
            float nl, atten;
            if (!lightReaches(i, P, N, L, nl, atten))
                continue;
            diffuse += uLightColor[i] * (nl * atten);
            if (uBlinn == 1 && uSpecular > 0.0) {
                vec3 H = normalize(L + V);
                float nh = max(0.0, dot(N, H));
                specular += uLightColor[i] * (pow(nh, uShininess) * uSpecular * atten);
            }
        }
        rgb = rgb * diffuse + specular * alpha;
    }
    rgb += glow * alpha;
    fragColor = vec4(rgb, alpha);
}
)";

const char* const kDepthVertex = R"(
layout(location = 0) in vec3 aPos;
layout(location = 2) in vec2 aTex;
uniform mat4 uMvp;
out vec2 vUv;
out vec2 vQuad;
void main()
{
    vec4 p = uMvp * vec4(aPos, 1.0);
    gl_Position = vec4(p.x, -p.y, p.z, p.w);
    vUv = aTex;
    vQuad = vec2(0.5);
}
)";

const char* const kDepthFragment = R"(
precision highp sampler2D;
uniform sampler2D uTex;
uniform int uCut;
uniform int uRepeat;
uniform int uOrtho;
uniform vec2 uRange; // near, far
void main()
{
    if (uCut == 1) {
        vec2 uv = uRepeat == 1 ? fract(vUv) : vUv;
        if (texture(uTex, vec2(uv.x, 1.0 - uv.y)).a < 0.5)
            discard; // a hole in the picture lets the light through
    }
    float d = uOrtho == 1 ? gl_FragCoord.z * (uRange.y - uRange.x) + uRange.x : 1.0 / gl_FragCoord.w;
    fragColor = vec4(d, 0.0, 0.0, 1.0);
}
)";

// The box filter over the samples of a pixel, quantised like the rasterizer's 8-bit picture.
const char* const kResolveFragment = R"(
precision highp sampler2D;
uniform sampler2D uTex;
uniform int uSamples;
void main()
{
    ivec2 base = ivec2(gl_FragCoord.xy) * uSamples;
    vec4 acc = vec4(0.0);
    for (int y = 0; y < uSamples; ++y)
        for (int x = 0; x < uSamples; ++x)
            acc += texelFetch(uTex, base + ivec2(x, y), 0);
    acc /= float(uSamples * uSamples);
    acc = floor(clamp(acc, 0.0, 1.0) * 255.0 + 0.5) / 255.0;
    fragColor = vec4(min(acc.rgb, vec3(acc.a)), acc.a);
}
)";

// distorted() of CompScene3D.cpp.
const char* const kLensFragment = R"(
precision highp sampler2D;
uniform sampler2D uTex;
uniform vec2 uSize;
uniform float uFocal;
uniform float uK1;
void main()
{
    ivec2 big = textureSize(uTex, 0);
    vec2 uv = (gl_FragCoord.xy - uSize / 2.0) / uFocal;
    float rd = length(uv);
    float r = rd;
    for (int i = 0; i < 10; ++i)
        r = rd / max(0.4, 1.0 + uK1 * r * r);
    float s = rd > 1e-9 ? r / rd : 1.0;
    vec2 at = uv * s * uFocal + vec2(big) / 2.0 - 0.5;
    if (at.x < 0.0 || at.y < 0.0 || at.x > float(big.x - 1) || at.y > float(big.y - 1)) {
        fragColor = vec4(0.0);
        return;
    }
    ivec2 p = min(ivec2(at), big - 2);
    vec2 f = floor((at - vec2(p)) * 256.0) / 256.0;
    vec4 top = mix(texelFetch(uTex, p, 0), texelFetch(uTex, p + ivec2(1, 0), 0), f.x);
    vec4 bottom = mix(texelFetch(uTex, p + ivec2(0, 1), 0), texelFetch(uTex, p + ivec2(1, 1), 0), f.x);
    fragColor = floor(mix(top, bottom, f.y) * 255.0 + 0.001) / 255.0;
}
)";

/// The buffers of one mesh, kept while its arrays are drawn.
struct MeshBuffers
{
    QVector<QVector3D> positions, normals; ///< share the arrays the key names, so they stay
    QVector<QVector2D> uvs;
    QVector<quint32> indices;
    GLuint vao = 0, vbo = 0, ibo = 0;
    qint64 bytes = 0;
    int64_t used = 0;
    bool flat = false; ///< every vertex in one plane
    QVector3D centre, normal, lo, hi; ///< of a flat mesh, in its own space
};

struct Picture
{
    GLuint texture = 0;
    bool opaque = false; ///< no sample of it is see-through
    qint64 bytes = 0;
    int64_t used = 0;
};

/// One object of a drawing.
struct Item
{
    const s3::Mesh* mesh = nullptr;
    MeshBuffers* buffers = nullptr;
    GLuint tex = 0, rough = 0, normal = 0, emissive = 0;
    bool skipped = false; ///< its node picture is missing: not drawn (it still casts)
    enum Kind { Opaque, SeeThrough, Mixed } kind = Opaque;
};

struct Map
{
    QMatrix4x4 viewProj;
    float size = 0, ortho = 0, nearZ = 0.01f, farZ = 100, texel = 0;
};

struct LightData
{
    int type = 0, firstMap = 0, maps = 0;
    QVector3D color, position, direction;
    float cosOuter = 0, cosInner = 0, radius = 0;
};

struct Drawn
{
    QByteArray key;
    s3::Scene scene; ///< keeps the arrays the key's addresses name alive
    PooledTarget target;
};

bool wanted(const QByteArray& renderer)
{
    const QByteArray env = qgetenv("KK_GPU3D");
    if (env == "0")
        return false;
#ifdef Q_OS_MACOS
    // Not compared on a real Mac yet; Apple's software renderer draws parts of these pictures
    // differently. The rasterizer is right everywhere.
    if (env != "1")
        return false;
#endif
    // Software OpenGL is slower than the rasterizer: only on request (tests).
    return env == "1" || !graphicscheck::isSoftwareRenderer(QString::fromLatin1(renderer));
}

} // namespace

struct GlScene3D::Impl
{
    bool tried = false, ready = false;
    GlProgram scene, depth, resolve, lens;
    QHash<QByteArray, GLint> sceneUniforms, depthUniforms;
    QByteArray renderer;
    GLint maxTexture = 0, maxRenderbuffer = 0, maxLayers = 0;

    GLuint fbo = 0, depthBuffer = 0;
    QSize depthSize;
    GLuint sortedIndices = 0;

    std::list<MeshBuffers> meshes;
    QHash<QByteArray, std::list<MeshBuffers>::iterator> meshByKey;
    QHash<qint64, Picture> pictures; ///< by QImage::cacheKey()

    GLuint shadowFbo = 0, shadowTexture = 0, shadowDepth = 0;
    int shadowSize = 0, shadowLayers = 0;
    QByteArray shadowKey;
    s3::Scene shadowScene;
    std::vector<Map> maps;

    std::list<Drawn> drawn; ///< newest first
    int64_t frame = 0, shadowUsed = 0, drawnUsed = 0;

    GLint u(GlFunctions* gl, const GlProgram& p, QHash<QByteArray, GLint>& cache, const char* name)
    {
        const auto it = cache.constFind(name);
        if (it != cache.constEnd())
            return *it;
        const GLint at = gl->glGetUniformLocation(p.id, name);
        cache.insert(name, at);
        return at;
    }

    bool initialize(GlFunctions* gl)
    {
        if (tried)
            return ready;
        tried = true;
        gl->glGetIntegerv(GL_MAX_TEXTURE_SIZE, &maxTexture);
        gl->glGetIntegerv(GL_MAX_RENDERBUFFER_SIZE, &maxRenderbuffer);
        gl->glGetIntegerv(GL_MAX_ARRAY_TEXTURE_LAYERS, &maxLayers);
        QString log;
        if (!scene.build(gl, "scene3d", kSceneFragment, &log, kSceneVertex)
            || !depth.build(gl, "scene3d_depth", kDepthFragment, &log, kDepthVertex)
            || !resolve.build(gl, "scene3d_resolve", kResolveFragment, &log)
            || !lens.build(gl, "scene3d_lens", kLensFragment, &log)) {
            qCWarning(lcRender).noquote() << "3D is drawn by the processor:" << log;
            return false;
        }
        gl->glUseProgram(scene.id);
        const char* const samplers[] = {"uTex", "uRoughMap", "uNormalMap", "uEmissiveMap", "uShadowMaps"};
        for (int i = 0; i < 5; ++i)
            gl->glUniform1i(gl->glGetUniformLocation(scene.id, samplers[i]), i);
        for (GlProgram* p : {&depth, &resolve, &lens}) {
            gl->glUseProgram(p->id);
            gl->glUniform1i(gl->glGetUniformLocation(p->id, "uTex"), 0);
        }
        gl->glGenFramebuffers(1, &fbo);
        gl->glGenBuffers(1, &sortedIndices);
        ready = true;
        return true;
    }

    /// Not switched off, and no software OpenGL.
    bool allowed(GlFunctions* gl)
    {
        if (renderer.isNull()) {
            const auto* name = reinterpret_cast<const char*>(gl->glGetString(GL_RENDERER));
            renderer = QByteArray(name ? name : "");
        }
        return wanted(renderer);
    }

    MeshBuffers* buffersOf(GlFunctions* gl, const s3::Mesh& m)
    {
        QByteArray key;
        const void* arrays[] = {m.positions.constData(), m.normals.constData(), m.uvs.constData(),
            m.indices.constData()};
        const qsizetype sizes[] = {m.positions.size(), m.normals.size(), m.uvs.size(), m.indices.size()};
        key.append(reinterpret_cast<const char*>(arrays), sizeof arrays);
        key.append(reinterpret_cast<const char*>(sizes), sizeof sizes);
        const auto found = meshByKey.constFind(key);
        if (found != meshByKey.constEnd()) {
            (*found)->used = frame;
            return &**found;
        }
        const qsizetype n = m.positions.size();
        if (!n || m.normals.size() < n || m.uvs.size() < n)
            return nullptr;
        meshes.emplace_front();
        MeshBuffers& b = meshes.front();
        b.positions = m.positions;
        b.normals = m.normals;
        b.uvs = m.uvs;
        b.indices = m.indices;
        b.used = frame;
        std::vector<float> data;
        data.reserve(size_t(n) * 8);
        for (qsizetype i = 0; i < n; ++i) {
            const QVector3D& p = m.positions[i];
            const QVector3D& nn = m.normals[i];
            data.insert(data.end(),
                {p.x(), p.y(), p.z(), nn.x(), nn.y(), nn.z(), m.uvs[i].x(), m.uvs[i].y()});
        }
        gl->glGenVertexArrays(1, &b.vao);
        gl->glBindVertexArray(b.vao);
        gl->glGenBuffers(1, &b.vbo);
        gl->glBindBuffer(GL_ARRAY_BUFFER, b.vbo);
        gl->glBufferData(GL_ARRAY_BUFFER, GLsizeiptr(data.size() * sizeof(float)), data.data(),
            GL_STATIC_DRAW);
        const int sizesOf[] = {3, 3, 2};
        int offset = 0;
        for (int a = 0; a < 3; ++a) {
            gl->glEnableVertexAttribArray(GLuint(a));
            gl->glVertexAttribPointer(GLuint(a), sizesOf[a], GL_FLOAT, GL_FALSE, 8 * sizeof(float),
                reinterpret_cast<const void*>(size_t(offset) * sizeof(float)));
            offset += sizesOf[a];
        }
        gl->glGenBuffers(1, &b.ibo);
        gl->glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, b.ibo);
        gl->glBufferData(GL_ELEMENT_ARRAY_BUFFER, GLsizeiptr(m.indices.size() * 4),
            m.indices.constData(), GL_STATIC_DRAW);
        b.bytes = qint64(data.size() * 4) + m.indices.size() * 4;
        findFlat(b);
        meshByKey.insert(key, meshes.begin());
        return &b;
    }

    static void findFlat(MeshBuffers& b)
    {
        const qsizetype n = b.positions.size();
        if (n < 3 || n > kMaxFlatCheck)
            return;
        QVector3D normal;
        for (qsizetype i = 0; i + 2 < b.indices.size() && normal.isNull(); i += 3) {
            const QVector3D a = b.positions[b.indices[i]];
            normal = QVector3D::crossProduct(
                b.positions[b.indices[i + 1]] - a, b.positions[b.indices[i + 2]] - a)
                         .normalized();
        }
        if (normal.isNull())
            return;
        const QVector3D at = b.positions[b.indices[0]];
        b.lo = b.hi = at;
        for (const QVector3D& p : std::as_const(b.positions)) {
            if (std::abs(QVector3D::dotProduct(normal, p - at)) > 1e-5f)
                return;
            for (int i = 0; i < 3; ++i) {
                b.lo[i] = std::min(b.lo[i], p[i]);
                b.hi[i] = std::max(b.hi[i], p[i]);
            }
        }
        b.flat = true;
        b.normal = normal;
        b.centre = at;
    }

    /// Two flat objects in the same place: which one shows is decided by the last bit of the
    /// depth, which only the rasterizer decides the way it always has.
    static bool coplanar(const std::vector<Item>& items)
    {
        struct Card
        {
            QVector3D normal, point, lo, hi;
        };
        std::vector<Card> cards;
        for (const Item& it : items) {
            if (it.skipped || !it.buffers->flat)
                continue;
            const QMatrix4x4& model = it.mesh->model;
            const MeshBuffers& b = *it.buffers;
            Card c;
            c.point = model.map(b.centre);
            c.normal = model.inverted().transposed().mapVector(b.normal).normalized();
            for (int k = 0; k < 8; ++k) {
                const QVector3D p = model.map(QVector3D(k & 1 ? b.hi.x() : b.lo.x(),
                    k & 2 ? b.hi.y() : b.lo.y(), k & 4 ? b.hi.z() : b.lo.z()));
                if (!k)
                    c.lo = c.hi = p;
                for (int i = 0; i < 3; ++i) {
                    c.lo[i] = std::min(c.lo[i], p[i]);
                    c.hi[i] = std::max(c.hi[i], p[i]);
                }
            }
            for (const Card& o : cards) {
                if (std::abs(QVector3D::dotProduct(o.normal, c.normal)) < 0.9999f
                    || std::abs(QVector3D::dotProduct(o.normal, c.point - o.point)) > 1e-4f)
                    continue;
                bool apart = false;
                for (int i = 0; i < 3; ++i)
                    apart = apart || c.lo[i] > o.hi[i] + 1e-5f || o.lo[i] > c.hi[i] + 1e-5f;
                if (!apart)
                    return true;
            }
            cards.push_back(c);
        }
        return false;
    }

    /// The texture of a picture of the scene's own; 0 when it is too large.
    const Picture* pictureOf(GlFunctions* gl, const QImage& image)
    {
        auto it = pictures.find(image.cacheKey());
        if (it == pictures.end()) {
            if (image.width() > maxTexture || image.height() > maxTexture)
                return nullptr;
            const QImage img = image.format() == QImage::Format_ARGB32_Premultiplied
                ? image
                : image.convertToFormat(QImage::Format_ARGB32_Premultiplied);
            Picture p;
            p.opaque = true;
            for (int y = 0; y < img.height() && p.opaque; ++y) {
                const auto* line = reinterpret_cast<const QRgb*>(img.constScanLine(y));
                for (int x = 0; x < img.width() && p.opaque; ++x)
                    p.opaque = qAlpha(line[x]) == 255;
            }
            gl->glGenTextures(1, &p.texture);
            gl->glActiveTexture(GL_TEXTURE0);
            gl->glBindTexture(GL_TEXTURE_2D, p.texture);
            gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            gl->glPixelStorei(GL_UNPACK_ROW_LENGTH, GLint(img.bytesPerLine() / 4));
            gl->glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, img.width(), img.height(), 0,
                bgraUploadFormat(gl), GL_UNSIGNED_BYTE, img.constBits());
            gl->glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
            p.bytes = qint64(img.width()) * img.height() * 4;
            it = pictures.insert(image.cacheKey(), p);
        }
        it->used = frame;
        return &*it;
    }

    void deleteMesh(GlFunctions* gl, MeshBuffers& b)
    {
        gl->glDeleteVertexArrays(1, &b.vao);
        gl->glDeleteBuffers(1, &b.vbo);
        gl->glDeleteBuffers(1, &b.ibo);
    }

    /// Drops what has not been drawn since @p before, then the longest unused while over the
    /// memory limit (never what the drawing in progress uses).
    void evict(GlFunctions* gl, int64_t before)
    {
        const qint64 limit = membudget::scaledBytes(256LL << 20, 64LL << 20);
        for (;;) {
            qint64 bytes = 0, oldest = frame, oldestKey = 0;
            auto mesh = meshByKey.end();
            for (auto it = meshByKey.begin(); it != meshByKey.end(); ++it) {
                bytes += (*it)->bytes;
                if ((*it)->used < oldest) {
                    oldest = (*it)->used;
                    mesh = it;
                }
            }
            bool picture = false;
            for (auto it = pictures.cbegin(); it != pictures.cend(); ++it) {
                bytes += it->bytes;
                if (it->used < oldest) {
                    oldest = it->used;
                    oldestKey = it.key();
                    picture = true;
                }
            }
            if (oldest >= frame || (oldest >= before && bytes <= limit))
                return;
            if (picture) {
                gl->glDeleteTextures(1, &pictures[oldestKey].texture);
                pictures.remove(oldestKey);
            } else {
                deleteMesh(gl, **mesh);
                meshes.erase(*mesh);
                meshByKey.erase(mesh);
            }
        }
    }

    void dropShadows(GlFunctions* gl)
    {
        if (shadowTexture)
            gl->glDeleteTextures(1, &shadowTexture);
        if (shadowDepth)
            gl->glDeleteRenderbuffers(1, &shadowDepth);
        if (shadowFbo)
            gl->glDeleteFramebuffers(1, &shadowFbo);
        shadowTexture = shadowDepth = shadowFbo = 0;
        shadowSize = shadowLayers = 0;
        shadowKey.clear();
        shadowScene = {};
        maps.clear();
    }

    void releaseCaches(GlFunctions* gl)
    {
        for (MeshBuffers& b : meshes)
            deleteMesh(gl, b);
        meshes.clear();
        meshByKey.clear();
        for (const Picture& p : std::as_const(pictures))
            gl->glDeleteTextures(1, &p.texture);
        pictures.clear();
        dropShadows(gl);
        drawn.clear();
        if (depthBuffer)
            gl->glDeleteRenderbuffers(1, &depthBuffer);
        depthBuffer = 0;
        depthSize = {};
    }

    /// The shadow maps of @p lights into the texture array; false when they cannot be made.
    bool drawShadows(GlFunctions* gl, const s3::Scene& s, const std::vector<Item>& items,
        std::vector<LightData>& lights, const QVector<const s3::Light*>& sources, QString* why)
    {
        int layers = 0, size = 0;
        for (size_t i = 0; i < lights.size(); ++i) {
            if (!sources[qsizetype(i)]->shadows)
                continue;
            lights[i].firstMap = layers;
            lights[i].maps = lights[i].type == int(s3::LightType::Point) ? 6 : 1;
            lights[i].radius
                = sources[qsizetype(i)]->softness * 8.0f * float(sources[qsizetype(i)]->shadowSize) / 1024.0f;
            layers += lights[i].maps;
            size = std::max(size, sources[qsizetype(i)]->shadowSize);
        }
        if (!layers)
            return true;
        if (layers > kMaxMaps || layers > maxLayers || size > maxTexture || size > maxRenderbuffer
            || qint64(layers) * size * size * 4 > kMaxShadowBytes) {
            *why = QStringLiteral("too many or too large shadow maps");
            return false;
        }
        shadowUsed = frame;
        const QByteArray key = s3::sceneKey(s, s3::Camera(), QSize(), s3::RenderOptions());
        if (!key.isEmpty() && key == shadowKey && shadowTexture)
            return true;

        if (size != shadowSize || layers != shadowLayers) {
            dropShadows(gl);
            gl->glGenTextures(1, &shadowTexture);
            gl->glActiveTexture(GL_TEXTURE4);
            gl->glBindTexture(GL_TEXTURE_2D_ARRAY, shadowTexture);
            gl->glTexImage3D(GL_TEXTURE_2D_ARRAY, 0, GL_R32F, size, size, layers, 0, GL_RED,
                GL_FLOAT, nullptr);
            gl->glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
            gl->glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
            gl->glGenRenderbuffers(1, &shadowDepth);
            gl->glBindRenderbuffer(GL_RENDERBUFFER, shadowDepth);
            gl->glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT32F, size, size);
            gl->glGenFramebuffers(1, &shadowFbo);
            shadowSize = size;
            shadowLayers = layers;
        }
        shadowKey.clear();
        maps.assign(size_t(layers), {});

        // A sphere around everything that casts.
        QVector3D lo(1e30f, 1e30f, 1e30f), hi(-1e30f, -1e30f, -1e30f);
        for (const s3::Mesh& m : s.meshes) {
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

        gl->glBindFramebuffer(GL_FRAMEBUFFER, shadowFbo);
        gl->glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, shadowDepth);
        gl->glUseProgram(depth.id);
        gl->glEnable(GL_DEPTH_TEST);
        gl->glDepthFunc(GL_LESS);
        gl->glDepthMask(GL_TRUE);
        gl->glDisable(GL_BLEND);
        for (size_t li = 0; li < lights.size(); ++li) {
            const LightData& lw = lights[li];
            if (!lw.maps)
                continue;
            const s3::Light& l = *sources[qsizetype(li)];
            const auto make = [&](int layer, const QVector3D& eye, const QVector3D& dir, Map map,
                                  const QMatrix4x4& projection) {
                const QVector3D up = std::abs(dir.y()) > 0.99f ? QVector3D(0, 0, 1) : QVector3D(0, 1, 0);
                QMatrix4x4 view;
                view.lookAt(eye, eye + dir, up);
                map.viewProj = projection * view;
                map.size = float(l.shadowSize);
                maps[size_t(layer)] = map;
                gl->glFramebufferTextureLayer(
                    GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, shadowTexture, 0, layer);
                if (gl->glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
                    return false;
                gl->glViewport(0, 0, l.shadowSize, l.shadowSize);
                const float far[4] = {1e30f, 0, 0, 0};
                const float one = 1.0f;
                gl->glClearBufferfv(GL_COLOR, 0, far);
                gl->glClearBufferfv(GL_DEPTH, 0, &one);
                gl->glUniform1i(u(gl, depth, depthUniforms, "uOrtho"), int(map.ortho));
                gl->glUniform2f(u(gl, depth, depthUniforms, "uRange"), map.nearZ, map.farZ);
                for (const Item& it : items) {
                    if (it.mesh->material.opacity < 0.5f)
                        continue; // mostly see-through: casts no shadow
                    const QMatrix4x4 mvp = map.viewProj * it.mesh->model;
                    gl->glUniformMatrix4fv(u(gl, depth, depthUniforms, "uMvp"), 1, GL_FALSE, mvp.constData());
                    gl->glUniform1i(u(gl, depth, depthUniforms, "uCut"), it.tex ? 1 : 0);
                    gl->glUniform1i(u(gl, depth, depthUniforms, "uRepeat"), int(it.mesh->material.repeat));
                    gl->glActiveTexture(GL_TEXTURE0);
                    gl->glBindTexture(GL_TEXTURE_2D, it.tex);
                    gl->glBindVertexArray(it.buffers->vao);
                    gl->glDrawElements(GL_TRIANGLES, GLsizei(it.buffers->indices.size()), GL_UNSIGNED_INT, nullptr);
                }
                return true;
            };
            Map map;
            QMatrix4x4 projection;
            bool ok = true;
            if (l.type == s3::LightType::Directional) {
                map.ortho = 1;
                map.nearZ = radius * 0.5f;
                map.farZ = radius * 3.5f;
                map.texel = 2 * radius / float(l.shadowSize);
                projection.ortho(-radius, radius, -radius, radius, map.nearZ, map.farZ);
                ok = make(lw.firstMap, centre - lw.direction * (radius * 2), lw.direction, map, projection);
            } else {
                const float fov = l.type == s3::LightType::Spot ? std::min(170.0f, 2 * l.coneAngle + 2) : 95.0f;
                map.farZ = (centre - lw.position).length() + radius * 1.1f;
                map.nearZ = std::max(1e-3f, map.farZ * 0.002f);
                map.texel = 2 * float(std::tan(double(fov) * kPi / 360.0)) / float(l.shadowSize);
                projection.perspective(fov, 1, map.nearZ, map.farZ);
                if (l.type == s3::LightType::Spot) {
                    ok = make(lw.firstMap, lw.position, lw.direction, map, projection);
                } else {
                    const QVector3D dirs[] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
                    for (int f = 0; f < 6 && ok; ++f)
                        ok = make(lw.firstMap + f, lw.position, dirs[f], map, projection);
                }
            }
            if (!ok) {
                *why = QStringLiteral("shadow maps cannot be drawn to");
                return false;
            }
        }
        shadowKey = key;
        if (!key.isEmpty())
            shadowScene = s;
        return true;
    }

    /// The triangles of all drawn objects far first, as CompScene3D.cpp orders them: runs of one
    /// object with their indices.
    struct Run
    {
        int item;
        GLsizei first, count;
    };
    static void sortTriangles(const std::vector<Item>& items, const QMatrix4x4& viewProj,
        std::vector<Run>& runs, std::vector<quint32>& indices)
    {
        struct Triangle
        {
            float depth;
            int item;
            quint32 i[3];
        };
        std::vector<Triangle> tris;
        for (size_t mi = 0; mi < items.size(); ++mi) {
            const Item& it = items[mi];
            if (it.skipped)
                continue;
            const s3::Mesh& m = *it.mesh;
            const QMatrix4x4 mvp = viewProj * m.model;
            std::vector<QVector4D> clip(size_t(m.positions.size()));
            for (qsizetype i = 0; i < m.positions.size(); ++i)
                clip[size_t(i)] = mvp.map(QVector4D(m.positions[i], 1));
            for (qsizetype i = 0; i + 2 < m.indices.size(); i += 3) {
                Triangle t {1e30f, int(mi), {m.indices[i], m.indices[i + 1], m.indices[i + 2]}};
                // The nearest corner of the part in front of the near plane.
                for (int c = 0; c < 3; ++c) {
                    const QVector4D& a = clip[t.i[c]];
                    const QVector4D& b = clip[t.i[(c + 1) % 3]];
                    const float da = a.z() + a.w(), db = b.z() + b.w();
                    if (da >= 0)
                        t.depth = std::min(t.depth, a.w());
                    if ((da >= 0) != (db >= 0))
                        t.depth = std::min(t.depth, a.w() + (b.w() - a.w()) * (da / (da - db)));
                }
                if (t.depth < 1e30f)
                    tris.push_back(t);
            }
        }
        std::stable_sort(tris.begin(), tris.end(),
            [](const Triangle& a, const Triangle& b) { return a.depth > b.depth; });
        indices.reserve(tris.size() * 3);
        for (const Triangle& t : tris) {
            if (runs.empty() || runs.back().item != t.item)
                runs.push_back({t.item, GLsizei(indices.size()), 0});
            indices.insert(indices.end(), {t.i[0], t.i[1], t.i[2]});
            runs.back().count += 3;
        }
    }

    void resolveSamples(GlKit& kit, const RenderTarget& samples, const RenderTarget& out, int S,
        GLuint quadVao)
    {
        GlFunctions* gl = kit.gl();
        kit.bindTarget(out);
        gl->glUseProgram(resolve.id);
        kit.setFullscreen(resolve);
        gl->glUniform1i(gl->glGetUniformLocation(resolve.id, "uSamples"), S);
        kit.bindTexture(0, samples.texture);
        gl->glBindVertexArray(quadVao);
        kit.drawQuad();
    }

    GLuint quadVao = 0; ///< the kit's, bound when render() was called
    PooledTarget draw(GlKit& kit, const s3::Scene& s, const s3::Camera& camera, QSize size,
        const s3::RenderOptions& options, const NodeTextureFn& nodeTexture, QString* why);
};

PooledTarget GlScene3D::Impl::draw(GlKit& kit, const s3::Scene& s, const s3::Camera& camera,
    QSize size, const s3::RenderOptions& options, const NodeTextureFn& nodeTexture, QString* why)
{
    GlFunctions* gl = kit.gl();
    PooledTarget out = kit.acquire(size);
    kit.bindTarget(*out);
    kit.clearTransparent();
    if (s.meshes.isEmpty())
        return out;

    int S = options.samples >= 4 ? 4 : options.samples >= 2 ? 2 : 1;
    while (S > 1 && qint64(size.width()) * size.height() * S * S > 40000000)
        S /= 2;
    const QSize big = size * S;
    if (big.width() > maxTexture || big.height() > maxTexture || big.width() > maxRenderbuffer
        || big.height() > maxRenderbuffer) {
        *why = QStringLiteral("the picture is too large for the graphics card");
        return {};
    }

    // The lights: ambient ones add up.
    std::vector<LightData> lights;
    QVector<const s3::Light*> sources;
    QVector3D ambient;
    for (const s3::Light& l : s.lights) {
        if (l.type == s3::LightType::Ambient) {
            ambient += l.color * l.intensity;
            continue;
        }
        LightData w;
        w.type = int(l.type);
        w.color = l.color * l.intensity;
        w.position = l.model.column(3).toVector3D();
        w.direction = (-l.model.column(2).toVector3D()).normalized();
        w.cosOuter = float(std::cos(double(l.coneAngle) * kPi / 180.0));
        w.cosInner = float(std::cos(double(l.coneAngle) * (1.0 - double(l.penumbra)) * kPi / 180.0));
        lights.push_back(w);
        sources << &l;
    }
    if (lights.size() > kMaxLights) {
        *why = QStringLiteral("more than %1 lights").arg(kMaxLights);
        return {};
    }
    const bool lit = options.lighting && !s.lights.isEmpty();

    // Meshes and pictures.
    std::vector<Item> items(size_t(s.meshes.size()));
    qint64 mixedTriangles = 0;
    bool seeThrough = false;
    for (int mi = 0; mi < s.meshes.size(); ++mi) {
        const s3::Mesh& m = s.meshes[mi];
        Item& it = items[size_t(mi)];
        it.mesh = &m;
        it.buffers = buffersOf(gl, m);
        if (!it.buffers) {
            *why = QStringLiteral("a mesh without normals or picture positions");
            return {};
        }
        bool tooLarge = false;
        const auto load = [&](quint64 key, const QImage& own, bool* opaque) -> GLuint {
            if (key)
                return nodeTexture ? nodeTexture(key) : 0;
            if (own.isNull())
                return 0;
            const Picture* p = pictureOf(gl, own);
            if (!p) {
                tooLarge = true;
                return 0;
            }
            if (opaque)
                *opaque = p->opaque;
            return p->texture;
        };
        it.rough = load(m.roughnessNode, m.roughnessImage, nullptr);
        it.normal = load(m.normalNode, m.normalImage, nullptr);
        it.emissive = load(0, m.emissiveImage, nullptr);
        bool opaque = false;
        if (m.textured) {
            it.tex = load(m.textureNode, m.image, &opaque);
            it.skipped = !it.tex && m.textureNode;
        }
        if (tooLarge) {
            *why = QStringLiteral("a picture is too large for the graphics card");
            return {};
        }
        if (it.skipped)
            continue;
        it.kind = m.material.opacity < 0.999f ? Item::SeeThrough
            : it.tex && !opaque              ? Item::Mixed
                                             : Item::Opaque;
        seeThrough = seeThrough || it.kind != Item::Opaque;
        if (it.kind == Item::Mixed)
            mixedTriangles += m.indices.size() / 3;
    }
    if (mixedTriangles > kMaxMixedTriangles) {
        *why = QStringLiteral("too many triangles with see-through pictures");
        return {};
    }
    if (coplanar(items)) {
        *why = QStringLiteral("flat objects in the same place");
        return {};
    }

    if (lit && !drawShadows(gl, s, items, lights, sources, why))
        return {};

    PooledTarget samples = kit.acquire(big);
    if (depthSize != big) {
        if (!depthBuffer)
            gl->glGenRenderbuffers(1, &depthBuffer);
        gl->glBindRenderbuffer(GL_RENDERBUFFER, depthBuffer);
        gl->glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT32F, big.width(), big.height());
        depthSize = big;
    }
    gl->glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    gl->glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, samples->texture, 0);
    gl->glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, depthBuffer);
    if (gl->glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
        *why = QStringLiteral("no depth buffer of this size");
        return {};
    }
    gl->glViewport(0, 0, big.width(), big.height());
    const float clear[4] = {0, 0, 0, 0};
    const float one = 1.0f;
    gl->glDepthMask(GL_TRUE);
    gl->glClearBufferfv(GL_COLOR, 0, clear);
    gl->glClearBufferfv(GL_DEPTH, 0, &one);
    gl->glEnable(GL_DEPTH_TEST);
    gl->glDepthFunc(GL_LESS);
    kit.setBlendOver(true);

    const QMatrix4x4 viewProj
        = s3::projectionMatrix(camera, double(size.width()) / size.height()) * s3::viewMatrix(camera);
    gl->glUseProgram(scene.id);
    const auto at = [&](const char* name) { return u(gl, scene, sceneUniforms, name); };
    const auto vec3 = [&](const char* name, const QVector3D& v) {
        gl->glUniform3f(at(name), v.x(), v.y(), v.z());
    };
    vec3("uEye", camera.model.column(3).toVector3D());
    vec3("uAmbient", ambient);
    gl->glUniform1i(at("uLit"), int(lit));
    gl->glUniform1i(at("uBlinn"), int(options.blinnPhong));
    gl->glUniform1i(at("uLights"), int(lights.size()));
    for (size_t i = 0; i < lights.size(); ++i) {
        const LightData& l = lights[i];
        const auto n = [i](const char* name) { return QByteArray(name) + '[' + QByteArray::number(int(i)) + ']'; };
        gl->glUniform4i(at(n("uLightInfo").constData()), l.type, l.firstMap, l.maps, 0);
        vec3(n("uLightColor").constData(), l.color);
        vec3(n("uLightPos").constData(), l.position);
        vec3(n("uLightDir").constData(), l.direction);
        gl->glUniform2f(at(n("uLightCos").constData()), l.cosOuter, l.cosInner);
        gl->glUniform1f(at(n("uShadowRadius").constData()), l.radius);
    }
    const bool shadowed = lit && std::any_of(lights.begin(), lights.end(), [](const LightData& l) { return l.maps > 0; });
    if (shadowed) {
        for (size_t i = 0; i < maps.size(); ++i) {
            const Map& m = maps[i];
            const auto n = [i](const char* name) { return QByteArray(name) + '[' + QByteArray::number(int(i)) + ']'; };
            gl->glUniformMatrix4fv(at(n("uMapViewProj").constData()), 1, GL_FALSE, m.viewProj.constData());
            gl->glUniform4f(at(n("uMapInfo").constData()), m.size, m.ortho, m.nearZ, m.farZ);
            gl->glUniform1f(at(n("uMapTexel").constData()), m.texel);
        }
        gl->glActiveTexture(GL_TEXTURE4);
        gl->glBindTexture(GL_TEXTURE_2D_ARRAY, shadowTexture);
    }

    const auto use = [&](const Item& it) {
        const s3::Mesh& m = *it.mesh;
        const s3::Material& mat = m.material;
        const QMatrix4x4 mvp = viewProj * m.model;
        const QMatrix4x4 nm = m.model.inverted().transposed();
        const float normal[9] = {nm(0, 0), nm(1, 0), nm(2, 0), nm(0, 1), nm(1, 1), nm(2, 1),
            nm(0, 2), nm(1, 2), nm(2, 2)};
        gl->glUniformMatrix4fv(at("uMvp"), 1, GL_FALSE, mvp.constData());
        gl->glUniformMatrix4fv(at("uModel"), 1, GL_FALSE, m.model.constData());
        gl->glUniformMatrix3fv(at("uNormalMatrix"), 1, GL_FALSE, normal);
        vec3("uColor", mat.color);
        vec3("uEmission", mat.emission);
        gl->glUniform1f(at("uOpacity"), mat.opacity);
        gl->glUniform1f(at("uSpecular"), mat.specular);
        gl->glUniform1f(at("uShininess"), mat.shininess);
        gl->glUniform1f(at("uMetallic"), mat.metallic);
        gl->glUniform1f(at("uRoughness"), mat.roughness);
        gl->glUniform1i(at("uPbr"), int(mat.pbr));
        gl->glUniform1i(at("uRepeat"), int(mat.repeat));
        const GLuint textures[] = {it.tex, it.rough, it.normal, it.emissive};
        int has = 0;
        for (int i = 0; i < 4; ++i) {
            gl->glActiveTexture(GLenum(GL_TEXTURE0 + i));
            gl->glBindTexture(GL_TEXTURE_2D, textures[i]);
            has |= textures[i] ? 1 << i : 0;
        }
        gl->glUniform1i(at("uHas"), has);
        gl->glBindVertexArray(it.buffers->vao);
    };

    if (!seeThrough) {
        gl->glUniform1i(at("uPass"), 0);
        for (const Item& it : items) {
            if (it.skipped)
                continue;
            use(it);
            gl->glDrawElements(GL_TRIANGLES, GLsizei(it.buffers->indices.size()), GL_UNSIGNED_INT, nullptr);
        }
    } else {
        std::vector<Run> runs;
        std::vector<quint32> indices;
        sortTriangles(items, viewProj, runs, indices);
        for (const Run& r : runs) {
            const Item& it = items[size_t(r.item)];
            use(it);
            // The order of this frame replaces the mesh's own, in its vertex array for the draw.
            gl->glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, sortedIndices);
            gl->glBufferData(GL_ELEMENT_ARRAY_BUFFER, GLsizeiptr(r.count) * 4,
                indices.data() + r.first, GL_STREAM_DRAW);
            if (it.kind == Item::Mixed) {
                // Only opaque samples write their depth: two passes, triangle by triangle.
                for (GLsizei t = 0; t < r.count; t += 3) {
                    const void* from = reinterpret_cast<const void*>(size_t(t) * 4);
                    for (int pass = 1; pass <= 2; ++pass) {
                        gl->glUniform1i(at("uPass"), pass);
                        gl->glDepthMask(pass == 1 ? GL_TRUE : GL_FALSE);
                        gl->glDrawElements(GL_TRIANGLES, 3, GL_UNSIGNED_INT, from);
                    }
                }
            } else {
                gl->glUniform1i(at("uPass"), 0);
                gl->glDepthMask(it.kind == Item::Opaque ? GL_TRUE : GL_FALSE);
                gl->glDrawElements(GL_TRIANGLES, r.count, GL_UNSIGNED_INT, nullptr);
            }
            gl->glDepthMask(GL_TRUE);
            gl->glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, it.buffers->ibo);
        }
    }

    // Only the colour stays attached to the pooled texture while this fbo is bound.
    gl->glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, 0, 0);
    gl->glDisable(GL_DEPTH_TEST);
    kit.setBlendOver(false);
    resolveSamples(kit, *samples, *out, S, quadVao);
    return out;
}

GlScene3D::GlScene3D()
    : d(std::make_unique<Impl>())
{ }

GlScene3D::~GlScene3D() = default;

int64_t GlScene3D::drawnCount()
{
    return g_drawn.load();
}

bool GlScene3D::isAvailable(GlKit& kit)
{
    return d->allowed(kit.gl()) && d->initialize(kit.gl());
}

PooledTarget GlScene3D::render(GlKit& kit, const s3::Scene& scene, const s3::Camera& camera,
    QSize size, const s3::RenderOptions& options, const NodeTextureFn& nodeTexture)
{
    GlFunctions* gl = kit.gl();
    m_refusal.clear();
    const auto refuse = [this](const QString& why) {
        m_refusal = why;
        qCDebug(lcRender).noquote() << "3D drawn by the processor:" << why;
        return PooledTarget();
    };
    GLint vao = 0;
    gl->glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &vao);
    if (!d->allowed(gl))
        return refuse(QStringLiteral("switched off or software OpenGL"));
    if (size.isEmpty() || !d->initialize(gl))
        return refuse(QStringLiteral("no shaders"));

    d->quadVao = GLuint(vao);
    // A scene that did not change since the last frame is not drawn again.
    QByteArray key = s3::sceneKey(scene, camera, size, options);
    if (!key.isEmpty())
        key.append(reinterpret_cast<const char*>(&options.lensK1), sizeof options.lensK1);
    if (!key.isEmpty()) {
        for (auto it = d->drawn.begin(); it != d->drawn.end(); ++it) {
            if (it->key != key)
                continue;
            d->drawnUsed = d->frame;
            PooledTarget out = kit.acquire(size);
            kit.bindTarget(*out);
            kit.setBlendOver(false);
            kit.blit(it->target->texture, GlKit::quadToNdc(QRectF(QPointF(0, 0), QSizeF(size)), size));
            return out;
        }
    }

    for (int i = 0; i < 16 && gl->glGetError() != GL_NO_ERROR; ++i) { }

    QString why;
    PooledTarget out;
    if (options.lensK1 == 0) {
        out = d->draw(kit, scene, camera, size, options, nodeTexture, &why);
    } else {
        // A wider straight picture, bent.
        s3::Camera wide = camera;
        const double half = std::tan(camera.angleOfView * std::numbers::pi / 360.0);
        const double f = size.width() / (2 * half);
        const double corner = std::hypot(size.width(), size.height()) / (2 * f);
        double r = corner;
        for (int i = 0; i < 10; ++i)
            r = corner / std::max(0.4, 1 + options.lensK1 * r * r);
        const double wider = std::clamp(r / corner, 1.0, 1.6);
        const QSize big(int(std::ceil(size.width() * wider)), int(std::ceil(size.height() * wider)));
        wide.angleOfView = 360.0 / std::numbers::pi * std::atan(half * big.width() / size.width());
        const PooledTarget source = d->draw(kit, scene, wide, big, options, nodeTexture, &why);
        if (source) {
            out = kit.acquire(size);
            kit.bindTarget(*out);
            kit.setBlendOver(false);
            gl->glUseProgram(d->lens.id);
            kit.setFullscreen(d->lens);
            gl->glUniform2f(gl->glGetUniformLocation(d->lens.id, "uSize"), float(size.width()), float(size.height()));
            gl->glUniform1f(gl->glGetUniformLocation(d->lens.id, "uFocal"), float(f));
            gl->glUniform1f(gl->glGetUniformLocation(d->lens.id, "uK1"), float(options.lensK1));
            kit.bindTexture(0, source->texture);
            gl->glBindVertexArray(GLuint(vao));
            kit.drawQuad();
        }
    }
    gl->glBindVertexArray(GLuint(vao));
    gl->glActiveTexture(GL_TEXTURE0);
    gl->glDepthMask(GL_TRUE);
    gl->glDisable(GL_DEPTH_TEST);
    kit.setBlendOver(false);
    if (const GLenum error = gl->glGetError(); error != GL_NO_ERROR) {
        d->releaseCaches(gl);
        return refuse(QStringLiteral("OpenGL error 0x%1").arg(error, 0, 16));
    }
    if (!out)
        return refuse(why);
    g_drawn.fetch_add(1);
    if (!key.isEmpty()) {
        d->drawnUsed = d->frame;
        PooledTarget keep = kit.acquire(size);
        kit.bindTarget(*keep);
        kit.blit(out->texture, GlKit::quadToNdc(QRectF(QPointF(0, 0), QSizeF(size)), size));
        d->drawn.push_front({key, scene, std::move(keep)});
        while (d->drawn.size() > 2)
            d->drawn.pop_back();
    }
    return out;
}

void GlScene3D::trim(GlKit& kit)
{
    if (!d->ready)
        return;
    ++d->frame;
    d->evict(kit.gl(), d->frame - kIdleFrames);
    if (!d->drawn.empty() && d->frame - d->drawnUsed > kIdleFrames)
        d->drawn.clear();
    if (d->shadowTexture && d->frame - d->shadowUsed > kIdleFrames)
        d->dropShadows(kit.gl());
}

void GlScene3D::releaseCaches(GlKit& kit)
{
    if (d->ready)
        d->releaseCaches(kit.gl());
}

void GlScene3D::dropPictures()
{
    d->drawn.clear();
}

void GlScene3D::destroy(GlKit& kit)
{
    GlFunctions* gl = kit.gl();
    releaseCaches(kit);
    for (GlProgram* p : {&d->scene, &d->depth, &d->resolve, &d->lens})
        p->destroy(gl);
    if (d->fbo)
        gl->glDeleteFramebuffers(1, &d->fbo);
    if (d->sortedIndices)
        gl->glDeleteBuffers(1, &d->sortedIndices);
    d = std::make_unique<Impl>();
}

} // namespace kk::render
