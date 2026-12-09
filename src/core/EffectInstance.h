// SPDX-License-Identifier: GPL-3.0-or-later
// EffectInstance — one effect on a clip or on a mixer track (its own header so MixerData.h can
// hold the effect slots of a track without including TimelineData.h).
#pragma once

#include "core/Animation.h"
#include "core/Mask.h"

#include <QString>

#include <optional>

namespace kk {

/// An effect applied to a clip. `type` is an EffectRegistry descriptor id (e.g. "gaussian_blur").
struct EffectInstance
{
    quint64 id = 0; ///< unique within the timeline (allocated with TimelineData::allocateId())
    QString type;
    bool enabled = true;
    ParamSet params; ///< keys from the descriptor's ParamDescriptor list
    /// The shape of a Mask effect (fxid::Mask; GitHub issue 48): the effect masks the picture
    /// the effects above it produced. Its id is the effect's id (kept equal by every lookup,
    /// see maskOfEffect()), so Inspector rows, keyframes and the viewer address it like a clip
    /// mask. Empty for every other effect and in projects from before the effect existed.
    std::optional<MaskData> mask;

    /// Gives the effect a new id; a Mask effect's shape follows (see `mask`).
    void setId(quint64 newId)
    {
        id = newId;
        if (mask)
            mask->id = newId;
    }

    friend bool operator==(const EffectInstance&, const EffectInstance&) = default;
};

} // namespace kk
