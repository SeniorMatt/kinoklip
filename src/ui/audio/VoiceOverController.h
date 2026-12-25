// SPDX-License-Identifier: GPL-3.0-or-later
// VoiceOverController — record from the microphone onto an audio track while the timeline plays
// (spec 75): arm a track, count in, record, write the take as a WAV file, import it and place it.
#pragma once

#include "core/TimelineData.h"
#include "playback/AudioInput.h"

#include <QByteArray>
#include <QElapsedTimer>
#include <QHash>
#include <QObject>
#include <QString>
#include <QTimer>

#include <algorithm>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

namespace kk {

namespace media {
class WavWriter;
}

struct AppContext;

/// The voice-over tool.
///
/// * **Arm**: arming a track moves the arm there; armAlso() arms more tracks on the same input,
///   one input channel each (spec 377). An armed track opens its input device and meters it
///   (peak, with a clip indicator); nothing is recorded, and the input is only heard when
///   monitoring is switched on (off by default: no feedback).
/// * **Record**: startRecording() counts in (Preferences, 0 = none), then plays the timeline from
///   the playhead (when the application has a playback engine) and writes the input to a WAV file.
///   stopRecording() (also: playback stopping, Space, Stop, the end of the timeline) ends it.
/// * **Take**: the file "<track> take N.wav" is imported into the media pool (bin "Voice Over")
///   and laid over the armed track at the frame recording started at, overwriting what was
///   there, shifted by the input latency (the file keeps the whole recording; the clip skips
///   the latency at its head). Importing and placing are ONE undo step.
///
/// The input is behind AudioInput, created by an AudioInputFactory; tests give it a generated
/// signal. The state is per session (nothing is saved in the project).
///
/// Thread-safety: GUI thread only.
class VoiceOverController : public QObject
{
    Q_OBJECT
public:
    enum class State {
        Idle,
        CountIn,
        Recording
    };
    Q_ENUM(State)

    /// What a finished take made.
    struct Take
    {
        QString path; ///< the WAV file (inside the project file for single-file projects)
        QString mediaId; ///< its media pool item ("" if it was not imported)
        quint64 clipId = 0; ///< the clip placed on the track (0 = none)
        QString trackName;
        quint64 trackId = 0;
        int number = 0; ///< the N of "<track> take N"
        int64_t startFrame = 0; ///< playhead frame recording started at
        int64_t clipStart = 0; ///< frame the clip starts at (= startFrame)
        int64_t clipDuration = 0; ///< frames
        int64_t sourceInUs = 0; ///< latency skipped at the head of the file
        int64_t latencyUs = 0; ///< total latency compensated
        int64_t sampleFrames = 0; ///< samples per channel in the file
        int sampleRate = 0;
        int channels = 0;
    };

    /// Registers itself as AppContext::voiceOver. @p factory creates the input (tests pass
    /// their own).
    explicit VoiceOverController(AppContext& ctx, AudioInputFactory factory = qtAudioInputFactory(),
        QObject* parent = nullptr);
    ~VoiceOverController() override;

    /// Replaces the device list (default: systemAudioInputs()) and the "why no recording is
    /// possible" check (default: systemAudioInputProblem()); for tests.
    void setDeviceSource(
        std::function<QList<AudioInputDevice>()> lister, std::function<QString()> problemCheck);

    [[nodiscard]] State state() const { return m_state; }
    [[nodiscard]] bool isRecording() const { return m_state == State::Recording; }

    /// Replaces the factory inputs are made with (screenshots: a microphone that is not there).
    void setInputFactory(AudioInputFactory factory) { m_factory = std::move(factory); }

    // ---- Arming ----

    /// Arms audio track @p trackId of the active timeline. False (and lastMessage()) when no
    /// microphone is available, the track is locked or unknown, or recording is under way.
    bool arm(quint64 trackId);
    void disarm();
    [[nodiscard]] quint64 armedTrackId() const { return m_armedTrack; }
    [[nodiscard]] bool isArmed(quint64 trackId) const
    {
        return trackId
            && (trackId == m_armedTrack
                || std::find(m_also.begin(), m_also.end(), trackId) != m_also.end());
    }
    /// Arms @p trackId beside the armed tracks. False (and lastMessage()) when the input has
    /// no channel left for it or the track records from another input.
    bool armAlso(quint64 trackId);
    /// Every armed track, the first one armed first.
    [[nodiscard]] std::vector<quint64> armedTracks() const;
    /// Channels of the open input (0 while none is open).
    [[nodiscard]] int inputChannels() const { return m_input ? m_input->channels() : 0; }
    /// The input channel @p trackId records (0-based); -1 = all channels, the default of a
    /// single armed track. With several armed tracks each records one channel.
    [[nodiscard]] int channelFor(quint64 trackId) const;
    void setChannelFor(quint64 trackId, int channel);

    // ---- ADR ----

    /// Records cue @p cueId of the active timeline onto the armed track: playback starts the
    /// pre-roll before the cue, three beeps count in (when switched on), the take stops by
    /// itself after the cue's end and is placed on the cue's range. False with lastMessage().
    bool recordCue(quint64 cueId);
    /// Puts take @p index of cue @p cueId on the timeline and remembers it as the chosen one
    /// (one undo step).
    bool chooseTake(quint64 cueId, int index);
    /// Number of count-in beeps played since the recording started.
    [[nodiscard]] int beeps() const { return m_beeps; }

    // ---- Monitoring ----

    /// Plays the open input on the default output device (off by default; per session).
    void setMonitoring(bool on);
    [[nodiscard]] bool monitoring() const { return m_monitoring; }
    void setMonitorFactory(AudioMonitorFactory factory) { m_monitorFactory = std::move(factory); }
    /// Arms @p trackId, or disarms it when it is the armed track (the button's behaviour).
    bool toggleArm(quint64 trackId);

    /// Why a track cannot be armed now (no microphone, permission denied, a failure of the
    /// device); empty when arming works. The text of the arm button's tooltip.
    [[nodiscard]] QString problem() const;
    /// problem() for drawing (the timeline asks on every paint): the answer of the last check, at
    /// most 3 s old. The first check asks the system for its microphones, which loads Qt
    /// Multimedia (half a second), so it runs a little after start-up (inputChanged() follows)
    /// and until then nothing is reported as wrong.
    [[nodiscard]] QString problemForDisplay() const;

    // ---- Input ----

    /// The inputs offered in the menu, the system default first.
    [[nodiscard]] QList<AudioInputDevice> inputs() const;
    /// The input id used for @p trackId: its own choice, else Preferences' default input, else
    /// "" (system default).
    [[nodiscard]] QByteArray inputFor(quint64 trackId) const;
    /// True if @p trackId has its own input choice (not the default).
    [[nodiscard]] bool hasOwnInput(quint64 trackId) const { return m_inputs.contains(trackId); }
    /// Chooses the input of @p trackId (empty = the default again); reopens it when armed.
    void setInputFor(quint64 trackId, const QByteArray& deviceId);
    /// Name of the input @p trackId records from ("Default (Name)" style text for the menu).
    [[nodiscard]] QString inputName(quint64 trackId) const;

    // ---- Panel support ----

    /// Opens the input of track 0 ("a new track") for metering only, while the voice-over
    /// panel is open and no track is armed. False with lastMessage() when it cannot.
    bool startPreview();
    void stopPreview();
    /// Adds an audio track (one undo step) that records from the input chosen for track 0.
    /// Returns its id.
    quint64 addRecordingTrack();

    /// Where playback is heard, in seconds since the take's playback started; empty when
    /// unknown. Default: the playback engine; tests give their own.
    void setHeardSource(std::function<std::optional<double>()> heard) { m_heard = std::move(heard); }

    /// The delays measured from what was heard during the last (or running) recording, in
    /// seconds; their 90th percentile is used (tests and diagnostics).
    [[nodiscard]] const std::vector<double>& syncEstimates() const { return m_syncSeconds; }
    /// An input that delivers nothing for this long while recording counts as gone.
    static constexpr int kSilentInputMs = 3000;

    // ---- Level ----

    /// Peak of the armed input, 0..1 linear, falling back after the sound stops.
    [[nodiscard]] float peak() const { return m_peak; }
    /// True for 2 s after a sample reached full scale.
    [[nodiscard]] bool clipped() const;
    void clearClip() { m_clipTimer.invalidate(); }

    // ---- Recording ----

    /// Starts the count-in (or the recording at once when it is 0). False with lastMessage()
    /// when nothing is armed, the playhead is at the end, the track is locked, there is no input...
    bool startRecording();
    /// Ends the count-in (nothing is made) or the recording (the take is written, imported and
    /// placed). No-op when idle.
    void stopRecording();
    /// Cancels a count-in under way (nothing is made). True if there was one.
    bool cancelCountIn();
    /// startRecording() when idle, stopRecording() otherwise (the Record action).
    void toggleRecording();
    /// Seconds left in the count-in (0 outside it).
    [[nodiscard]] int countInRemaining() const { return m_countRemaining; }

    [[nodiscard]] const Take& lastTake() const { return m_lastTake; }
    /// The takes of the last recording, one per armed track.
    [[nodiscard]] const std::vector<Take>& lastTakes() const { return m_lastTakes; }
    /// The last explanation shown to the user (a refusal or a failure); empty after a success.
    [[nodiscard]] QString lastMessage() const { return m_lastMessage; }

    /// Folder the next take is written to (before it is stored in a single-file project).
    [[nodiscard]] QString takeFolder() const;
    /// File name of the next take of @p trackId ("A1 take 3.wav").
    [[nodiscard]] QString nextTakeFileName(quint64 trackId) const;

Q_SIGNALS:
    void armedChanged();
    void inputChanged();
    void stateChanged(VoiceOverController::State state);
    /// The count-in shows @p remaining seconds (3, 2, 1; 0 when recording starts).
    void countInTick(int remaining);
    /// The level of the armed input changed (about 30 times a second while sound arrives).
    void levelChanged();
    void takeFinished(const VoiceOverController::Take& take);
    /// Something the user must be told; @p error: it went wrong (a refusal or failure).
    void message(const QString& text, bool error);

private:
    /// What one armed track records.
    struct Writer
    {
        quint64 trackId = 0;
        int channel = -1; ///< input channel, -1 = all
        int number = 0;
        QString base;
        QString path;
        std::unique_ptr<media::WavWriter> wav;
    };
    void openMonitor();
    void openBeeper();
    void checkDevicePresent();
    void openInput();
    void measureSync();
    void restoreMute();
    void closeInput();
    void onSamples(const std::vector<float>& block);
    void onInputFailed(const QString& text);
    void tickCountIn();
    void beginTake();
    void finishTake();
    void placeTake(Take& take);
    void followCue(int64_t playhead);
    void playBeep();
    void abortTake(const QString& text);
    void setState(State state);
    void refuse(const QString& text);
    void decay();
    [[nodiscard]] std::optional<TrackRef> armedRef() const;
    [[nodiscard]] int nextTakeNumber(const QString& base) const;
    [[nodiscard]] QString takeBaseName(quint64 trackId) const;
    void checkArmedTrack();

    AppContext& m_ctx;
    AudioInputFactory m_factory;
    std::function<QList<AudioInputDevice>()> m_lister;
    std::function<QString()> m_problemCheck;

    State m_state = State::Idle;
    quint64 m_armedTrack = 0;
    quint64 m_armedTimeline = 0;
    QHash<quint64, QByteArray> m_inputs;
    std::unique_ptr<AudioInput> m_input;
    QString m_deviceProblem; ///< the input could not be opened / broke
    mutable QString m_shownProblem; ///< problemForDisplay(): the last check's answer
    mutable QElapsedTimer m_shownProblemAge;
    mutable bool m_shownProblemKnown = false;
    mutable bool m_shownProblemScheduled = false;

    float m_peak = 0.0f;
    float m_blockPeak = 0.0f;
    QElapsedTimer m_clipTimer;
    QTimer m_decayTimer;
    QElapsedTimer m_levelEmit;
    QByteArray m_openDevice; ///< id of the device the open input records from
    QElapsedTimer m_presentChecked;
    QElapsedTimer m_lastBlock; ///< since the input last delivered

    /// The count-in is timed by a clock, not by counting timer ticks: a late tick (a busy event
    /// loop) must not push the start of the take later and later.
    QTimer m_countTimer;
    QElapsedTimer m_countClock;
    int m_countTotal = 0; ///< seconds the count-in started with
    int m_countRemaining = 0;

    std::vector<quint64> m_also; ///< armed besides m_armedTrack
    QHash<quint64, int> m_channels;
    std::vector<Writer> m_writers;
    std::optional<AdrCue> m_cue; ///< the cue being recorded
    int m_beeps = 0;
    int64_t m_lastPlayhead = 0;
    QMetaObject::Connection m_cueConnection;
    std::unique_ptr<AudioMonitor> m_beeper;
    bool m_monitoring = false;
    AudioMonitorFactory m_monitorFactory;
    std::unique_ptr<AudioMonitor> m_monitor;
    int64_t m_startFrame = 0;
    bool m_finishing = false;
    bool m_preview = false; ///< the input is open for the panel's meter
    std::function<std::optional<double>()> m_heard;
    std::vector<double> m_syncSeconds; ///< measured head of the take before playback started
    bool m_muteChanged = false;
    bool m_muteBefore = false;
    QMetaObject::Connection m_rateConnection;

    Take m_lastTake;
    std::vector<Take> m_lastTakes;
    QString m_lastMessage;
};

} // namespace kk
