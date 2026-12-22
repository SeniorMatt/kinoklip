// SPDX-License-Identifier: GPL-3.0-or-later
// CompTransport — the Compositing page's time ruler and transport over the open clip's frames.
#pragma once

#include <QPointer>
#include <QWidget>

#include <cstdint>

class QLabel;
class QToolButton;

namespace kk {

struct AppContext;
class CompSession;

/// Ruler over the comp frames (0 .. clip duration - 1) with the playhead and the keyframe
/// ticks of the current node; click or drag to seek.
///
/// Thread-safety: GUI thread only.
class CompTimeRuler : public QWidget
{
    Q_OBJECT
public:
    explicit CompTimeRuler(CompSession* session, QWidget* parent = nullptr);

    /// Widget x of comp frame @p frame.
    [[nodiscard]] double xForFrame(int64_t frame) const;
    /// Comp frame at widget x @p x (clamped).
    [[nodiscard]] int64_t frameAt(double x) const;
    /// Comp frames of the current node's keyframes (sorted, unique).
    [[nodiscard]] QVector<int64_t> keyFrames() const;
    [[nodiscard]] QSize sizeHint() const override;

protected:
    void paintEvent(QPaintEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;

private:
    QPointer<CompSession> m_session;
};

/// What playback does at the end of the clip range (the Loop button cycles them).
enum class CompLoopMode { Loop, PingPong, Once };

/// Play / stop, the ruler, and the comp frame with the timeline timecode. Play runs the
/// program PlaybackEngine over the clip's range of the timeline and loops back to the clip's
/// first frame at its end (the composition's render range); stop pauses.
///
/// Thread-safety: GUI thread only.
class CompTransport : public QWidget
{
    Q_OBJECT
public:
    CompTransport(AppContext& ctx, CompSession* session, QWidget* parent = nullptr);
    ~CompTransport() override;

    [[nodiscard]] CompTimeRuler* ruler() const { return m_ruler; }
    /// "Frame 12 / 01:00:00:12" (tests).
    [[nodiscard]] QString positionText() const;
    /// Plays the clip range from the playhead (from the clip start if outside).
    void play();
    /// Plays the clip range backwards from the playhead (from the clip end if at the start).
    void playReverse();
    /// Pauses.
    void stop();
    /// Loop (back to the first frame), Ping-pong (reverse at both ends) or Once (stop at the
    /// last frame). Shared with the Playback menu: Loop and Ping Pong are the "transport.loop"
    /// and "transport.ping_pong" actions, Once is both off; the engine plays the clip range.
    [[nodiscard]] CompLoopMode loopMode() const { return m_loop; }
    void setLoopMode(CompLoopMode mode);
    /// Loop -> Ping-pong -> Once -> Loop (the button).
    void cycleLoopMode();
    /// True while the transport plays the clip range.
    [[nodiscard]] bool isPlaying() const;
    /// The Audio button (Resolve's Fusion page toolbar): sound on or off while the Compositing
    /// page plays (settings key compositing/audio, default on). The Edit page is not affected.
    [[nodiscard]] bool audioOn() const { return m_audioOn; }
    void setAudioOn(bool on);
    [[nodiscard]] QToolButton* audioButton() const { return m_audioButton; }

protected:
    void showEvent(QShowEvent* event) override;
    void hideEvent(QHideEvent* event) override;

private:
    void updatePosition();
    /// Tells the engine which clip's sound the page plays (only while the page is shown).
    void applyAudio();
    /// Gives the engine the clip range to loop / ping-pong in (only while the page is shown).
    void applyLoopRange();
    /// Shows the mode the shared actions are in.
    void syncLoopMode();
    void onEnginePosition(int64_t frame);

    AppContext& m_ctx;
    QPointer<CompSession> m_session;
    CompTimeRuler* m_ruler = nullptr;
    QToolButton* m_play = nullptr;
    QToolButton* m_reverse = nullptr; ///< Resolve look only
    QToolButton* m_stop = nullptr;
    QToolButton* m_audioButton = nullptr;
    bool m_audioOn = true;
    QToolButton* m_loopButton = nullptr;
    CompLoopMode m_loop = CompLoopMode::Once;
    QLabel* m_position = nullptr; ///< hidden: the full "Frame n / timecode" text
    QLabel* m_frameField = nullptr;
    QLabel* m_startField = nullptr;
    QLabel* m_endField = nullptr;
};

} // namespace kk
