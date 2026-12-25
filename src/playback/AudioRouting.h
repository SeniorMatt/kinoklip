// SPDX-License-Identifier: GPL-3.0-or-later
// AudioRouting — pure logic behind the output device: which device to use (the user's choice
// or the system default), the played-position bookkeeping across a device switch, and the pull
// side of the ring that the sound device reads. No Qt Multimedia types, so all of it is
// unit-tested without sound hardware (tests/playback/test_audiorouting.cpp).
#pragma once

#include <QByteArray>
#include <QString>

#include "playback/MonitorControls.h"

#include <cstdint>
#include <vector>

namespace kk {

class AudioRing;
class MonitorControls;

/// One output device as the routing logic sees it.
struct AudioDeviceInfo
{
    QByteArray id; ///< QAudioDevice::id() (PulseAudio / PipeWire sink name)
    QString description; ///< human-readable name ("Bluetooth Headphones")
};

/// Result of chooseAudioOutput().
struct AudioRouteChoice
{
    enum class Reason {
        None, ///< no output device at all
        SystemDefault, ///< no device chosen: the system default
        Chosen, ///< the device chosen in Preferences, connected
        ChosenMissing, ///< the chosen device is not connected: the system default instead
    };
    QByteArray id; ///< empty for Reason::None
    Reason reason = Reason::None;
};

/// Picks the output device. @p preferredId: the device chosen in Preferences > System > Audio
/// I/O ("" = Automatic). @p available: the connected outputs. @p defaultId: the system default
/// output (QMediaDevices::defaultAudioOutput(); may be empty or not in @p available while the
/// sound server is between states).
///
/// * Automatic follows the system default.
/// * A chosen device that is connected wins over the default.
/// * A chosen device that is missing falls back to the default; once it is connected again
///   the next call returns it again (the choice is kept, nothing is forgotten).
/// * Without a usable default, the first available device is used.
[[nodiscard]] AudioRouteChoice chooseAudioOutput(const QByteArray& preferredId,
    const std::vector<AudioDeviceInfo>& available, const QByteArray& defaultId);

/// Played-frame bookkeeping of one play (AudioOutput::playedFrames()), across device switches.
///
/// A sound device reports how much it has played *of its own stream*; a new stream (device
/// switch) starts at 0 again. The tracker knows how many ring frames had been handed to devices
/// when the current stream started (beginStream()), so the current stream's frame k is ring
/// frame base + k. The frames the previous device had taken but not yet played are lost with
/// it (their sound is skipped, at most the device buffer plus its latency); the played count
/// therefore steps forwards over them and stays exactly the number of the ring frame being
/// heard, which keeps the picture in sync with the sound. The count never goes backwards.
///
/// Thread-safety: none (used by the audio thread only).
class PlayedFramesTracker
{
public:
    /// A new play: nothing played, nothing pulled.
    void reset()
    {
        m_base = 0;
        m_played = 0;
    }
    /// A device stream starts after @p pulledTotal ring frames were handed to earlier streams.
    void beginStream(int64_t pulledTotal) { m_base = pulledTotal; }
    /// New estimate from the current stream: @p processedFrames played by the stream (its own
    /// count since beginStream()), @p bufferedFrames still queued in the stream's buffer,
    /// @p pulledTotal ring frames handed over in this play (all streams). Heard = the smaller of
    /// the stream's own report and "handed over minus queued" (backends differ in what
    /// processedUSecs() means, see AudioOutput.cpp). Returns the played count (monotonic).
    int64_t update(int64_t processedFrames, int64_t bufferedFrames, int64_t pulledTotal);
    /// Last value returned by update() (0 after reset()).
    [[nodiscard]] int64_t played() const { return m_played; }
    /// Ring frames handed to earlier streams of this play.
    [[nodiscard]] int64_t streamBase() const { return m_base; }

private:
    int64_t m_base = 0;
    int64_t m_played = 0;
};

/// Copies @p frames frames of a mix of @p inChannels (2, or a 5.1 / 7.1 bus in the order of
/// core/Surround.h) to speakers of @p outChannels (2, 6 or 8, the same order): missing
/// speakers are silent, 7.1 on six speakers folds its rear and side pairs together, and
/// anything on two speakers is the ITU downmix.
void mapToSpeakers(const float* in, int inChannels, float* out, int outChannels, int frames);

/// The speakers to open for a mix of @p busChannels on a device with @p deviceChannels.
[[nodiscard]] int speakerChannels(int busChannels, int deviceChannels);

/// The pull side of the device: hands ring frames to the device, pads underruns with silence
/// and later skips as many ring frames, so device frame n always carries ring frame n. It is
/// kept across a device switch (with the ring), so the next device continues exactly where the
/// previous one stopped. Allocation-free in steady state.
///
/// Thread-safety: none (audio thread).
class RingPuller
{
public:
    /// @p ring: not owned. @p int16: produce int16 samples instead of float.
    RingPuller(AudioRing* ring, bool int16);

    /// Fills @p frames frames into @p out (float or int16, interleaved, channels() of them).
    /// Always produces all @p frames (silence where the ring is empty).
    void pull(char* out, size_t frames);
    /// Sample format of the next pull() (a device switch may change it).
    void setInt16(bool int16);
    [[nodiscard]] bool isInt16() const { return m_int16; }
    /// Speakers of the device stream (2, 6 or 8); ring frames are mapped to them.
    void setChannels(int channels);
    [[nodiscard]] int channels() const { return m_channels; }
    [[nodiscard]] int bytesPerFrame() const
    {
        return m_channels * (m_int16 ? int(sizeof(int16_t)) : int(sizeof(float)));
    }
    /// Frames handed out so far, silence padding included.
    [[nodiscard]] int64_t pulled() const { return m_pulled; }
    /// Ring frames still to be skipped for earlier underruns.
    [[nodiscard]] int64_t skipDebt() const { return m_skipDebt; }
    /// Monitor controls (Dim, Mono, Mute; spec 141) applied to what the device plays, after
    /// the ring: nullptr (the default) plays the ring as it is. Not owned.
    void setMonitor(const MonitorControls* monitor) { m_monitor = monitor; }

private:
    AudioRing* m_ring;
    const MonitorControls* m_monitor = nullptr;
    MonitorProcessor m_monitorProcessor;
    bool m_int16 = false;
    int m_channels = 2;
    std::vector<float> m_scratch; ///< float output before the int16 conversion
    std::vector<float> m_frames; ///< ring frames before the mapping to the speakers
    int64_t m_pulled = 0;
    int64_t m_skipDebt = 0;
};

} // namespace kk
