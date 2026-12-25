// SPDX-License-Identifier: GPL-3.0-or-later
// PlaybackEngine — plays a Timeline: transport state machine (play/pause/J-K-L shuttle/step/
// loop), audio-master clock, frame look-ahead through the Compositor, preview quality.
#pragma once

#include "core/MixerOps.h"
#include "media/DecodeStats.h"
#include "playback/AudioOutput.h"
#include "playback/AutoQuality.h"
#include "playback/FrameScheduler.h"
#include "playback/PlaybackClock.h"
#include "playback/ShuttleControl.h"
#include "render/MixLevels.h"
#include "render/RenderTypes.h"

#include <QHash>
#include <QObject>
#include <QSize>
#include <QTimer>

#include <cstdint>
#include <future>
#include <memory>
#include <optional>
#include <tuple>

namespace kk {

class AudioFeeder;
class AudioRing;
class Compositor;
class MediaPool;
class Timeline;

/// Transport conventions that differ between editors (and future "interface profiles", see
/// docs/archive/plan.md 5.10). Kept as data so a profile can swap them; read from QSettings by
/// fromSettings() (keys under "playback/").
struct PlaybackBehaviour
{
    /// Play pressed on the last frame starts again from the start of the range (true), or
    /// does nothing (false).
    bool restartAtEnd = true;
    /// "Play around current frame": pre-roll / post-roll around the playhead (ms).
    int prerollMs = 2000;
    int postrollMs = 2000;
    /// After play-around (and play in-to-out), return the playhead to where it started.
    bool returnAfterPlayAround = true;
    /// Moving the playhead while playing (a ruler click or drag, the viewer's scrub bar, edit
    /// and marker navigation keys) stops playback at the new frame, as Premiere does. Off
    /// (default, Resolve): playback carries on from there (spec 48.2).
    bool stopOnPlayheadMove = false;
    /// An edit during playback (spec 48.8; render::sameArrangement() says what is one) stops
    /// playback at the current frame. Off (default): playback carries on over the new timeline.
    /// Only the engine told of the project's edits acts on it (the program, not source players).
    bool stopOnEdit = false;
    /// Show every frame (Resolve: Show All Video Frames), spec 337: at normal speed no frame is
    /// skipped; when the computer cannot keep up, playback slows down and is silent until it can.
    bool everyFrame = false;

    /// Values stored in QSettings ("playback/restartAtEnd", "playback/prerollMs",
    /// "playback/postrollMs", "playback/returnAfterPlayAround", "playback/stopOnPlayheadMove",
    /// "playback/stopOnEdit"), defaults where unset.
    [[nodiscard]] static PlaybackBehaviour fromSettings();
    /// Stores stopOnPlayheadMove ("playback/stopOnPlayheadMove").
    static void setStopOnPlayheadMove(bool on);
};

/// Plays a kk::Timeline (the program, or the private one-clip timeline of a SourcePlayer).
///
/// **Transport.** stopped (paused) / playing (forward 1x) / shuttling (any other rate,
/// -8x..8x, including 0.5x slow play). J/K/L go through ShuttleControl. step() pauses and moves
/// by frames. Loop (toggle) repeats [in, out) if both marks are set, else the whole timeline;
/// playInToOut() plays the marked range once (or looping if loop is on).
///
/// **Clock.** With sound the audio device is the master at every rate (PlaybackClock in audio
/// mode, fed by AudioOutput::playedFrames()); the AudioFeeder thread mixes ahead into a
/// lock-free AudioRing that the device pulls from. Reverse, shuttle and slow play are
/// varispeed: the sound is resampled, pitched like a tape (spec 1.16). Muted or no device: a
/// free-running wall clock. If the device produces no position within kAudioStartTimeoutMs
/// the engine falls back to the wall clock (logged).
///
/// **Audio scrubbing** (setAudioScrubbing(), Shift+S; spec 23.7): while paused, every
/// playhead move (ruler or scrub bar drag, frame steps, navigation) plays a short snippet
/// from the new position; the device stops kScrubIdleMs after the last move. Moves made by
/// the playhead line rather than its head (SilentPlayheadMove; spec 1.27) stay silent.
///
/// **Video.** A precise ~4 ms GUI timer polls the clock; FrameScheduler keeps 2-3
/// Compositor::renderAsync() requests ahead of it and presents the newest finished frame that
/// is due (frameReady()). Late frames are dropped, never shown late, so picture and sound
/// never drift apart. While paused, playhead moves (scrub) and timeline edits render one
/// coalesced still frame at Full quality.
///
/// **Quality** (Resolve's "Timeline Proxy Resolution"). Full (the default) renders every frame
/// at full resolution and drops frames when rendering cannot keep up. Half / Quarter cap the
/// render resolution at 1/2 or 1/4 of the *timeline* resolution. Auto (opt-in) renders Full
/// while paused and lets AutoQuality switch between Full and Half during playback.
///
/// **Output size.** Viewers register as output clients (setOutputClient()) with their picture
/// size in device pixels; outputSize() is the timeline aspect fitted into the largest client,
/// never above timeline resolution, and frames are rendered at renderSize() = the smaller of
/// outputSize() and the proxy resolution (so Half changes nothing for a viewer that shows
/// fewer pixels than half the timeline resolution anyway). Textures (zero copy) are requested
/// when the GPU compositor is active and every client can draw them, otherwise images.
///
/// **Seeking while playing** (clicking or dragging the ruler or playhead, Home/End...): playback
/// carries on from the new position, like Resolve. The engine *parks*: the stale look-ahead is
/// cancelled, sound stops, the target frame is rendered like a paused scrub (coalesced, so a
/// drag renders what it can and always ends on the last position), and clock and sound resume
/// from the target once it is on screen and no further seek arrived for kSeekResumeMs (or
/// after kSeekMaxParkMs at the latest). The transport state stays Playing throughout.
///
/// **Timeline sync.** The engine follows Timeline::playheadChanged (scrub/seek from the
/// timeline, keyboard navigation) and writes the playhead back at most every
/// kPlayheadIntervalMs during playback (the timeline view follows it). Timeline::changed
/// updates the snapshot used for new requests and the audio mix.
///
/// **Edits while playing** (spec 48.7): the clock runs on and the position stays. Timeline::changed
/// cancels the frames in flight, renders the due frame of the new timeline and updates the play
/// range (the timeline's end follows the edit; a loop whose range changed restarts its clock).
/// noteEditCommitted() (the program engine, from Project::editCommitted) then has the unheard
/// sound mixed again if the edit touched it, or stops playback (PlaybackBehaviour::stopOnEdit).
///
/// Thread-safety: GUI thread only. Owns the audio feeder thread and (if not given one) the
/// Compositor with its render thread.
class PlaybackEngine : public QObject
{
    Q_OBJECT
public:
    /// Transport state.
    enum class State {
        Stopped, ///< not moving (paused)
        Playing, ///< forward at 1x
        Shuttling ///< any other non-zero rate
    };
    Q_ENUM(State)

    /// Timeline proxy resolution setting (the values are stored in settings: keep the order).
    enum class QualityMode {
        Auto,
        Full,
        Half,
        Quarter
    };
    Q_ENUM(QualityMode)

    /// Construction options (all optional).
    struct Options
    {
        /// Compositor to share (e.g. the program engine's); nullptr = create one.
        std::shared_ptr<Compositor> compositor;
        /// Sound device; nullptr = the default QAudioSink output (unless noAudio).
        std::unique_ptr<AudioOutput> audio;
        /// No sound device at all (always the free-running clock).
        bool noAudio = false;
    };

    /// Playback statistics since the last resetStats() (measurements, tests).
    struct Stats
    {
        int64_t presented = 0; ///< frames shown while playing
        int64_t dropped = 0; ///< frames skipped at |rate| = 1 (gaps in the presented sequence)
        /// Frames shown whose source picture (RenderedFrame::sourceId) differs from the one shown
        /// before; `presented` also counts a picture shown again.
        int64_t uniqueFrames = 0;
        /// At |rate| = 1: frames shown with the same source picture as the frame before (the
        /// decoder had no new picture when one was due; a clip below the timeline rate counts
        /// its legitimate repeats here too). Frames without a source (generators) are not counted.
        int64_t repeatedFrames = 0;
        double playSeconds = 0.0; ///< wall time spent playing
        double averageRenderMs = 0.0; ///< compositor time per presented frame (moving average)
        double averageDecodeMs = 0.0; ///< of averageRenderMs: decoding (+ hw download)
        double averageUploadMs = 0.0; ///< ... texture uploads
        double averageCompositeMs = 0.0; ///< ... drawing (excluding uploads)
        double averageOutputMs = 0.0; ///< ... output texture / readback
        double lastSeekMs = 0.0; ///< last seek while playing: until its target was on screen
        int64_t seeksWhilePlaying = 0; ///< seeks while playing (each move of a drag counts)
        bool audioMaster = false; ///< current clock source
        double avOffsetFrames = 0.0; ///< last audio - clock error seen by the clock (frames)
        [[nodiscard]] double fps() const { return playSeconds > 0 ? presented / playSeconds : 0.0; }
    };

    static constexpr int kTickMs = 4; ///< clock poll / presentation interval
    static constexpr int kPlayheadIntervalMs = 33; ///< Timeline::setPlayhead throttle (~30 Hz)
    static constexpr int kAudioStartTimeoutMs = 600; ///< no device position -> wall clock
    static constexpr int kSeekResumeMs = 80; ///< quiet time after a seek before motion resumes
    static constexpr int kSeekMaxParkMs = 400; ///< resume even if the target is not shown yet
    /// Audio scrubbing: the device stops this long after the last playhead move.
    static constexpr int kScrubIdleMs = 350;
    /// Decoders of upcoming clips are prepared this long before the cut. Worst case measured
    /// with the software decoder (open + seek + 230 frames of 1080p H.264): 500 ms on a hot
    /// laptop; a hardware decoder's open alone can take 1 s (see readme.md, spec 72).
    static constexpr int kCutLookAheadMs = 2000;
    /// ... and at most this long when the preparations measured so far took long.
    static constexpr int kCutLookAheadMaxMs = 4000;
    /// Above this speed frames are skipped too widely to know which ones come after a cut.
    static constexpr double kCutLookAheadMaxRate = 2.0;
    /// While paused, the decoders of the cuts in the next kCutLookAheadMaxMs are prepared once
    /// the playhead has rested this long (a scrub must not open decoders at every position) ...
    static constexpr int kParkedPrepareDelayMs = 150;
    /// ... and kept reserved this much longer than the cut is away, for a play that starts later.
    static constexpr int kParkedPrepareSlackMs = 10000;

    /// Creates an engine with its own Compositor and the default audio output.
    explicit PlaybackEngine(QObject* parent = nullptr);
    /// Creates an engine with @p options.
    explicit PlaybackEngine(Options options, QObject* parent = nullptr);
    ~PlaybackEngine() override;

    // ---- Content ----

    /// Plays @p timeline (not owned; nullptr = nothing). Stops playback.
    void setTimeline(Timeline* timeline);
    [[nodiscard]] Timeline* timeline() const { return m_timeline; }
    /// Media paths follow @p pool (not owned) from now on.
    void setMediaPool(MediaPool* pool);
    /// Fixed media path table (instead of setMediaPool()).
    void setMediaPaths(std::shared_ptr<const MediaPathMap> media);
    /// Proxy / optimized media for the picture (render/ProxySelection.h, nullptr = the camera
    /// originals) and the media table to use instead of the pool's own paths (offline
    /// originals play their proxy's sound; nullptr = the pool's paths). The application
    /// rebuilds both when the pool, the links or Playback > Proxy Handling change.
    void setSubstitutes(
        std::shared_ptr<const ProxyMap> proxies, std::shared_ptr<const MediaPathMap> media);
    /// Media id -> path table the engine renders with (other renderers sharing compositor()).
    [[nodiscard]] const std::shared_ptr<const MediaPathMap>& mediaPaths() const { return m_media; }
    /// Proxy map in use (viewer indicator).
    [[nodiscard]] const std::shared_ptr<const ProxyMap>& proxies() const { return m_proxies; }
    /// True when the current timeline shows at least one proxy / optimized media file.
    [[nodiscard]] bool proxiesInUse() const { return m_proxiesInUse; }
    /// Render cache of the current timeline snapshot (Playback > Render Cache); frames of
    /// cached chunks are shown from the cache. nullptr = no cache.
    void setRenderCache(std::shared_ptr<const RenderCacheView> view);
    /// The compositor (shareable with other engines).
    [[nodiscard]] std::shared_ptr<Compositor> compositor() const { return m_compositor; }
    /// Color page "bypass all grades" (Shift+D): the viewers show the pictures without clip
    /// and timeline grades (and without the render cache, whose chunks are graded). Not part
    /// of the project; export always renders the grades.
    void setBypassGrades(bool bypass);
    /// Which grades renderImage() applies.
    enum class ImageGrades {
        Viewer, ///< what the viewers show: clip and timeline grades unless bypassed (Shift+D)
        All, ///< clip and timeline grades whatever the bypass state (Color page thumbnails)
        None, ///< no grades (the Color page's input picture of a clip grade)
        ClipsOnly ///< clip grades, no timeline grade (the input picture of the timeline grade)
    };
    /// Renders program frame @p frame of the engine's current snapshot as an image of
    /// @p outSize (what the viewer shows, without captions: scopes, gallery stills), with the
    /// engine's media table, proxies and render cache; @p grades chooses the grades (the
    /// Color page's qualifier picker, highlight and node thumbnails grade the input picture
    /// themselves). Any thread may wait on the future.
    [[nodiscard]] std::future<RenderedFramePtr> renderImage(
        int64_t frame, QSize outSize, ImageGrades grades = ImageGrades::Viewer) const;
    [[nodiscard]] bool bypassGrades() const { return m_bypassGrades; }
    /// Tracking effects (spec 70): renders frame @p frame of @p timeline (a private, modified
    /// copy of the current snapshot) as an image of @p outSize, with the engine's media table and
    /// proxies, graded whatever the viewer bypass is, never from the render cache. Any thread may
    /// wait on the future.
    [[nodiscard]] std::future<RenderedFramePtr> renderImageOf(
        std::shared_ptr<const TimelineData> timeline, int64_t frame, QSize outSize) const;
    /// Effects live preview (spec 47): renders frame @p frame of @p timeline (a private,
    /// modified copy of the current snapshot) the way the viewer's next paused still would be
    /// rendered: same size, quality, outputs (textures when every client draws them), media,
    /// proxies, grade bypass and Dynamic Zoom, captions included; never from the render cache
    /// (it holds the unmodified timeline). @p cancelled (optional) drops the request while it
    /// still waits in the render queue. Nothing of the engine's state changes.
    [[nodiscard]] std::future<RenderedFramePtr> renderAlternative(
        std::shared_ptr<const TimelineData> timeline, int64_t frame,
        std::shared_ptr<const std::atomic<bool>> cancelled = nullptr) const;
    /// false while the viewer's on-screen Dynamic Zoom controls are shown: the program frames
    /// are rendered without the clips' Dynamic Zoom, so the start and end rectangles can be
    /// drawn over the whole picture (spec 24.20). Default true.
    void setDynamicZoomApplied(bool applied);
    /// Compositing page (issue #7): the program frames become node @p nodeId (0 = MediaOut) of
    /// clip @p clipId's composition (the clip's own picture when it has none), so the page
    /// plays with the Edit page's pipeline: look-ahead, frame skipping, proxy size, frame
    /// dropping and statistics. Several viewers may ask; the lowest @p priority is served.
    /// @p owner identifies the asker for clearCompositionView().
    /// @p transition 1 / 2: node of the composition of the clip's own transitionIn / transitionOut
    /// (spec 128); the program then plays the transition window.
    void setCompositionView(
        const void* owner, int priority, quint64 clipId, quint64 nodeId, int transition = 0);
    void clearCompositionView(const void* owner);
    /// The asker whose node the program frames show now (nullptr = the timeline).
    [[nodiscard]] const void* compositionViewOwner() const;
    /// Compositing page sound (GitHub issue #7, Resolve's Fusion page Audio button and the
    /// MediaIn Audio tab): while set, the audio the engine plays is
    /// compositionSound() of clip @p clipId: silent when @p enabled is false, otherwise the
    /// timeline's mix, or only the clip's own sound with the composition's Solo setting, moved
    /// by its Sound Offset. Picture, Edit page and Cut page are untouched (they never set it;
    /// the Compositing page clears it when it is hidden).
    void setCompositionAudio(const void* owner, quint64 clipId, bool enabled);
    void clearCompositionAudio(const void* owner);
    /// What the Compositing page plays for clip @p clipId of @p timeline: nothing when
    /// @p enabled is false; else, when the clip's composition has Solo Audio, only the audio
    /// clips linked to the clip (same non-zero link group, overlapping it; a clip without a
    /// linked audio clip is silent, as on the Edit page, where a video clip makes no sound by
    /// itself); then every remaining audio clip is moved by the composition's Sound Offset (its
    /// source position changes by the offset at the clip's speed). Returns @p timeline itself
    /// when nothing changes.
    [[nodiscard]] static std::shared_ptr<const TimelineData> compositionSound(
        const std::shared_ptr<const TimelineData>& timeline, quint64 clipId, bool enabled);
    /// What the audio feeder mixes: the timeline snapshot, or its compositionSound().
    [[nodiscard]] std::shared_ptr<const TimelineData> soundTimeline() const;
    [[nodiscard]] bool dynamicZoomApplied() const { return m_dynamicZoomApplied; }
    /// Compositing page viewers: Compositor::renderCompositionNode() of node @p nodeId (0 =
    /// MediaOut) of clip @p clipId of @p timeline at comp frame @p compFrame, with the
    /// engine's media table, proxies and current quality, so MediaIn decodes what the
    /// program shows.
    [[nodiscard]] std::future<RenderedFramePtr> renderCompositionNode(
        std::shared_ptr<const TimelineData> timeline, quint64 clipId, quint64 nodeId,
        int64_t compFrame, QSize outSize, unsigned outputs, int transition = 0) const;

    // ---- State ----

    [[nodiscard]] State state() const;
    /// Current rate (0 = paused; 1 = play; negative = reverse).
    [[nodiscard]] double rate() const { return m_rate; }
    [[nodiscard]] bool isPlaying() const { return m_rate != 0.0; }
    /// Current position in timeline frames (the clock's frame while playing).
    [[nodiscard]] int64_t position() const { return m_position; }
    /// Length of the timeline in frames (0 if none).
    [[nodiscard]] int64_t duration() const;
    [[nodiscard]] bool loop() const { return m_loop; }
    [[nodiscard]] bool pingPong() const { return m_pingPong; }
    /// Transport conventions (restart at end, pre/post-roll).
    void setBehaviour(const PlaybackBehaviour& behaviour) { m_behaviour = behaviour; }
    [[nodiscard]] const PlaybackBehaviour& behaviour() const { return m_behaviour; }
    /// The last presented frame (keep it alive while drawing; see RenderedFrame).
    [[nodiscard]] RenderedFramePtr currentFrame() const { return m_current; }

    // ---- Output ----

    /// Registers/updates viewer @p client wanting pictures of up to @p pixelSize (device
    /// pixels); @p canDrawTextures: the client draws GL textures (zero copy).
    void setOutputClient(const void* client, QSize pixelSize, bool canDrawTextures);
    /// Unregisters @p client.
    void removeOutputClient(const void* client);
    /// True while at least one viewer shows this engine's pictures.
    [[nodiscard]] bool hasOutputClients() const { return !m_clients.isEmpty(); }
    /// Picture size of the largest client (timeline aspect, never above timeline resolution).
    [[nodiscard]] QSize outputSize() const;
    /// Size frames are rendered at now: outputSize() capped by the proxy resolution.
    [[nodiscard]] QSize renderSize() const;
    void setQualityMode(QualityMode mode);
    [[nodiscard]] QualityMode qualityMode() const { return m_qualityMode; }
    /// Quality used for the next requests.
    [[nodiscard]] Quality currentQuality() const;
    /// Seconds of the timeline heard since playback last started (sub-frame, latency
    /// compensated); empty while stopped or until the sound device plays. Recording lines its
    /// takes up with this.
    [[nodiscard]] std::optional<double> heardSeconds() const;
    /// Mutes the sound (the clock becomes the wall clock).
    void setMuted(bool muted);
    [[nodiscard]] bool isMuted() const { return m_muted; }
    /// Linear output volume 0..1.
    void setVolume(float volume);
    /// True if a sound device is available.
    [[nodiscard]] bool hasAudio() const;
    /// Audio scrubbing on / off for every engine (program and source players; spec 23.7;
    /// default on, like Resolve). A scrub sound already playing ends at its idle timeout.
    static void setAudioScrubbing(bool on);
    [[nodiscard]] static bool audioScrubbing();
    /// True while a scrub snippet is playing or the scrub device is still open (tests).
    [[nodiscard]] bool isScrubbingAudio() const { return m_scrubActive; }
    /// While one of these lives, playhead moves (on every engine) render their frame as usual
    /// but play no scrub snippet: the playhead was moved by its line, not by its head in a
    /// ruler (spec 1.27). Nestable. GUI thread only.
    class SilentPlayheadMove
    {
    public:
        SilentPlayheadMove();
        ~SilentPlayheadMove();
        SilentPlayheadMove(const SilentPlayheadMove&) = delete;
        SilentPlayheadMove& operator=(const SilentPlayheadMove&) = delete;
    };
    /// True while a mouse button is held, so the playhead moves are a drag: pictures then come
    /// quickly first and exactly once the hand rests (FrameScheduler). GUI thread only.
    [[nodiscard]] static bool playheadDragged();
    /// Tests: 1 = as if dragging, 0 = never, -1 = ask the mouse (default).
    static void setPlayheadDraggedForTests(int state);
    /// True while a SilentPlayheadMove lives.
    [[nodiscard]] static bool playheadMovesSilent();

    // ---- Statistics ----
    [[nodiscard]] Stats stats() const;

    // ---- Meters (Audio page, Mixer panel) ----

    /// Levels and loudness of the audio being heard (MeterFrame::sample = -1 while stopped or
    /// without a sound device). Updated at most every kMeterIntervalMs while playing.
    [[nodiscard]] const MeterFrame& meters() const { return m_meterFrame; }
    /// Restarts the integrated loudness and the maximum true peak.
    void resetLoudness();
    /// Pauses or continues the loudness measurement (Start / Pause of the loudness meter).
    void setLoudnessPaused(bool paused);
    /// The signal of the spectrum analyser: a track or bus, or the main mix (nullptr; spec 141).
    void setSpectrumSource(const MixTarget* strip);
    [[nodiscard]] bool loudnessPaused() const { return m_loudnessPaused; }
    /// Throttle of metersUpdated() (about 30 updates per second).
    static constexpr int kMeterIntervalMs = 33;
    void resetStats();
    /// The frame scheduler (tests).
    [[nodiscard]] FrameScheduler& scheduler() { return m_scheduler; }

public Q_SLOTS:
    /// Plays forward at 1x from the current position (from the start if at the end).
    void play();
    /// Pauses at the current frame.
    void pause();
    /// Pauses if moving, plays otherwise.
    void togglePlay();
    /// The Play and Play Reverse buttons (#105): the button of the direction that runs pauses, the
    /// other one turns playback around without stopping. (Space, togglePlay(), always pauses.)
    void pressPlay();
    void pressPlayReverse();
    /// Stops: like pause(), and also ends play-in-to-out and resets the shuttle.
    void stop();
    /// Plays at @p rate (clamped to +/-ShuttleControl::kMaxRate; 0 pauses).
    void setRate(double rate);
    /// L: forward shuttle (1x, 2x, 4x, 8x) or, with K held, frame step / slow play.
    void shuttleForward();
    /// J: reverse shuttle (see shuttleForward()).
    void shuttleReverse();
    /// K: pause.
    void shuttleStop();
    /// Physical J/K/L key state (from a key event filter) for K+L / K+J.
    void setShuttleKeyHeld(ShuttleControl::Key key, bool held);
    /// Draws the frame at the playhead again while paused (a slow background result such as a
    /// Background Removal matte arrived, spec 78). Playing: nothing, the next frames show it.
    void redrawStill();
    /// Pauses and moves by @p frames (clamped to the timeline).
    void step(int64_t frames);
    /// Moves by one second of frames (@p direction +1 / -1).
    void stepSeconds(int direction);
    /// Moves to @p frame (keeps playing if playing; see "Seeking while playing").
    void seek(int64_t frame);
    /// Turns looping on/off.
    void setLoop(bool loop);
    /// Turns ping-pong on/off: at the end of the range playback turns round and plays backwards,
    /// at its start forwards again. It wins over loop; the range is the same as the loop's.
    void setPingPong(bool pingPong);
    /// The range a loop / ping-pong plays when no in/out marks are set (the clip a Color or
    /// Compositing page shows). @p owner identifies the page; an empty range clears it.
    void setLoopRange(const void* owner, int64_t start, int64_t end);
    void clearLoopRange(const void* owner);
    /// Plays from the in mark to the out mark (whole timeline if unmarked).
    void playInToOut();
    /// Plays from pre-roll before to post-roll after the current frame once, then returns to
    /// it (PlaybackBehaviour; Resolve's "play around current frame").
    void playAroundCurrent();
    /// Moves to the in mark / to the last frame before the out mark.
    void goToIn();
    void goToOut();
    /// Moves to the first / last frame.
    void goToStart();
    void goToEnd();
    /// An undo step of the timeline played was finished, undone or redone; see "Edits while
    /// playing". @p keepsPlaying: Project::markEditKeepsPlaying() (no stop, no remix).
    void noteEditCommitted(bool keepsPlaying);

Q_SIGNALS:
    /// A new frame is to be shown (also re-emitted for stills after scrubbing or edits).
    void frameReady(const RenderedFramePtr& frame);
    /// The position changed (every frame during playback; unthrottled).
    void positionChanged(int64_t frame);
    void stateChanged(PlaybackEngine::State state);
    void rateChanged(double rate);
    void loopChanged(bool loop);
    void pingPongChanged(bool pingPong);
    /// The quality used for rendering changed (Auto mode switching, or the setting).
    void qualityChanged(Quality quality);
    /// proxiesInUse() changed (viewer "Proxy" indicator).
    void proxiesInUseChanged(bool inUse);
    /// meters() changed (throttled to kMeterIntervalMs; once more, silent, on stop).
    void metersUpdated();
    /// setBypassGrades() changed the state.
    void bypassGradesChanged(bool bypass);

private:
    void init(Options options);
    void onTick();
    void onTimelineChanged();
    void onPlayheadChanged(int64_t frame);
    /// Playing: the play range follows an edit of the timeline's end or the marks.
    void followRange();
    void startMotion(double rate, double fromFrame);
    void seekWhilePlaying(int64_t frame, bool writePlayhead);
    void resumeFromPark();
    void stopMotion();
    void startAudioClock(double fromFrame);
    void stopAudio();
    void applyShuttle(const ShuttleControl::Command& cmd);
    void updateParams(bool rerender);
    void requestStill(bool force);
    /// present() for a still: a nearby picture (RenderedFrame::exact() false) is shown only if it
    /// is closer to its position than the picture on screen.
    void presentStill(const RenderedFramePtr& frame);
    [[nodiscard]] bool showsEveryFrame() const { return m_behaviour.everyFrame && m_rate == 1.0; }
    /// Show every frame: the clock may not pass the next picture. Returns @p unwrapped, or the
    /// next picture's position when that one is late (the clock then waits there, silently).
    double holdForEveryFrame(double unwrapped, int64_t now);
    void present(const RenderedFramePtr& frame, int64_t key);
    void setPositionInternal(int64_t frame, bool writePlayhead);
    void writePlayhead();
    void ensureTicking();
    void updateAutoQuality(int64_t nowUs);
    /// Paused: prepares the decoders of the cuts after the playhead (spec 72.5).
    void prepareParked();
    void logStats(int64_t nowUs);
    void logStatsSummary();
    void updateMeters(int64_t nowUs, double heardFrame);
    void clearMeters();
    void setRateInternal(double rate);
    [[nodiscard]] double wrap(double unwrapped) const;
    [[nodiscard]] int64_t clampFrame(int64_t frame) const;
    [[nodiscard]] Rational fps() const;
    /// [start, end) of the active loop / play range in frames.
    void range(int64_t* start, int64_t* end) const;
    [[nodiscard]] bool loopActive() const;
    /// Paused with audio scrubbing on: plays a snippet from @p frame.
    void scrubAudio(int64_t frame);

    std::shared_ptr<Compositor> m_compositor;
    std::unique_ptr<AudioOutput> m_audio;
    std::unique_ptr<AudioRing> m_ring;
    /// Frame layout of the ring for the next start: stereo, or the device's 5.1 / 7.1.
    void setSpeakerLayout();
    std::unique_ptr<AudioFeeder> m_feeder;
    FrameScheduler m_scheduler;
    PlaybackClock m_clock;
    ShuttleControl m_shuttle;
    QTimer m_tick;
    QTimer m_shuttleTimer; ///< fires at ShuttleControl::holdDeadlineMs()
    QTimer m_parkedPrepare; ///< fires kParkedPrepareDelayMs after the last still was shown
    int64_t m_parkedPrepareFrame = -1; ///< where prepareParked() made its look-ahead
    QTimer m_scrubIdle; ///< stops the scrub sound (kScrubIdleMs after the last move)

    Timeline* m_timeline = nullptr;
    MediaPool* m_pool = nullptr;
    std::shared_ptr<const TimelineData> m_snapshot;
    std::shared_ptr<const MediaPathMap> m_media;
    std::shared_ptr<const MediaPathMap> m_audioOverride; ///< setSubstitutes()
    std::shared_ptr<const ProxyMap> m_proxies;
    std::shared_ptr<const RenderCacheView> m_renderCache;
    bool m_bypassGrades = false;
    bool m_dynamicZoomApplied = true; ///< setDynamicZoomApplied()
    struct CompView
    {
        const void* owner = nullptr;
        int priority = 0;
        quint64 clipId = 0, nodeId = 0;
        int transition = 0;
    };
    std::vector<CompView> m_compViews; ///< setCompositionView()
    struct CompAudio
    {
        const void* owner = nullptr;
        quint64 clipId = 0;
        bool enabled = true;
    };
    std::optional<CompAudio> m_compAudio; ///< setCompositionAudio()
    /// What of the composition decides the sound (to remix when it changes): active, enabled,
    /// solo, offset.
    using SoundKey = std::tuple<bool, bool, bool, double>;
    [[nodiscard]] SoundKey soundKey() const;
    SoundKey m_soundKey {};
    /// Gives the feeder the current soundTimeline() (and remixes the unheard ring when playing).
    void refreshSound(bool remix);
    bool m_proxiesInUse = false;
    QMetaObject::Connection m_timelineChanged, m_playheadChanged, m_poolChanged;

    double m_rate = 0.0;
    int64_t m_position = 0;
    bool m_loop = false;
    bool m_pingPong = false;
    bool m_pingReversed = false; ///< the engine turned the rate round at the end of the range
    const void* m_loopRangeOwner = nullptr;
    int64_t m_loopRangeStart = 0;
    int64_t m_loopRangeEnd = 0;
    bool m_customRange = false; ///< playing m_customStart..m_customEnd once (in-out / around)
    int64_t m_customStart = 0;
    int64_t m_customEnd = 0;
    int64_t m_returnTo = -1; ///< frame to go back to when the custom range finishes
    PlaybackBehaviour m_behaviour;
    int64_t m_rangeStart = 0; ///< range captured when motion started (loop / in-out)
    int64_t m_rangeEnd = 0;
    bool m_rangeLoop = false;
    bool m_muted = false;
    bool m_scrubActive = false; ///< the device plays scrub snippets
    float m_volume = 1.0f;
    bool m_settingPlayhead = false; ///< guards our own Timeline::setPlayhead calls
    int64_t m_lastPlayheadWriteUs = 0;
    int64_t m_audioStartUs = 0;
    // Show every frame (PlaybackBehaviour::everyFrame), see holdForEveryFrame().
    bool m_everySilent = false; ///< the sound is off because pictures came too late
    int64_t m_everyLateUs = 0; ///< when the last picture was late
    int64_t m_everySoundUs = 0; ///< when the sound last came back
    int m_everyCalmMs = 0; ///< time without a late picture before the sound comes back
    int64_t m_everyKey = INT64_MIN; ///< the picture waited for ...
    int64_t m_everyKeySinceUs = 0; ///< ... and since when
    int64_t m_lastPresentUs = 0;
    MeterFrame m_meterFrame; ///< meters(); sample -1 = silent
    bool m_loudnessPaused = false;
    int64_t m_lastMeterUs = 0;
    /// Last snapshot handed to the renderer: an edit that only changes the sound (mixer,
    /// automation, clip volume) keeps it, so fader moves never re-render or drop pictures.
    std::shared_ptr<const TimelineData> m_videoSnapshot;
    /// The timeline after the last committed edit (noteEditCommitted() compares against it, so
    /// the moves of a drag count once, when it ends).
    std::shared_ptr<const TimelineData> m_committed;
    int64_t m_motionStartUs = 0;

    bool m_parked = false; ///< playing, but held at a seek target (see seekWhilePlaying())
    bool m_resuming = false; ///< startMotion() called by resumeFromPark()
    bool m_parkShown = false; ///< the seek target is on screen
    int64_t m_parkTarget = 0;
    int64_t m_lastSeekUs = 0;

    /// Video pre-roll of a play from rest (first play after an import or a load): the clock
    /// and the sound wait until the start frame is on screen, at most kVideoPrerollMaxMs, so
    /// picture and sound start together instead of the picture catching up with dropped
    /// frames while the decoders open. 0 = not waiting; else the monotonicUs() deadline.
    int64_t m_prerollUntilUs = 0;
    double m_prerollFrom = 0.0; ///< start frame of the held play
    /// m_current shows older content (the pictures changed since it was rendered).
    bool m_currentStale = false;
    /// Starts the clock (the sound device, else the wall clock) at @p fromFrame.
    void startClock(double fromFrame, int64_t nowUs);

    RenderedFramePtr m_current;
    /// KK_NO_SEQUENTIAL_LOOKAHEAD: the old look-ahead rule, for comparisons.
    bool m_sequentialOff = qEnvironmentVariableIsSet("KK_NO_SEQUENTIAL_LOOKAHEAD");
    DisplayLag m_lag; ///< how far behind the clock the picture is presented (burst smoothing)
    int64_t m_lastShownKey = 0;
    bool m_hasShownKey = false;
    uint64_t m_lastSourceId = 0; ///< RenderedFrame::sourceId of the last frame shown (0 = none)
    bool m_wantDueFrame = false; ///< an edit changed the pictures: request the frame due first

    struct Client
    {
        QSize size;
        bool textures = false;
    };
    QHash<const void*, Client> m_clients;
    QualityMode m_qualityMode = QualityMode::Full;
    AutoQuality m_auto;
    Quality m_lastEmittedQuality = Quality::Full;
    bool m_logStats = true; ///< one stats line per second + one per play, kept for the session log
                            ///< (printed with KK_PLAYBACK_STATS=1)
    int64_t m_statsLogUs = 0;
    Stats m_statsAtLog;
    bool m_warnedDecodeBound = false; ///< the "limited by decoding" line was logged in this play
    media::DecodeCounters m_decodeAtLog; ///< decode counters at the last stats line
    media::DecodeCounters m_decodeAtPlay; ///< ... when the current play started
    bool m_playStatsActive = false; ///< a play (from rest) is being summarised
    Stats m_statsAtPlay; ///< stats() when the current play started
    double m_playStageSumAtStart[4] = {0, 0, 0, 0};
    int64_t m_playStageCountAtStart = 0;
    double m_statsPlayRate = 1.0; ///< rate of the play being summarised (last one if changed)

    Stats m_stats;
    double m_stageSum[4] = {0, 0, 0, 0}; ///< decode, upload, composite, output (ms)
    int64_t m_stageCount = 0;
    double m_winSum[4] = {0, 0, 0, 0}; ///< the same since the last stats log line
    int64_t m_winCount = 0;
};

} // namespace kk
