// SPDX-License-Identifier: GPL-3.0-or-later
// AudioMixer — mixes the audio tracks of a timeline into 48 kHz interleaved stereo float.
#pragma once

#include "core/MixerOps.h"
#include "core/TimelineData.h"
#include "render/MixLevels.h"
#include "render/RenderTypes.h"

#include <QElapsedTimer>
#include <QString>

#include <cstdint>
#include <limits>
#include <memory>
#include <unordered_map>
#include <vector>

namespace kk::media {
class AudioDecoder;
}
namespace kk::dsp {
class ChannelProcessor;
}

namespace kk {

/// Mixes a TimelineData's audio tracks (PLAN §5.4):
///
/// * per clip a media::AudioDecoder (pooled by clip id, so contiguous playback never seeks;
///   closed after `idleCloseMs` without use);
/// * source position from clip start / sourceInUs and the retime curve or constant speed
///   (core/Retime.h). Retimed clips with ClipData::pitchCorrection are time stretched
///   (render/TimeStretch.h, WSOLA: tempo follows the curve, pitch stays); without it they are
///   resampled along the curve (pitch follows the speed). Freeze parts (speed
///   below 2 %, either direction) are muted; reversed parts play the source backwards;
/// * clip audio effects (ClipData::effects of an audio clip, render/AudioClipEffects.h): the
///   clip's source samples run through the enabled effects in list order, before volume, pan,
///   fades and transitions, so everything after sees the processed sound;
/// * volume in dB (ClipData::audio keys::VolumeDb, keyframed; interpolated between frames
///   and ramped linearly over kBlockFrames-sample blocks, so automation never clicks);
/// * constant-power pan: θ = (pan + 1)·π/4, gains √2·cos θ / √2·sin θ (unity at centre,
///   +3 dB on the remaining side at the extremes; applied as a balance to stereo sources);
/// * track mute/solo (any solo → only solo tracks play);
/// * transitions: an audio clip's own transitionIn/Out, or — for clips linked to a video clip
///   (same non-zero linkGroup) — the video clip's transition, centred on the cut, using source
///   handles; fades from/to silence at track ends. The gain curve follows the audio
///   transition type (core/AudioTransitions.h: 0 dB linear, -3 dB, +3 dB equal power,
///   exponential, logarithmic, S-curve); a video transition (the linked clip's, or a video id
///   stored on an audio clip by older projects) is the +3 dB equal-power crossfade (sin/cos);
/// * Nested clips (compound clips, nested timelines): the nested timeline's own mix (all its
///   audio tracks, recursively, before the master clipper) is the clip's source, read through
///   a child mixer per clip so contiguous playback never re-opens anything;
/// * fade handles (ClipData::fadeInFrames / fadeOutFrames): equal-power gain ramps
///   (audioFadeGain() in core/ClipAttributes.h), times the volume and transitions;
/// * Clip Attributes channel routing (ClipData::attributes, applied by the decoder:
///   media::AudioDecoder::setChannelMapping());
/// * the mixer graph (Audio page, core/MixerData.h; render/AudioMixerGraph.cpp): every
///   audio track's clips are summed into a track buffer, which runs through the track's
///   channel strip in this order: channel format (mono = (L + R) / 2) -> 6-band EQ ->
///   compressor -> limiter -> pan (the constant-power law below, from the track's pan
///   automation or static pan) -> fader (automation or static) -> mute / solo; then it is
///   added to every bus the track is routed to. Phase Invert (per side) is applied first,
///   before the track's effect slots. Sends (spec 137): after the inserts every strip copies
///   its signal into the buses it sends to, scaled by the send's level and pan - before its
///   pan and fader (Pre) or after them (Post); buses with sends run after every strip that
///   feeds them (tracks, routes, other buses' sends, keys), so the order never depends on the
///   block size. A bus applies its pan after its inserts too. Each bus: sum -> channel format -> EQ ->
///   compressor -> limiter -> fader -> mute. The output bus (MixerData::outputBus, default
///   Bus 1) is what mix() returns, so playback and export hear the same thing. Gains glide
///   (~5 ms) and EQ parameters glide (~10 ms), so nothing clicks or zippers. A mix call that
///   does not continue the previous one (seek, loop jump, new export) clears the filter and
///   envelope memory first, so a range always mixes the same way from the same start;
/// * a soft clipper on the master (transparent below −1 dBFS, asymptotic to ±1).
///
/// Performance: allocation-free in steady state (scratch buffers grow only; decoders and
/// channel processors are only created when a clip starts playing or a track / bus appears;
/// tracks without sound and without a filter tail skip their processing). Opening a decoder costs a
/// few ms, so call mix() from a thread that buffers ahead of the audio device, not from a hard
/// real-time callback.
///
/// Thread-safety: NOT thread-safe; one mixer per consumer thread (playback, export).
class AudioMixer
{
public:
    static constexpr int kSampleRate = 48000; ///< output rate (Hz)
    static constexpr int kChannels = 2; ///< interleaved L, R
    static constexpr int kBlockFrames = 64; ///< gain ramp granularity in samples

    AudioMixer();
    ~AudioMixer();
    AudioMixer(const AudioMixer&) = delete;
    AudioMixer& operator=(const AudioMixer&) = delete;

    /// Media id → path table used to open clips (replaces the previous one).
    void setMediaPaths(std::shared_ptr<const MediaPathMap> media);
    /// Decoders unused for this long are closed (default 10 s).
    void setIdleCloseMs(qint64 ms) { m_idleCloseMs = ms; }

    /// Writes @p frames stereo sample frames (2·frames floats) starting at timeline sample
    /// @p startSample48k (= framesToSamples48k(timeline frame)) into @p out. Silence where
    /// nothing plays. Always writes every sample.
    void mix(const TimelineData& timeline, int64_t startSample48k, int frames, float* out);

    /// The master bus in its own format (TimelineData::mixer.format): writes busChannels(format)
    /// interleaved floats per frame. Stereo is mix(). Mono: (L + R) / 2 of the stereo mix, in
    /// which the track, bus and send pans are neutral. 5.1 (L R C LFE Ls Rs) and 7.1
    /// (L R C LFE Lb Rb Ls Rs): every track runs through its strip as usual (EQ, dynamics, fader,
    /// mute / solo), then its surround panner (TrackMix::surround) places it in the room and feeds
    /// the LFE send; buses and their strips work on all channels. Soft clipped per channel.
    /// mix() on a surround timeline returns the ITU downmix of this, and on a mono timeline the
    /// mono signal on both sides, so playback monitors in stereo.
    void mixBus(const TimelineData& timeline, int64_t startSample48k, int frames, float* out);

    /// The 5.1 / 7.1 signal behind the last mix() of a surround timeline (busChannels() floats per
    /// frame, that call's frames), for the loudness meter. Valid until the next call.
    [[nodiscard]] const float* surroundMix() const { return m_surroundMix.data(); }

    /// Closes every decoder (e.g. after a project change).
    void reset();

    /// Meter readings: when set, every mix() of this (master) mixer clears @p levels and
    /// fills it with the post-fader peaks of every audio track and bus and of the output
    /// (not owned; nullptr = no metering).
    void setLevels(MixLevels* levels) { m_levels = levels; }

    /// Tap: while set, every mix() also copies the signal of one mixer channel after its fader
    /// (a track's or a bus's, before it goes on to the buses) into @p dest, which must hold
    /// 2 * frames floats of every mix() call; silence where the channel does not sound (muted,
    /// not soloed, unknown). Used to measure one track's or bus's own mix (render/MixLoudness.h).
    void setTap(const MixTarget& target, float* dest)
    {
        m_tap = target;
        m_tapDest = dest;
    }
    void clearTap() { m_tapDest = nullptr; }

    /// Number of open decoders (tests, stats).
    [[nodiscard]] int openDecoders() const { return int(m_decoders.size()); }

    // ---- Maths (public for tests) ----

    /// dB → linear gain; ≤ −96 dB is silence (0).
    [[nodiscard]] static float dbToGain(double db);
    /// Constant-power pan gains for @p pan in [−1, 1] (clamped).
    static void panGains(double pan, float& left, float& right);
    /// Soft clipper: identity for |x| ≤ kClipKnee, smooth tanh knee above, never beyond ±1.
    [[nodiscard]] static float softClip(float x);
    /// Linear level (−1 dBFS) above which the soft clipper starts to act.
    static constexpr float kClipKnee = 0.891251f;

private:
    struct Decoder;
    struct Fade;

    struct Channel;

    Decoder* decoderFor(const ClipData& clip, const NestedTimelines& nested);
    /// Adds the mix of @p tl's output bus over [start, start + frames) to @p out (no
    /// clipping): tracks through their strips into the buses, buses through theirs
    /// (AudioMixerGraph.cpp).
    void mixTimeline(const TimelineData& tl, const NestedTimelines& nested, int64_t startSample48k,
        int frames, float* out);
    /// Adds the clips of @p track over [start, start + frames) to @p out (clip volume, pan,
    /// fades and transitions; no track processing). Returns whether any clip played.
    bool mixTrackClips(const TimelineData& tl, const NestedTimelines& nested,
        const TrackData& track, int64_t startSample48k, int frames, float* out);
    /// The processor state of track @p id / bus @p id (created on first use).
    Channel& trackChannel(quint64 id);
    Channel& busChannel(int id);
    /// Clears every channel's filter and envelope memory (a non-contiguous mix).
    void resetChannels();
    /// The 5.1 / 7.1 mix: every channel into @p out, soft clipped, with the meters.
    void mixSurround(const TimelineData& tl, int64_t startSample48k, int frames, float* out);
    /// Adds the stereo @p in (one track after its fader) to the N = 6 or 8 channels of @p out,
    /// placed by the track's room panner.
    template<int N>
    void addSurround(Channel& channel, bool pre, const TrackData& track, const float* in, float* out,
        int frames);
    /// EQ and dynamics of a bus on m_busN channels.
    void processSurroundBus(Channel& channel, const BusData& bus, float* io, int frames, const float* key);
    /// Reads @p count source samples of clip decoder @p d from source sample @p first.
    void readSource(
        Decoder& d, const NestedTimelines& nested, int64_t first, float* out, int count);
    /// Retimed clip: the source for timeline samples [from, from + n) (time stretched when
    /// the clip has pitch correction, else resampled along the retime curve).
    const float* retimedSource(Decoder& d, const NestedTimelines& nested, const ClipData& clip,
        Rational fps, int64_t clipStart, int64_t sourceIn, int64_t from, int n);
    /// Pitch-shifted source (ratio = frequency factor, same length) for timeline samples
    /// [from, from + n) of a clip that is not retimed.
    const float* pitchedSource(Decoder& d, const NestedTimelines& nested, double ratio,
        int64_t clipStart, int64_t sourceIn, int64_t from, int n);
    /// Adds one clip over timeline samples [from, to) to @p out; false if it has no source.
    /// @p inputEnd is the sample where the clip's sound stops; up to @p to (past it) only the
    /// tail of its audio effects is rendered, from silent input (spec 140).
    bool mixClip(const TimelineData& tl, const NestedTimelines& nested, const ClipData& clip,
        const Fade& head, const Fade& tail, int64_t from, int64_t to, int64_t inputEnd, float* out);
    void collectIdle();

    std::shared_ptr<const MediaPathMap> m_media;
    int m_depth = 0; ///< nesting depth of this mixer (0 = the master mixer)
    std::unordered_map<quint64, std::unique_ptr<Decoder>> m_decoders; ///< by clip id
    std::vector<float> m_source; ///< decoded source samples (scratch)
    std::vector<float> m_resampled; ///< speed-adjusted samples (scratch)
    std::vector<float> m_mirrorRaw; ///< scratch of the mirrored source read (reversed audio)
    std::vector<float> m_pitchF; ///< m_pitchZ low-passed (pitch up above an octave)
    std::vector<float> m_pitchZ; ///< a pitched clip's time-stretched source (scratch)
    std::vector<float> m_primeBuffer; ///< latency priming samples of a clip's effects (scratch)
    std::vector<float> m_silentInput; ///< a clip's source with silence from its end (scratch)
    std::vector<float> m_effectBuffer; ///< a clip's samples after its audio effects (scratch)
    std::vector<double> m_positions; ///< retime curve source positions per block (scratch)
    QElapsedTimer m_clock;
    qint64 m_idleCloseMs = 10000;
    // ---- Mixer graph (AudioMixerGraph.cpp) ----
    std::unordered_map<quint64, std::unique_ptr<Channel>> m_trackChannels; ///< by track id
    std::unordered_map<int, std::unique_ptr<Channel>> m_busChannels; ///< by bus id
    std::vector<float> m_trackBuffer; ///< one track's signal (scratch)
    std::vector<float> m_trackPrimeBuffer; ///< a track's slot priming samples (scratch)
    std::vector<float> m_sendPre; ///< a strip's signal before its pan and fader (scratch, spec 137)
    std::vector<std::vector<float>> m_busBuffers; ///< per MixerData::buses index (scratch)
    // Key (side chain) scheduling of one mix call (scratch, spec 136).
    std::vector<unsigned char> m_trackState, m_busState; ///< done / busy / is-a-key flags
    std::vector<std::pair<KeyKind, int>> m_trackKeys, m_busKeys; ///< key kind and index
    int64_t m_nextSample = std::numeric_limits<int64_t>::min(); ///< contiguity check
    MixLevels* m_levels = nullptr;
    float* m_surroundOut = nullptr; ///< 5.1 / 7.1 sum of this mix (null = stereo mix)
    int m_busN = 6; ///< channels of m_surroundOut
    std::vector<std::vector<float>> m_busBuffersN; ///< the buses of a surround mix (scratch)
    std::vector<float> m_panN, m_panPreN; ///< one track placed in the room (scratch)
    std::vector<float> m_pair, m_busDown; ///< a channel pair; a bus's stereo downmix (scratch)
    std::vector<float> m_surroundMix; ///< surround mix of mix(), stereo mix of a mono mixBus()
    std::vector<float> m_stereoScratch; ///< discarded stereo bus mix of a surround mix
    MixTarget m_tap; ///< setTap()
    float* m_tapDest = nullptr;
};

} // namespace kk
