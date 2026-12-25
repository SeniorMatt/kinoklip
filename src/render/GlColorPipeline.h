// SPDX-License-Identifier: GPL-3.0-or-later
// GlColorPipeline — the GLSL twin of cm::cstApply() and its uniforms, for the programs that run
// a colour pipeline: the colour management effects (GlColorManagement.cpp) and the video shader
// of a colour managed project (GlVideo.cpp).
#pragma once

#include "core/ColorSpaces.h"
#include "render/GlKit.h"

#include <memory>

namespace kk::render {

/// GLSL: the uniforms and `vec3 apply(vec3 encodedRgb)`.
[[nodiscard]] const char* colorPipelineGlsl();

/// The uniforms of colorPipelineGlsl() in one program.
class ColorPipelineUniforms
{
public:
    void locate(GlFunctions* gl, const GlProgram& program);
    /// Sets them on the program in use.
    void set(GlFunctions* gl, const cm::CstParams& params) const;

private:
    GLint m_loc[13] {};
};

/// A colour pipeline over a whole premultiplied RGBA16F picture (the output color space
/// conversion). The program is built on first use.
class ColorPipelinePass
{
public:
    ColorPipelinePass();
    ~ColorPipelinePass();
    /// @return the converted picture, or null when the program cannot be built.
    PooledTarget apply(GlKit& kit, const RenderTarget& in, const cm::CstParams& params);
    void destroy(GlKit& kit);

private:
    std::unique_ptr<class GlEffect> m_effect;
    bool m_failed = false;
};

} // namespace kk::render
