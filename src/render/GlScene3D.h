// SPDX-License-Identifier: GPL-3.0-or-later
// GlScene3D — the 3D scenes of the Compositing page (render/CompScene3D.h) drawn by the graphics
// card (spec 371). The CPU rasterizer is the reference: the same sample positions (supersampled and
// box filtered), the same lighting, textures, shadow maps and drawing order, so both give the same
// picture up to rounding and edge samples. What cannot be drawn the same way is refused (render()
// returns an empty handle) and the caller uses the rasterizer. One per GL context, render thread only.
#pragma once

#include "render/CompScene3D.h"
#include "render/GlKit.h"

#include <QByteArray>

#include <cstdint>
#include <functional>
#include <list>
#include <memory>

namespace kk::render {

class GlScene3D
{
public:
    /// The texture of a node's picture input (scene3d::textureKey()), premultiplied, row 0 = top,
    /// any size; 0 = no picture.
    using NodeTextureFn = std::function<GLuint(quint64 key)>;

    GlScene3D();
    ~GlScene3D();

    /// False when every scene is left to the rasterizer (switched off, software OpenGL, macOS, no
    /// shaders): its pictures are then read back at once instead of being kept as textures.
    [[nodiscard]] bool isAvailable(GlKit& kit);

    /// @p scene seen by @p camera over transparent black, in a new RGBA16F target of @p size:
    /// what scene3d::rasterize() draws (with the lens distortion of @p options.lensK1). Empty
    /// handle: draw it with the rasterizer instead. Leaves depth testing and blending off and the
    /// vertex array that was bound before.
    [[nodiscard]] PooledTarget render(GlKit& kit, const scene3d::Scene& scene,
        const scene3d::Camera& camera, QSize size, const scene3d::RenderOptions& options,
        const NodeTextureFn& nodeTexture);

    /// Once per frame: drops what was not drawn for a while.
    void trim(GlKit& kit);
    /// Frees the cached buffers, textures and shadow maps (the programs stay).
    void releaseCaches(GlKit& kit);
    void destroy(GlKit& kit);
    /// Gives the kept pictures back to the target pool (no GL calls; before the pool goes).
    void dropPictures();

    /// Why the last render() returned nothing ("" when it drew).
    [[nodiscard]] const QString& lastRefusal() const { return m_refusal; }
    /// Scenes drawn on the graphics card since start (tests). Thread-safe.
    [[nodiscard]] static int64_t drawnCount();

private:
    struct Impl;
    std::unique_ptr<Impl> d;
    QString m_refusal;
};

} // namespace kk::render
