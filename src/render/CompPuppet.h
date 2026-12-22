// SPDX-License-Identifier: GPL-3.0-or-later
// CompPuppet — what the Puppet node (spec 347) does on one frame: its mesh and where its
// vertices are. The CPU evaluation draws it with puppet::drawDeformed(), the GPU pass
// (GlCompPuppet) draws the same triangles. The factored mesh is kept between frames. Thread-safe.
#pragma once

#include "compositing/puppet/Puppet.h"
#include "core/Composition.h"

#include <QSizeF>

#include <memory>
#include <vector>

namespace kk::render::compmath {

struct PuppetWarp
{
    std::shared_ptr<const puppet::Deformer> deformer; ///< nullptr: nothing moves
    std::vector<QPointF> deformed; ///< frame pixels, one per mesh vertex

    [[nodiscard]] bool isIdentity() const { return !deformer; }
};

/// The warp of a Puppet node with parameters @p p at comp frame @p frame on a timeline of
/// @p frameSize pixels. Identity without pins and with every pin where it was put, unless
/// @p keepStill (the viewer shows the mesh then too).
[[nodiscard]] PuppetWarp puppetWarp(
    const ParamSet& p, double frame, QSizeF frameSize, bool keepStill = false);

// ---- Editing the pins (positions normalised, y from the bottom) ----

/// Puts a new pin where @p at is in the picture as it looks on @p frame: the picture does not
/// move. Returns the pin's slot, or -1 when every slot is taken.
int addPuppetPin(CompNode& node, int64_t frame, QPointF at, QSizeF frameSize);
/// Removes pin @p pin with its keys. False if it is not there.
bool removePuppetPin(CompNode& node, int pin);
/// Keys the position and angle of every pin at @p frame. False without pins.
bool keyPuppetPins(CompNode& node, int64_t frame);

} // namespace kk::render::compmath
