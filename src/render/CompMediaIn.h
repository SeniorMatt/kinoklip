// SPDX-License-Identifier: GPL-3.0-or-later
// CompMediaIn — the clip timing of a MediaIn node (spec 343): the Loader's Global In, trims,
// held frames, Loop and Reverse applied to the source a MediaIn reads. Shared by the CPU and
// the GPU evaluation.
#pragma once

#include "render/RenderTypes.h"

namespace kk::render {

/// Which frame of its source the MediaIn @p node in the composition of @p owner shows at comp
/// frame @p compFrame; -1 for nothing. Without timing of its own this is @p compFrame. The
/// source is the owner clip (its duration long) or another media pool item (its own length).
/// The MediaIns of a transition and the one that reads what is below an adjustment clip have no
/// timing.
[[nodiscard]] int64_t mediaInFrame(const ClipData& owner, const CompNode& node,
    int64_t compFrame, Rational fps, const MediaPathMap* media);

/// True when the composition of @p clip reads the clip's own picture only at retimed frames,
/// so the frame at the playhead need not be decoded.
[[nodiscard]] bool ownPictureOnlyTimed(const ClipData& clip);

} // namespace kk::render
