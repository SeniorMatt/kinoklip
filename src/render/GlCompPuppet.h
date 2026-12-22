// SPDX-License-Identifier: GPL-3.0-or-later
// GlCompPuppet — the GPU pass of the Puppet node (spec 347): the solved mesh drawn with the
// input picture as its texture. Render thread only.
#pragma once

#include "render/CompPuppet.h"
#include "render/GlKit.h"

namespace kk::render {

class GlCompPuppet
{
public:
    bool initialize(GlKit& kit, QString* why);
    void destroy(GlKit& kit);
    /// @p in warped by @p warp (timeline pixels, @p scale target pixels each); empty when
    /// nothing moves.
    [[nodiscard]] PooledTarget draw(
        GlKit& kit, const RenderTarget& in, const compmath::PuppetWarp& warp, double scale);

private:
    GlProgram m_program;
    GLuint m_vao = 0;
    GLuint m_vbo = 0;
    GLint m_quadVao = 0;
    std::vector<float> m_vertices;
};

} // namespace kk::render
