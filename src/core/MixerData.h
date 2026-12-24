// SPDX-License-Identifier: GPL-3.0-or-later
// MixerData — the Audio page's mixer model: channel strips (EQ, dynamics, pan, fader) of
// audio tracks and buses, bus routing, the output bus and track fader / pan automation.
#pragma once

#include "core/Animation.h"
#include "core/EffectInstance.h"
#include "core/Surround.h"

#include <QtGlobal>
#include <QString>
#include <QVector>

#include <array>
#include <cstdint>
#include <vector>

namespace kk {

/// Shape of one equalizer band (biquads from the RBJ audio EQ cookbook, render/Biquad.h).
enum class EqBandType {
    HighPass, ///< 12 dB / octave high-pass (gain unused)
    LowShelf,
    Bell, ///< peaking band
    Notch, ///< band reject (gain unused)
    HighShelf,
    LowPass ///< 12 dB / octave low-pass (gain unused)
};

/// One band of the parametric equalizer.
struct EqBand
{
    EqBandType type = EqBandType::Bell;
    bool enabled = true;
    double frequencyHz = 1000.0; ///< centre / corner frequency
    double gainDb = 0.0; ///< bells and shelves; ignored by the filters and the notch
    double q = 1.0; ///< bandwidth (bells, notch) or slope (filters, shelves; 0.707 = flat)

    friend bool operator==(const EqBand&, const EqBand&) = default;
};

/// Number of equalizer bands per channel strip (band 1 and 6 default to the filters).
inline constexpr int kEqBandCount = 6;
/// Limits of the equalizer controls (UI, ops and the loader clamp to them).
inline constexpr double kEqMinFrequencyHz = 20.0;
inline constexpr double kEqMaxFrequencyHz = 20000.0;
inline constexpr double kEqMaxGainDb = 24.0; ///< bells and shelves: -24 ... +24 dB
inline constexpr double kEqMinQ = 0.1;
inline constexpr double kEqMaxQ = 18.0;

/// The default bands: high-pass 80 Hz and low-pass 16 kHz (both off), low shelf 100 Hz,
/// bells at 500 Hz and 2 kHz, high shelf 8 kHz (all 0 dB, so the equalizer is neutral).
[[nodiscard]] std::array<EqBand, kEqBandCount> defaultEqBands();

/// The 6-band parametric equalizer of a channel strip.
struct EqSettings
{
    bool enabled = false; ///< the strip's EQ switch (off = bypassed)
    std::array<EqBand, kEqBandCount> bands = defaultEqBands();

    friend bool operator==(const EqSettings&, const EqSettings&) = default;
};

/// What the Gate / Expander section does below its threshold (Fairlight's Dynamics window).
enum class GateMode {
    Gate, ///< below the threshold the sound drops by the Range (a closed gate)
    Expander ///< below the threshold the sound drops by (Ratio - 1) dB per dB, up to the Range
};

/// Where the detector of the Gate and the Compressor listens (the "Key" of the strip).
enum class KeyKind {
    Self, ///< the strip's own signal (the default)
    Track, ///< the signal of another audio track (KeySource::id = TrackData::id) after its fader
    Bus ///< the signal of a bus (KeySource::id = BusData::id) after its fader; only for buses
};

/// Gate / Expander, Compressor and Limiter of a channel strip, in signal flow order (render/
/// Dynamics.h implements them), with the key (side-chain) source and key filters they share.
struct DynamicsSettings
{
    // ---- Expander / Gate (spec 136) ----
    bool gateEnabled = false;
    GateMode gateMode = GateMode::Gate;
    double gateThresholdDb = -45.0; ///< the gate opens above this key level (dBFS)
    double gateRangeDb = 40.0; ///< most the sound is lowered when closed (dB, positive)
    double gateRatio = 2.0; ///< Expander: output dB lost per dB the key is under the threshold + 1
    double gateAttackMs = 1.0; ///< time to open
    double gateHoldMs = 50.0; ///< the gate stays open this long after the key falls
    double gateReleaseMs = 150.0; ///< time to close
    double gateHysteresisDb = 3.0; ///< the gate closes this far under the threshold
    // ---- Key (side chain), for the Gate and the Compressor ----
    KeyKind keyKind = KeyKind::Self;
    quint64 keyId = 0; ///< track or bus id when keyKind is not Self
    double keyLowCutHz = 20.0; ///< key high-pass (20 = off)
    double keyHighCutHz = 20000.0; ///< key low-pass (20000 = off)
    // ---- Compressor and Limiter ----
    bool compressorEnabled = false;
    double thresholdDb = -20.0; ///< level above which the gain is reduced (dBFS)
    double ratio = 4.0; ///< input dB above the threshold per output dB (>= 1)
    double attackMs = 5.0; ///< time constant of the gain reduction rising
    double releaseMs = 120.0; ///< time constant of the gain reduction falling
    double makeupDb = 0.0; ///< gain added after the compressor
    double kneeDb = 0.0; ///< soft knee width (0 = hard knee)
    bool limiterEnabled = false;
    double limiterCeilingDb = -1.0; ///< the output never exceeds this sample level (dBFS)
    double limiterReleaseMs = 50.0;

    friend bool operator==(const DynamicsSettings&, const DynamicsSettings&) = default;
};

/// Limits of the dynamics controls.
inline constexpr double kDynMinThresholdDb = -60.0;
inline constexpr double kDynMaxRatio = 20.0;
inline constexpr double kDynMinTimeMs = 0.1;
inline constexpr double kDynMaxAttackMs = 300.0;
inline constexpr double kDynMaxReleaseMs = 4000.0;
inline constexpr double kDynMaxMakeupDb = 24.0;
inline constexpr double kDynMaxKneeDb = 24.0;
inline constexpr double kLimiterMinCeilingDb = -30.0;
inline constexpr double kGateMinThresholdDb = -80.0;
inline constexpr double kGateMaxRangeDb = 80.0;
inline constexpr double kGateMaxRatio = 10.0;
inline constexpr double kGateMaxHoldMs = 2000.0;
inline constexpr double kGateMaxHysteresisDb = 20.0;
inline constexpr double kKeyMinHz = 20.0; ///< the key filters are off at the ends of their range
inline constexpr double kKeyMaxHz = 20000.0;

/// A send of a channel strip (spec 137): a copy of the strip's signal into a bus, with its own
/// level and pan, taken before the strip's pan and fader (Pre) or after them (Post).
struct SendData
{
    int busId = 0; ///< destination bus (BusData::id); one send per bus on a strip
    bool enabled = true;
    bool preFader = false; ///< true: the signal before the pan and fader; false: after them
    double levelDb = 0.0; ///< send level: kSendMinDb (silence) ... kSendMaxDb
    double pan = 0.0; ///< balance of the send: -1 (left) ... +1 (right)

    friend bool operator==(const SendData&, const SendData&) = default;
};

/// Limits of the send controls.
inline constexpr double kSendMinDb = -96.0;
inline constexpr double kSendMaxDb = 12.0;
/// Most sends one strip can have.
inline constexpr int kMaxSends = 16;

/// The processing of one mixer channel (a track or a bus), in signal flow order:
/// phase invert -> EQ -> dynamics -> sends (Pre) -> pan -> fader -> mute -> sends (Post).
struct ChannelStrip
{
    EqSettings eq;
    bool invertLeft = false; ///< Phase Invert of the left channel (before the effects)
    bool invertRight = false; ///< Phase Invert of the right channel
    QVector<SendData> sends; ///< sends to buses (aux buses and other buses)
    DynamicsSettings dynamics;
    double volumeDb = 0.0; ///< fader (static value; tracks may automate it)
    double pan = 0.0; ///< -1 (left) ... +1 (right)
    bool muted = false; ///< buses only: tracks use TrackData::muted (header and mixer agree)

    friend bool operator==(const ChannelStrip&, const ChannelStrip&) = default;
};

/// Fader range (dB): -96 is silence ("-inf" in the UI), +12 the top of the fader.
inline constexpr double kFaderMinDb = -96.0;
inline constexpr double kFaderMaxDb = 12.0;

/// What a track does with its automation curves (Resolve's automation modes; spec 139).
enum class AutomationMode {
    Off, ///< automation is ignored; the static values play
    Read, ///< the recorded curves play (default)
    Touch, ///< reads; while a control is held during playback its moves are recorded, on release
           ///< the control returns to the curve
    Write, ///< during playback the controls' values are recorded continuously
    Latch, ///< like Touch, but after the release the last value keeps being written until stop
    Trim ///< reads; a moved control adds its change as an offset on top of the existing curve
};

/// Bus id of the main bus (Bus 1, always present, stereo by default).
inline constexpr int kMainBusId = 1;

/// Mixer settings of an audio track (TrackData::mix).
struct TrackMix
{
    ChannelStrip strip;
    bool mono = false; ///< channel format: mono (sources summed) or stereo
    /// Surround panner, used while the master bus is 5.1 (MixerData::format); the strip's
    /// stereo pan is then bypassed.
    SurroundPan surround;
    QVector<int> buses {kMainBusId}; ///< bus ids the track feeds (none = not heard)
    int vca = 0; ///< the VCA group the track is in (VcaData::id), 0 = none
    AutomationMode automation = AutomationMode::Read;
    /// The effect slots of the track (spec 133): audio effects of the same registry and
    /// processors as a clip's, run in list order on the whole track after its clips (and their
    /// own effects) and before the track's EQ, dynamics, pan and fader. A disabled slot is
    /// bypassed.
    QVector<EffectInstance> effects;
    /// Automation curves keyed by parameter ("volumeDb", "pan", "mute", "send.N",
    /// "fx.<id>.<param>", see mixkeys), keyed in timeline frames (not clip local: track
    /// automation stays where it was written).
    ParamSet automationKeys;

    friend bool operator==(const TrackMix&, const TrackMix&) = default;
};

/// A mix bus: the sum of the tracks routed to it, with its own channel strip.
struct BusData
{
    int id = kMainBusId; ///< stable, unique within the timeline (1 = main bus)
    QString name; ///< empty = automatic ("Bus <id>")
    bool mono = false;
    /// Aux bus: its input is send-only, tracks cannot be routed to it (spec 137).
    bool aux = false;
    ChannelStrip strip;

    friend bool operator==(const BusData&, const BusData&) = default;
};

/// A VCA group (spec 386): one fader that moves the level of several tracks together. No sound
/// runs through it: its level in dB is added to the fader of every member track (TrackMix::vca),
/// so the levels between the members stay, and its mute and solo act on all of them.
struct VcaData
{
    int id = 0; ///< stable, unique within the timeline (> 0)
    QString name; ///< empty = automatic ("VCA <id>")
    bool muted = false;
    bool solo = false;
    /// Only the fader (strip.volumeDb), the automation mode and the curves "volumeDb" and
    /// "mute" are used.
    TrackMix mix;

    friend bool operator==(const VcaData&, const VcaData&) = default;
};

/// The timeline's buses and output selection (TimelineData::mixer).
struct MixerData
{
    std::vector<BusData> buses {BusData {}}; ///< always starts with the main bus
    int outputBus = kMainBusId; ///< heard in playback and rendered by export
    /// Master bus format: Stereo (default) or 5.1. Stored in the project; old projects are stereo.
    BusFormat format = BusFormat::Stereo;
    int nextBusId = kMainBusId + 1;
    std::vector<VcaData> vcas; ///< VCA groups (spec 386), in mixer order
    int nextVcaId = 1;

    friend bool operator==(const MixerData&, const MixerData&) = default;
};

/// Automation parameter keys (TrackMix::automationKeys).
namespace mixkeys {
inline const QString kVolumeDb = QStringLiteral("volumeDb");
inline const QString kPan = QStringLiteral("pan");
/// Mute (spec 139): 0 = sounding, 1 = muted; stepped keys. Replaces TrackData::muted while read.
inline const QString kMute = QStringLiteral("mute");
/// Prefix of the level (dB) of the send to bus N: "send.N".
inline const QString kSendPrefix = QStringLiteral("send.");
/// Prefix of a parameter of a track effect slot: "fx.<effect id>.<parameter key>".
inline const QString kEffectPrefix = QStringLiteral("fx.");
} // namespace mixkeys

/// Display name of @p bus ("Bus 2" when unnamed).
[[nodiscard]] QString busDisplayName(const BusData& bus);
/// Display name of @p vca ("VCA 1" when unnamed).
[[nodiscard]] QString vcaDisplayName(const VcaData& vca);
/// Stable string of an automation mode ("off", "read", "touch", "write", "latch", "trim").
[[nodiscard]] QString automationModeToString(AutomationMode mode);
/// Parses automationModeToString(); unknown text gives @p fallback.
[[nodiscard]] AutomationMode automationModeFromString(const QString& text, AutomationMode fallback);
/// Stable string of a band type ("highpass", "lowshelf", "bell", "notch", "highshelf",
/// "lowpass").
[[nodiscard]] QString eqBandTypeToString(EqBandType type);
/// Parses eqBandTypeToString(); unknown text gives @p fallback.
[[nodiscard]] EqBandType eqBandTypeFromString(const QString& text, EqBandType fallback);
/// True if the band type uses its gain (bells and shelves).
[[nodiscard]] bool eqBandHasGain(EqBandType type);

} // namespace kk
