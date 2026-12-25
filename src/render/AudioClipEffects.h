// SPDX-License-Identifier: GPL-3.0-or-later
// AudioClipEffects — the processors of a clip's audio effect stack (ClipData::effects of an
// audio clip), run in list order on interleaved 48 kHz stereo float.
#pragma once

#include "core/TimelineData.h"

#include <memory>
#include <vector>

namespace kk::dsp {

/// One audio effect: reads its parameters, then filters a block in place.
class ClipEffect
{
public:
    virtual ~ClipEffect() = default;
    /// Takes the instance's parameters (cheap; called before every block). The first call
    /// after construction or reset() jumps to the values, later calls glide where needed.
    virtual void configure(const ParamSet& params) = 0;
    /// Clears the memory (filter state, delay lines, envelopes).
    virtual void reset() = 0;
    /// Processes @p frames interleaved stereo frames in place.
    virtual void process(float* io, int frames) = 0;
    /// The side-chain signal of the next process() call (interleaved stereo, as many frames;
    /// null = none). Only plugins listen.
    virtual void setSidechain(const float* key) { Q_UNUSED(key); }
    /// The delay of the processed sound for the current parameters, in frames (after
    /// configure()). The chain's owner reads this many frames ahead to cancel it.
    [[nodiscard]] virtual int latencyFrames() const { return 0; }
};

/// The effect stack of one clip: keeps one processor (and its memory) per EffectInstance and
/// runs the enabled ones in list order. A bypassed effect is skipped, so it costs nothing and
/// leaves the signal untouched; its memory is cleared, so switching it on starts clean.
///
/// Used by the mixer for playback and export alike (AudioMixer::mixClip), so both give the
/// same samples. The mixer calls reset() when a clip is not read contiguously (seek, loop,
/// new export), so a range always sounds the same from the same start.
///
/// Real-time safe in steady state (processors are created when an effect first appears).
/// Thread-safety: one instance per thread.
class ClipEffectChain
{
public:
    ClipEffectChain();
    ~ClipEffectChain();
    ClipEffectChain(const ClipEffectChain&) = delete;
    ClipEffectChain& operator=(const ClipEffectChain&) = delete;

    /// Processes @p frames frames of @p io through the enabled effects of @p effects.
    /// Returns false (and leaves @p io alone) if none is enabled and known.
    /// @p key: the side-chain signal of a track's effect slots (the strip's Key source), or null.
    bool process(const QVector<EffectInstance>& effects, float* io, int frames,
        const float* key = nullptr);
    /// The total delay (frames) of the enabled effects of @p effects; configures them first, so
    /// it is valid for the next process() call with the same list.
    [[nodiscard]] int latencyFrames(const QVector<EffectInstance>& effects);
    /// Clears the memory of every effect.
    void reset();
    /// How long (frames) the enabled effects of @p effects go on sounding after their input
    /// has stopped (a reverb tail, delay echoes, the ring of a flanger): the sum over the
    /// enabled effects, 0 if none has a tail. Depends on the parameters only, so it can be
    /// asked without a chain. The mixer keeps rendering the clip (with silent input) that long
    /// past its end.
    [[nodiscard]] static int tailFrames(const QVector<EffectInstance>& effects);

    /// True if @p effects has an enabled effect of a known audio type.
    [[nodiscard]] static bool hasActive(const QVector<EffectInstance>& effects);

private:
    struct Slot
    {
        quint64 id = 0;
        QString type;
        std::unique_ptr<ClipEffect> effect;
        bool wasOn = false; ///< ran in the last block
    };
    void prepare(const QVector<EffectInstance>& effects); ///< drops removed processors
    Slot* slotFor(const EffectInstance& fx); ///< the processor of @p fx (created if needed)
    std::vector<Slot> m_slots;
};

} // namespace kk::dsp
