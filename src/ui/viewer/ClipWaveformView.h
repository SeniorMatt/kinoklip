// SPDX-License-Identifier: GPL-3.0-or-later
// ClipWaveformView — the audio waveform of the clip loaded in the Clip Monitor (source viewer),
// drawn across the picture area with the playhead and the In / Out marks over it.
#pragma once

#include "core/Rational.h"

#include <QString>
#include <QVector>
#include <QWidget>

#include <cstdint>
#include <memory>

namespace kk::media {
struct WaveformData;
}

namespace kk {

/// Overlay of the source viewer's picture (GitHub issue 58).
///
/// Shows the waveform of the file's audio from the shared media::MediaCache waveform cache
/// (the one the timeline draws): one lane per channel like Resolve (a stereo stream is two
/// lanes, a mono stream one, every further audio stream of the file adds its lanes below).
/// The visible part follows ScrubBar::viewChanged(), so zooming the jog bar zooms the
/// waveform. Draws the marked In..Out range as a tinted band with brackets and the playhead
/// as a line; both use the same horizontal inset as the ScrubBar, so they line up with it.
///
/// With overlay() the waveform is drawn translucent over a video picture (Resolve's
/// "show audio waveform on video clips" option); without it the view paints its own background
/// (audio-only clips).
///
/// Never takes mouse input (the picture below keeps its drag and context menu).
///
/// Thread-safety: GUI thread only.
class ClipWaveformView : public QWidget
{
    Q_OBJECT
public:
    explicit ClipWaveformView(QWidget* parent = nullptr);

    /// Shows the audio of @p path. @p streamChannels holds the channel count of every audio
    /// stream of the file (one entry for a single-stream file). An empty @p path clears.
    void setSource(const QString& path, const QVector<int>& streamChannels);
    /// Number of frames of the clip and its frame rate (marks, position and the view are in
    /// frames of this rate).
    void setTimeline(int64_t durationFrames, Rational fps);
    /// Media time shown at frame 0 (a subclip starts inside its file).
    void setStartUs(int64_t us) { m_startUs = us; update(); }
    /// Marks in frames (-1 = unset; out exclusive).
    void setMarks(int64_t in, int64_t out);
    void setPosition(int64_t frame);
    /// The part of the clip shown: frames [first, first + frames) (frames <= 0 = all).
    void setViewRange(int64_t first, int64_t frames);
    /// The part shown (frames; 0 frames = the whole clip).
    [[nodiscard]] int64_t viewFirst() const { return m_viewFirst; }
    [[nodiscard]] int64_t viewFrames() const { return m_viewFrames; }
    /// Translucent over a video picture instead of an opaque background.
    void setOverlay(bool overlay);
    [[nodiscard]] bool overlay() const { return m_overlay; }

    /// Lanes drawn (0 without a source).
    [[nodiscard]] int laneCount() const;
    /// The waveform data has arrived from the cache (it is computed in the background: the
    /// lanes show a flat line until then).
    [[nodiscard]] bool hasWaveform() const;
    /// Horizontal inset of the drawing, equal to the ScrubBar's track inset.
    static constexpr int kSideMargin = 8;

protected:
    void paintEvent(QPaintEvent* event) override;

private:
    struct Lane
    {
        QString path; ///< the cache key of the stream's waveform
        int channel = 0; ///< 0 = left (or the only channel), 1 = right
    };
    [[nodiscard]] double xOf(int64_t frame) const;

    QString m_path;
    QVector<Lane> m_lanes;
    int64_t m_startUs = 0;
    int64_t m_duration = 0;
    Rational m_fps {25, 1};
    int64_t m_in = -1;
    int64_t m_out = -1;
    int64_t m_position = 0;
    int64_t m_viewFirst = 0;
    int64_t m_viewFrames = 0;
    bool m_overlay = false;
};

} // namespace kk
