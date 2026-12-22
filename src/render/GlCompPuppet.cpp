// SPDX-License-Identifier: GPL-3.0-or-later
#include "render/GlCompPuppet.h"

namespace kk::render {

namespace {

const char* const kMeshVertex = R"(
layout(location = 0) in vec2 aPos;
layout(location = 1) in vec2 aUv;
uniform mat3 uPosMatrix;
out vec2 vUv;
out vec2 vQuad;
void main()
{
    gl_Position = vec4((uPosMatrix * vec3(aPos, 1.0)).xy, 0.0, 1.0);
    vUv = aUv;
    vQuad = vec2(0.5);
}
)";

const char* const kMeshFragment = R"(
uniform sampler2D uTex;
void main()
{
    fragColor = texture(uTex, vUv);
}
)";

} // namespace

bool GlCompPuppet::initialize(GlKit& kit, QString* why)
{
    GlFunctions* gl = kit.gl();
    if (!m_program.build(gl, "comp_puppet", kMeshFragment, why, kMeshVertex))
        return false;
    gl->glUseProgram(m_program.id);
    gl->glUniform1i(m_program.uniform(gl, "uTex"), 0);
    gl->glUseProgram(0);
    // Own VAO; GlKit's quad VAO stays bound for the context's lifetime, so rebind it after.
    gl->glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &m_quadVao);
    gl->glGenVertexArrays(1, &m_vao);
    gl->glBindVertexArray(m_vao);
    gl->glGenBuffers(1, &m_vbo);
    gl->glBindBuffer(GL_ARRAY_BUFFER, m_vbo);
    gl->glEnableVertexAttribArray(0);
    gl->glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(float), nullptr);
    gl->glEnableVertexAttribArray(1);
    gl->glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(float),
        reinterpret_cast<const void*>(2 * sizeof(float)));
    gl->glBindVertexArray(GLuint(m_quadVao));
    return true;
}

void GlCompPuppet::destroy(GlKit& kit)
{
    GlFunctions* gl = kit.gl();
    m_program.destroy(gl);
    if (m_vbo)
        gl->glDeleteBuffers(1, &m_vbo);
    if (m_vao)
        gl->glDeleteVertexArrays(1, &m_vao);
    m_vbo = m_vao = 0;
}

PooledTarget GlCompPuppet::draw(
    GlKit& kit, const RenderTarget& in, const compmath::PuppetWarp& warp, double scale)
{
    if (warp.isIdentity())
        return {};
    const puppet::Mesh& mesh = warp.deformer->mesh();
    if (mesh.triangles.empty() || warp.deformed.size() != mesh.vertices.size())
        return {};
    m_vertices.clear();
    m_vertices.reserve(mesh.triangles.size() * 4);
    const double w = in.size.width(), h = in.size.height();
    for (const int index : mesh.triangles) {
        const QPointF to = warp.deformed[size_t(index)] * scale;
        const QPointF from = mesh.vertices[size_t(index)] * scale;
        m_vertices.insert(m_vertices.end(),
            {float(to.x()), float(to.y()), float(from.x() / w), float(from.y() / h)});
    }
    GlFunctions* gl = kit.gl();
    PooledTarget out = kit.acquire(in.size);
    kit.bindTarget(*out);
    kit.clearTransparent();
    kit.setBlendOver(false);
    gl->glUseProgram(m_program.id);
    kit.setMatrix(m_program.posMatrix, GlKit::pixelToNdc(in.size));
    kit.bindTexture(0, in.texture);
    gl->glBindVertexArray(m_vao);
    gl->glBindBuffer(GL_ARRAY_BUFFER, m_vbo);
    gl->glBufferData(GL_ARRAY_BUFFER, GLsizeiptr(m_vertices.size() * sizeof(float)),
        m_vertices.data(), GL_STREAM_DRAW);
    gl->glDrawArrays(GL_TRIANGLES, 0, GLsizei(mesh.triangles.size()));
    gl->glBindVertexArray(GLuint(m_quadVao));
    return out;
}

} // namespace kk::render
