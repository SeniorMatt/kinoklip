// SPDX-License-Identifier: GPL-3.0-or-later
// TimelinePainter — draws the whole timeline view (ruler, headers, clips, overlays) for one
// paint event. Separated from the widget so that drawing has no input/state-machine logic.
#pragma once

#include "core/SelectionModel.h"
#include "core/TimelineData.h"
#include "ui/timeline/DragInfo.h"
#include "ui/timeline/TimelineLayout.h"
#include "ui/timeline/TimelineMedia.h"

#include <QColor>
#include <QElapsedTimer>
#include <QFont>
#include <QFontMetrics>
#include <QHash>
#include <QImage>
#include <QLineF>
#include <QPixmap>
#include <QRect>
#include <QRegion>
#include <QStaticText>
#include <QSet>
#include <QString>

#include <cstdint>
#include <functional>
#include <optional>
#include <vector>

class QPainter;
class QPalette;

namespace kk {

struct MediaItem;
class TimelineAnimator;

class MediaPool;

/// A clip that would be created by a drop or drag (drawn translucent).
struct TimelineGhost
{
    int row = -1; ///< -1: a track the drop will create, drawn in @c band
    QRect band;
    int64_t start = 0;
    int64_t duration = 0;
    QString name;
};

/// Transient things drawn on top of the timeline (owned by the widget's input state machine).
struct TimelineOverlay
{
    std::optional<int64_t> snapFrame; ///< snap indicator line
    QRect rubberBand; ///< selection rectangle (view coordinates), empty = none
    std::optional<int64_t> bladeFrame; ///< blade tool hover line
    int bladeRow = -1;
    std::vector<TimelineGhost> ghosts; ///< drop preview
    quint64 dropClip = 0; ///< clip highlighted as an effect drop target
    int dropTransitionRow = -1; ///< transition drop preview: row and frame range
    int64_t dropTransitionFrom = 0;
    int64_t dropTransitionTo = 0;
    DragInfoLabel dragInfo; ///< offset label next to the pointer while moving / trimming
};

/// Everything a paint needs, gathered by the widget (all pointers non-owning, non-null except
/// mediaPool).
/// One range of the render cache status bar on the ruler (Resolve: red = needs caching,
/// blue = cached).
struct CacheBarRange
{
    int64_t start = 0;
    int64_t end = 0; ///< exclusive
    bool cached = false;
};

/// The voice-over state the audio track headers show (spec 75), filled by the widget.
struct VoiceOverPaint
{
    bool present = false; ///< a voice-over controller exists (else the arm button is inert)
    bool available = false; ///< a microphone can be used (else the arm button is greyed out)
    std::vector<quint64> armedTracks; ///< TrackData::id of the armed tracks
    bool recording = false; ///< count-in or recording under way
    float peak = 0.0f; ///< input level 0..1 linear
    bool clipped = false;
};

/// What video clips show below their name band (Timeline View Options, spec 12.11).
enum class ClipThumbnails {
    Filmstrip, ///< a thumbnail every tile width across the clip (default)
    HeadTail, ///< the first frame at the clip start and the last frame at its end
    None, ///< no pictures: name band and clip colour only (fastest)
};

/// What Vim mode draws (VimTimelineHost): the cursor track and the VISUAL selection.
struct VimPaint
{
    bool cursor = false;
    TrackRef cursorTrack;
    int visual = 0; ///< 0 none, 1 frames on one track, 2 whole clips, 3 block across tracks
    int64_t frameFrom = 0; ///< inclusive
    int64_t frameTo = 0; ///< inclusive
    TrackRef trackFrom;
    TrackRef trackTo;
};

/// Frame ranges drawn red over clips, per clip id (Ripple Delete Silence: the silent areas that
/// will be cut).
using SilenceHighlight = QHash<quint64, std::vector<std::pair<int64_t, int64_t>>>;

/// Where a clip was when its silent areas were planned, so the red marks move with it while it
/// is dragged (issue 50).
struct SilenceAnchor
{
    int64_t start = 0;
    int64_t sourceInUs = 0;
    friend bool operator==(const SilenceAnchor&, const SilenceAnchor&) = default;
};
using SilenceAnchors = QHash<quint64, SilenceAnchor>;

/// Frames the marks planned at @p anchor have moved with @p clip: a move carries them along, a
/// trimmed head leaves them on their sound, a slip moves them the other way.
[[nodiscard]] int64_t silenceShift(const ClipData& clip, const SilenceAnchor& anchor, Rational fps);

struct TimelinePaintInput
{
    /// Only this part of the view is painted (empty = all of it); what is outside is skipped,
    /// not just clipped.
    QRegion dirty;
    /// Off when the caller paints the playhead itself over a kept picture.
    bool playheadLine = true;
    const TimelineData* data = nullptr;
    const TimelineLayout* layout = nullptr;
    const QSet<quint64>* selected = nullptr;
    const TimelineOverlay* overlay = nullptr;
    const MediaPool* mediaPool = nullptr;
    int64_t playhead = 0;
    /// The big playhead timecode in the ruler's top-left corner (off on the Audio page, whose
    /// transport row shows it).
    bool cornerTimecode = true;
    int targetVideo = -1;
    int targetAudio = -1;
    bool hasFocus = false;
    /// Selected edit point (spec 7.6): the clip whose tail and/or the clip whose head is
    /// selected (both = a roll); 0 = that side not selected.
    quint64 editTailClip = 0;
    quint64 editHeadClip = 0;
    /// The other selected edit points (spec 104.1): (tail clip, head clip) as above.
    QVector<std::pair<quint64, quint64>> moreEdits;
    /// Selected gap (spec 10.5): row and frame range; row -1 = none.
    int gapRow = -1;
    int64_t gapStart = 0;
    int64_t gapEnd = 0;
    /// Selected transition (spec 13.10); clipId 0 = none.
    TransitionRef transition;
    /// Render cache status (Playback > Render Cache); null / empty = no bar.
    const QVector<CacheBarRange>* cache = nullptr;
    /// Clips showing their retime controls (Ctrl+R); nullptr = none.
    const QSet<quint64>* retimeShown = nullptr;
    /// Audio clips showing their warp points (Elastic Wave, spec 386); nullptr = none.
    const QSet<quint64>* elasticShown = nullptr;
    /// Remixed songs in remix mode (their end has a grip); nullptr = none.
    const QSet<quint64>* remixModes = nullptr;
    /// The attacks of a clip's sound as clip-local frames, drawn as ticks in Elastic Wave.
    const std::function<std::vector<double>(const ClipData&)>* transients = nullptr;
    /// Clip under the mouse (its fade handles are shown); 0 = none.
    quint64 hoverClip = 0;
    /// Selected keyframes (volume keys on the level lines are drawn selected); may be null.
    const QVector<KeyframeRef>* selectedKeys = nullptr;
    /// Timelines of the project by uid (multicam clips show their active angle's name);
    /// nullptr = plain clip names.
    const std::function<const TimelineData*(quint64)>* timelines = nullptr;
    /// Audio page header meters: dBFS (left, right) of an audio track by id; nullptr = none.
    const std::function<std::pair<float, float>(quint64)>* headerMeter = nullptr;
    /// Voice-over arm buttons and the input level of the armed track's header.
    VoiceOverPaint voiceOver;
    /// Audio tracks whose automation lane is open (spec 139; the header button is lit).
    const QSet<quint64>* automationOpen = nullptr;
    /// Running display animations (TimelineAnimator.h): clips are drawn at their tweened
    /// rects, plus ghosts, flashes, the playhead glide and the snap fade. nullptr (animations
    /// off or idle) = everything is drawn exactly at the model.
    const TimelineAnimator* anim = nullptr;
    /// Video clip pictures (Timeline View Options).
    ClipThumbnails thumbnails = ClipThumbnails::Filmstrip;
    /// Audio clips draw their waveform (Timeline View Options); off = clip colour only.
    bool waveforms = true;
    /// Video clips show their prominent colours over time in a thin strip (View Options).
    bool colorStrip = false;
    /// Waveforms are coloured by pitch: bass, mids, highs (View Options).
    bool pitchColors = false;
    /// Media and nested clips show their source in timecode after the name (Timeline View
    /// Options > Show Source Timecode, spec 12.14); off by default like Resolve.
    bool sourceTimecode = false;
    /// Vim mode: the cursor track and the VISUAL selection.
    VimPaint vim;
    QVector<int64_t> selectedMarkers; ///< frames of the outlined ruler markers
    /// Silent areas shown red over the clips while Ripple Delete Silence is open; may be null.
    const SilenceHighlight* silence = nullptr;
    const SilenceAnchors* silenceAnchors = nullptr;
};

/// Where a paint's time goes, for test_timelinespeed. Nothing is timed without one.
struct TimelinePaintStats
{
    enum Part { Background, Body, Thumbnails, Waveform, Text, Badges, Headers, Ruler, Overlays, Count };
    qint64 ns[Count] = {};
    int paints = 0;
    QElapsedTimer timer;
    Part part = Background;
    /// Charges the time since the last call to the part it named.
    void enter(Part next)
    {
        ns[part] += timer.nsecsElapsed();
        timer.start();
        part = next;
    }
};

/// Draws the timeline. Keeps per-widget caches (elided clip names, icon pixmaps, waveform and
/// line buffers) so that steady-state painting does not allocate beyond QPainter itself.
///
/// Performance: only clips overlapping the visible frame range are visited (two binary
/// searches per track, TimelineLayout::clipRange()); sub-pixel clips are drawn as a single
/// fillRect; text, thumbnails and waveforms are only drawn when the clip is wide enough.
/// Thread-safety: GUI thread only.
class TimelinePainter
{
public:
    TimelinePainter();

    /// Sets the providers for thumbnails and waveforms (null = placeholders only).
    void setThumbnailProvider(ThumbnailProvider provider) { m_thumbnails = std::move(provider); }
    void setWaveformProvider(WaveformProvider provider) { m_waveforms = std::move(provider); }
    void setWaveBandsProvider(WaveBandsProvider provider) { m_bands = std::move(provider); }
    void setColorStripProvider(ColorStripProvider provider) { m_colors = std::move(provider); }

    /// Where the "fx" badge of a clip with effects is drawn: @p clipRect from
    /// TimelineLayout::clipRect(), @p viewRight the right edge of the view (the badge sticks to
    /// the visible right end of the clip). Empty if the clip is too narrow to show it.
    [[nodiscard]] static QRectF fxBadgeRect(const QRectF& clipRect, double viewRight);
    /// Where the node badge of a clip with a composition (Compositing page) is drawn: left of
    /// the fx badge when the clip also has effects (@p hasFx), else in its place. Empty if the
    /// clip is too narrow.
    [[nodiscard]] static QRectF compBadgeRect(const QRectF& clipRect, double viewRight, bool hasFx);

    /// Updates fonts and colours (call on palette/font change).
    void setStyle(const QPalette& palette, const QFont& font);

    void setStats(TimelinePaintStats* stats) { m_stats = stats; }

    /// Paints the whole view.
    void paint(QPainter& p, const TimelinePaintInput& in);
    /// Only the playhead (over a picture painted with playheadLine off).
    void paintPlayhead(QPainter& p, const TimelinePaintInput& in);
    /// Drops the per-clip caches (another project).
    void clearCaches() { m_names.clear(); }

    /// Body colour of a clip (label colour, or a colour by clip kind and track type).
    [[nodiscard]] static QColor clipColor(const ClipData& clip, TrackType type);
    /// Body colour as drawn: the clip's own label, else the clip colour of its media pool
    /// item @p item (may be null), else the colour by kind and track type.
    [[nodiscard]] static QColor clipColor(
        const ClipData& clip, TrackType type, const MediaItem* item);

    [[nodiscard]] const WaveformProvider& waveforms() const { return m_waveforms; }
    /// Media path (or nested-preview pseudo path) of @p clip for the thumbnail / waveform
    /// providers.
    [[nodiscard]] static QString clipPreviewPath(const ClipData& clip, const MediaItem* item);

private:
    void paintTrackArea(QPainter& p, const TimelinePaintInput& in);
    void paintDivider(QPainter& p, const QRect& r);
    void paintRow(QPainter& p, const TimelinePaintInput& in, int row);
    void paintClip(QPainter& p, const TimelinePaintInput& in, int row, const TrackData& track,
        const ClipData& clip);
    /// paintClip() with the animation opacity of @p clip applied (in.anim set).
    void paintAnimatedClip(QPainter& p, const TimelinePaintInput& in, int row,
        const TrackData& track, const ClipData& clip);
    /// Ghosts of removed clips of track @p track (in.anim set).
    void paintGhosts(QPainter& p, const TimelinePaintInput& in, TrackRef track);
    /// Blade / trim flashes (in.anim set).
    void paintAnimationOverlays(QPainter& p, const TimelinePaintInput& in);
    /// @p rect (a model clip rect) as drawn: the animator's tweened rect when one runs.
    [[nodiscard]] static QRectF shownRect(
        const TimelinePaintInput& in, quint64 clipId, QRectF rect);
    void paintThumbnails(QPainter& p, const TimelinePaintInput& in, const ClipData& clip,
        const QRectF& content, const QRectF& visible);
    void paintColorStrip(QPainter& p, const TimelinePaintInput& in, const ClipData& clip,
        const QRectF& clipRect, const QRectF& strip);
    void paintWaveform(QPainter& p, const TimelinePaintInput& in, const ClipData& clip,
        const QRectF& content, const QRectF& visible, const QColor& color);
    /// The audio level line with its keys (LevelLines.h); @p clipRect = the whole clip.
    void paintVolumeLine(QPainter& p, const TimelinePaintInput& in, const ClipData& clip,
        const QRectF& clipRect, const QRectF& visible);
    /// The fade wedges and, on the hovered clip, the fade handles.
    void paintFades(QPainter& p, const TimelinePaintInput& in, const ClipData& clip,
        const QRectF& clipRect, const QRectF& visible);
    /// The parts strip of a piece of a remixed song.
    void paintRemix(QPainter& p, const TimelinePaintInput& in, const ClipData& clip,
        const QRectF& rect, const QRectF& visible);
    /// Warp points and attack ticks of a clip in Elastic Wave.
    void paintElastic(QPainter& p, const TimelinePaintInput& in, const ClipData& clip,
        const QRectF& rect, const QRectF& visible);
    /// The speed bar, speed points and handles of a clip with retime controls (RetimeBar.h).
    void paintRetime(QPainter& p, const TimelinePaintInput& in, const ClipData& clip,
        const QRectF& rect, const QRectF& visible);
    void paintKeyframes(
        QPainter& p, const TimelinePaintInput& in, const ClipData& clip, const QRectF& rect);
    void paintTransitions(QPainter& p, const TimelinePaintInput& in, int row,
        const TrackData& track, size_t first, size_t last);
    void paintTransitionBlock(QPainter& p, const QRectF& r, bool in, bool selected = false);
    void paintHeaders(QPainter& p, const TimelinePaintInput& in);
    void paintRuler(QPainter& p, const TimelinePaintInput& in);
    void paintOverlays(QPainter& p, const TimelinePaintInput& in);
    void paintVim(QPainter& p, const TimelinePaintInput& in);
    /// Name band text of @p clip: its name, or for a multicam segment the active angle
    /// (number, name) and the name (cached per clip).
    [[nodiscard]] const QString& clipLabel(const TimelinePaintInput& in, const ClipData& clip);
    /// @p text (the clip's label) elided to @p width px (cached per clip).
    /// Cached source in timecode of @p clip ("01:00:02:00"; empty for generated clips).
    [[nodiscard]] const QString& sourceTimecodeText(
        const TimelinePaintInput& in, const ClipData& clip);
    /// Width of the name last returned by elidedName() / of the source timecode text; the
    /// text is shaped once when it changes, not once per clip per paint (spec 195).
    [[nodiscard]] int elidedNameWidth(const ClipData& clip) const;
    [[nodiscard]] int sourceTimecodeWidth(const ClipData& clip) const;
    /// Whether anything in @p r has to be painted.
    [[nodiscard]] bool wants(const QRectF& r) const
    {
        return m_dirty.intersects(r.toAlignedRect());
    }
    void clipTo(QPainter& p, const QRect& r) const;
    /// Draws @p draw (inside @p bounds, under the full paint's @p clip) so that a partial
    /// repaint gets the pixels of a full one: Qt steps through scaled pictures and slanted
    /// lines from where the clip cuts them, so a dirty rectangle through one would move them.
    /// @p lines: the view's edge must not cut them either, since a kept picture of them
    /// scrolls into the view.
    void drawUncut(QPainter& p, const QRectF& bounds, const QRectF& clip,
        const std::function<void(QPainter&)>& draw, bool lines = false);
    /// @p text with its baseline at @p pos, shaped once and kept in @p cache.
    void drawCached(QPainter& p, QPointF pos, const QString& text, QStaticText& cache);
    [[nodiscard]] const QString& elidedName(const ClipData& clip, const QString& text, int width);
    [[nodiscard]] QString mediaPath(const TimelinePaintInput& in, const QString& mediaId) const;

    void enter(TimelinePaintStats::Part part)
    {
        if (m_stats)
            m_stats->enter(part);
    }

    ThumbnailProvider m_thumbnails;
    WaveformProvider m_waveforms;
    WaveBandsProvider m_bands;
    ColorStripProvider m_colors;
    std::vector<float> m_bandLow, m_bandMid, m_bandHigh;
    QImage m_stripRow; ///< one line of the colour strip, reused
    TimelinePaintStats* m_stats = nullptr;

    // Style
    QFont m_font;
    QFont m_smallFont;
    QFont m_boldFont;
    int m_fontAscent = 10;
    int m_headerWidth = timelinemetrics::defaultHeaderWidth(); ///< the painted view's header column
    QFontMetrics m_smallFm {QFont()}; ///< of m_smallFont, made once per style (not per clip)
    QColor m_base, m_window, m_text, m_textDim, m_accent, m_lane, m_laneAlt, m_line, m_timecode;
    QColor m_hline, m_rowLine, m_laneFlank, m_dividerEdge, m_dividerBody, m_rulerLine;
    bool m_r21 = false; ///< the Resolve look: R21 lines, rims, ruler and header cells
    QPixmap m_iconLock, m_iconUnlock;
    QColor m_glyphOff;
    double m_offOpacity = 0.4;

    // Caches / scratch buffers reused across paints.
    struct NameCache
    {
        QString name;
        int width = -1;
        QString elided;
        int elidedW = 0; ///< advance of `elided` in m_smallFont (shaped once, with the text)
        QStaticText elidedShaped;
        /// Duration text drawn after the name, its advance and what made it.
        int64_t durFrames = -1;
        int durFps = 0;
        QString dur;
        QStaticText durShaped;
        int durW = 0;
        /// Multicam clips: the label "<n> <angle name> - <clip name>" and what it was made
        /// from (angle, multicam timeline data), rebuilt when either changes.
        int angle = -2;
        const TimelineData* multicam = nullptr;
        QString label;
        /// Source timecode text and the source time / timecode start it was made from.
        int64_t tcSourceUs = -1;
        int64_t tcStartUs = -1;
        QString tc;
        int tcW = 0; ///< advance of `tc`
    };
    QHash<quint64, NameCache> m_names;
    std::vector<float> m_peaks;
    std::vector<float> m_rms;
    std::vector<QLineF> m_lines;
    std::vector<int64_t> m_marks;
    QRegion m_dirty;
    std::vector<std::pair<int, int>> m_spans; ///< dirty stretches of the row being painted
    std::vector<std::pair<size_t, size_t>> m_ranges; ///< clips painted in it
    QImage m_tile; ///< scratch for drawUncut()
    bool m_partial = false; ///< only a part of the view is painted
    QSize m_viewSize;
};

} // namespace kk
