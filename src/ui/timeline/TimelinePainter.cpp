// SPDX-License-Identifier: GPL-3.0-or-later
// TimelinePainter implementation. Hot loop: paintRow()/paintClip() for every visible clip.
// Rules for the hot loop: no QString formatting (names come from an elide cache), no
// QPainterPath, no per-clip heap allocations (scratch buffers are members), cheap fillRect for
// everything that can be a rectangle.
#include "ui/timeline/BoringDetector.h"
#include "ui/timeline/TimelinePainter.h"

#include "core/ClipColors.h"
#include "core/EditOps.h"
#include "core/KeyframeOps.h"
#include "core/LevelOps.h"
#include "core/MediaPool.h"
#include "core/Multicam.h"
#include "core/ParamKeys.h"
#include "core/Retime.h"
#include "media/WaveformData.h"
#include "ui/common/Icons.h"
#include "ui/common/SchemeColors.h"
#include "ui/common/SourceTimecode.h"
#include "ui/common/StyleTokens.h"
#include "ui/common/TimecodeFormat.h"
#include "ui/common/UiFonts.h"
#include "ui/timeline/LevelLines.h"
#include "ui/timeline/NestedPreview.h"
#include "ui/timeline/RetimeBar.h"
#include "ui/timeline/TimelineAnimator.h"

#include <QCoreApplication>
#include <QFontMetrics>
#include <QPainter>
#include <QPainterPath>
#include <QPalette>
#include <QPolygonF>

#include <algorithm>
#include <cmath>

namespace kk {

using namespace timelinemetrics;

namespace {

// ---- Colours ----
// Every colour comes from the active colour scheme (SchemeColors: clip and track colours from
// the scheme's link / positive / visited roles, states from neutral / negative, lanes and
// ruler from the backgrounds). Fixed exceptions: the user's clip colour labels, flag and
// marker colours (project data) and solid clips' own colour.
const SchemeColors& sc()
{
    return schemeColors();
}

double bandHeightPx() { return levellines::nameBand(); } ///< clip title band (name, fx badge)
constexpr int kMinBandRow = levellines::kMinBandRow; ///< lower rows show only the band
constexpr int kMajorTickSpacingPx = 128; ///< aim for labelled ruler ticks this far apart
constexpr double kFlagMark = 6; ///< px, flag squares in a clip's name band
constexpr int kSourceTcGap = 10; ///< px between a clip name and its source timecode
constexpr int kMinMinorTickPx = 7;
constexpr int kIconSize = 14;

QString qtr(const char* text)
{
    return QCoreApplication::translate("kk::TimelinePainter", text);
}

/// Major ruler step in frames: the smallest "nice" step at least kMajorTickSpacingPx wide.
int64_t majorTickFrames(double ppf, int fpsInt)
{
    static const int kFrameSteps[] = {1, 2, 5, 10};
    static const int kSecondSteps[]
        = {1, 2, 5, 10, 15, 30, 60, 120, 300, 600, 900, 1800, 3600, 7200, 14400};
    for (int s : kFrameSteps) {
        if (s < fpsInt && s * ppf >= kMajorTickSpacingPx)
            return s;
    }
    for (int s : kSecondSteps) {
        if (int64_t(s) * fpsInt * ppf >= kMajorTickSpacingPx)
            return int64_t(s) * fpsInt;
    }
    return int64_t(14400) * fpsInt;
}

/// Largest subdivision of @p major whose ticks are at least kMinMinorTickPx apart (0 = none).
int64_t minorTickFrames(int64_t major, double ppf)
{
    for (int d : {10, 6, 5, 4, 2}) {
        if (major % d == 0 && (major / d) * ppf >= kMinMinorTickPx)
            return major / d;
    }
    return 0;
}

void drawDiamond(QPainter& p, QPointF c, double r)
{
    const QPointF pts[4]
        = {{c.x(), c.y() - r}, {c.x() + r, c.y()}, {c.x(), c.y() + r}, {c.x() - r, c.y()}};
    p.drawConvexPolygon(pts, 4);
}

} // namespace

TimelinePainter::TimelinePainter()
{
    m_lines.reserve(4096);
    m_peaks.reserve(4096);
}

void TimelinePainter::setStyle(const QPalette& pal, const QFont& font)
{
    m_font = font;
    m_smallFont = uifonts::font(uifonts::Role::Small, font);
    m_boldFont = uifonts::font(uifonts::Role::Emphasis, font);
    m_smallFm = QFontMetrics(m_smallFont);
    m_fontAscent = m_smallFm.ascent();
    m_base = pal.color(QPalette::Base);
    m_window = pal.color(QPalette::Window);
    m_text = pal.color(QPalette::WindowText);
    m_textDim = pal.color(QPalette::PlaceholderText);
    // Focus colour, not Highlight: in/out ranges, drop targets and rubber bands must stand
    // out, and some schemes (Kinoklip) have a neutral grey selection background.
    m_accent = sc().focus;
    m_lane = sc().lane;
    m_laneAlt = sc().laneAlt;
    m_line = pal.color(QPalette::Dark);
    // R21 line colours, derived from the window colour (flat #28282e in the Kinoklip scheme).
    m_hline = m_window.darker(400); // lines between track headers
    m_dividerEdge = m_hline;
    m_dividerBody = m_window.lighter(145);
    m_rowLine = m_lane.lighter(115); // light line at the top of a lane
    m_laneFlank = m_lane.darker(112); // dark line on both sides of it
    m_rulerLine = m_window.darker(110);
    m_timecode = sc().timecode;
    m_names.clear();
    // Header icons are pre-rendered once per palette (the paint loop only blits pixmaps);
    // re-rendering here picks up the new colours after a colour scheme switch.
    auto pix = [](const char* name) { return kk::icon(QLatin1String(name)).pixmap(kIconSize); };
    m_iconLock = pix("lock");
    m_iconUnlock = pix("unlock");
    // Off glyphs sit half way (in contrast) between the header and the text, so "off" is as far
    // from "on" as from the background in every scheme.
    m_glyphOff = dimmedGlyph(m_window, m_text);
    const double range = m_text.lightnessF() - m_window.lightnessF();
    m_offOpacity = std::abs(range) < 0.01 ? 0.5 : std::clamp((m_glyphOff.lightnessF() - m_window.lightnessF()) / range, 0.2, 0.8);
}

QColor TimelinePainter::clipColor(const ClipData& clip, TrackType type)
{
    if (clip.label.isValid())
        return clip.label;
    switch (clip.kind) {
    case ClipKind::Title:
        return sc().titleClip;
    case ClipKind::Solid:
        return sc().solidClip;
    case ClipKind::Nested:
        return type == TrackType::Video ? sc().nestedClip : sc().nestedAudioClip;
    case ClipKind::Adjustment:
        return sc().adjustmentClip;
    case ClipKind::Generator:
        return sc().generatorClip;
    case ClipKind::Subtitle:
        return sc().subtitleClip;
    case ClipKind::Media:
        break;
    }
    return type == TrackType::Video ? sc().videoClip : sc().audioClip;
}

QColor TimelinePainter::clipColor(const ClipData& clip, TrackType type, const MediaItem* item)
{
    if (!clip.label.isValid() && item) {
        if (const QColor c = clipColorValue(item->clipColor); c.isValid())
            return c;
    }
    return clipColor(clip, type);
}

const QString& TimelinePainter::clipLabel(const TimelinePaintInput& in, const ClipData& clip)
{
    // A multicam segment shows its active angle (number and name) before the clip name.
    if (clip.kind != ClipKind::Nested || clip.multicamAngle < 0 || !in.timelines)
        return clip.name;
    const TimelineData* mc = (*in.timelines)(clip.nestedUid);
    if (!mc || !mc->multicam)
        return clip.name;
    NameCache& entry = m_names[clip.id];
    if (entry.angle != clip.multicamAngle || entry.multicam != mc || entry.name != clip.name
        || entry.label.isEmpty()) {
        entry.angle = clip.multicamAngle;
        entry.multicam = mc;
        entry.label = QStringLiteral("%1  %2 - %3")
                          .arg(clip.multicamAngle + 1)
                          .arg(multicam::angleName(*mc, clip.multicamAngle), clip.name);
        entry.width = -1; // re-elide
    }
    return entry.label;
}

const QString& TimelinePainter::elidedName(const ClipData& clip, const QString& text, int width)
{
    NameCache& entry = m_names[clip.id];
    if (entry.width != width || entry.name != clip.name) {
        entry.name = clip.name;
        entry.width = width;
        entry.elided = m_smallFm.elidedText(text, Qt::ElideRight, width);
        entry.elidedW = m_smallFm.horizontalAdvance(entry.elided);
    }
    return entry.elided;
}

int TimelinePainter::elidedNameWidth(const ClipData& clip) const
{
    const auto it = m_names.constFind(clip.id);
    return it == m_names.constEnd() ? 0 : it->elidedW;
}

int TimelinePainter::sourceTimecodeWidth(const ClipData& clip) const
{
    const auto it = m_names.constFind(clip.id);
    return it == m_names.constEnd() ? 0 : it->tcW;
}

void TimelinePainter::clipTo(QPainter& p, const QRect& r) const
{
    p.setClipRegion(m_dirty.intersected(r));
}

void TimelinePainter::drawCached(QPainter& p, QPointF pos, const QString& text, QStaticText& cache)
{
    // Kept shaping pays off from the second paint of the same text; while zooming every
    // step elides anew, so a new text is drawn directly.
    if (cache.text() != text) {
        cache.setText(text);
        cache.setTextFormat(Qt::PlainText);
        cache.setPerformanceHint(QStaticText::AggressiveCaching);
        p.drawText(pos, text);
        return;
    }
    p.drawStaticText(QPointF(pos.x(), pos.y() - m_fontAscent), cache);
}

const QString& TimelinePainter::sourceTimecodeText(
    const TimelinePaintInput& in, const ClipData& clip)
{
    static const QString kNone;
    if (isGeneratedKind(clip.kind))
        return kNone;
    // Formatted only when the source in or the media's start timecode changed: the paint
    // loop must not format strings per frame (see the file header).
    const SourceTimecodeBase base = sourceTimecodeBase(clip, in.mediaPool, in.data->fps);
    NameCache& entry = m_names[clip.id];
    if (entry.tcSourceUs != clip.sourceInUs || entry.tcStartUs != base.startUs
        || entry.tc.isEmpty()) {
        entry.tcSourceUs = clip.sourceInUs;
        entry.tcStartUs = base.startUs;
        entry.tc
            = timecode::format(usToFrames(base.startUs + clip.sourceInUs, base.rate), base.rate);
        entry.tcW = m_smallFm.horizontalAdvance(entry.tc);
    }
    return entry.tc;
}

QString TimelinePainter::mediaPath(const TimelinePaintInput& in, const QString& mediaId) const
{
    if (!in.mediaPool)
        return {};
    const MediaItem* item = in.mediaPool->item(mediaId);
    return item ? item->path : QString();
}

QString TimelinePainter::clipPreviewPath(const ClipData& clip, const MediaItem* item)
{
    // Nested clips: the providers resolve the pseudo path to the nested timeline's preview.
    // A multicam clip previews its active angle (the angle view's key).
    if (clip.kind == ClipKind::Nested)
        return nestedPreviewPath(clip.multicamAngle >= 0
                ? multicamViewKey(clip.nestedUid, clip.multicamAngle)
                : clip.nestedUid);
    if (!item)
        return {};
    return clip.audioStream >= 0 ? media::waveformPath(item->path, clip.audioStream) : item->path;
}

// ---- Entry point ----

void TimelinePainter::paint(QPainter& p, const TimelinePaintInput& in)
{
    m_headerWidth = in.layout->headerWidth();
    m_viewSize = in.layout->viewSize();
    m_r21 = style::resolveLook();
    if (m_names.size() > 20000)
        m_names.clear(); // bound the cache after huge edits (ids are never reused)
    if (m_stats) {
        ++m_stats->paints;
        m_stats->part = TimelinePaintStats::Background;
        m_stats->timer.start();
    }
    p.setRenderHint(QPainter::Antialiasing, false);
    const QRect view(QPoint(0, 0), in.layout->viewSize());
    m_dirty = in.dirty.isEmpty() ? QRegion(view) : in.dirty;
    m_partial = !in.dirty.isEmpty();
    clipTo(p, view);
    p.fillRect(view, m_base);
    paintTrackArea(p, in);
    enter(TimelinePaintStats::Overlays);
    paintOverlays(p, in);
    paintVim(p, in);
    enter(TimelinePaintStats::Headers);
    if (wants(QRectF(0, rulerHeight(), m_headerWidth, view.height())))
        paintHeaders(p, in);
    enter(TimelinePaintStats::Ruler);
    if (wants(QRectF(0, 0, view.width(), rulerHeight())))
        paintRuler(p, in);
    enter(TimelinePaintStats::Overlays);
    // Above the ruler: the selection rectangle reaches up to the markers.
    if (const QRect band = in.overlay->rubberBand; !band.isEmpty()) {
        p.fillRect(band, withAlpha(m_accent, 40));
        p.setPen(m_accent);
        p.drawRect(band.adjusted(0, 0, -1, -1));
    }
    if (in.playheadLine)
        paintPlayhead(p, in);
    enter(TimelinePaintStats::Background);
    p.setClipping(false);
}

// ---- Track area ----

void TimelinePainter::paintTrackArea(QPainter& p, const TimelinePaintInput& in)
{
    const TimelineLayout& L = *in.layout;
    const QSize view = L.viewSize();
    const QRect area(
        m_headerWidth, rulerHeight(), view.width() - m_headerWidth, view.height() - rulerHeight());
    clipTo(p, area);

    // Divider between video and audio.
    const int divider = L.dividerY();
    if (!L.audioHidden()) // no gap without audio rows
        paintDivider(p, QRect(m_headerWidth, divider, area.width(), sectionGap()));

    for (int row = 0; row < int(L.rows().size()); ++row) {
        const QRect r = L.rowRect(row);
        if (r.bottom() < rulerHeight() || r.top() > view.height()
            || !wants(QRectF(m_headerWidth, r.top() - 2, area.width(), r.height() + 4)))
            continue;
        paintRow(p, in, row);
    }
    if (in.anim)
        paintAnimationOverlays(p, in);
}

/// The gap between the video and the audio rows: black with a lighter band (R21).
void TimelinePainter::paintDivider(QPainter& p, const QRect& r)
{
    if (!m_r21) {
        p.fillRect(r, m_line);
        return;
    }
    p.fillRect(r, m_dividerEdge);
    if (r.height() > 2)
        p.fillRect(r.adjusted(0, 1, 0, -(r.height() > 3 ? 0 : 1)), m_dividerBody);
}

void TimelinePainter::paintRow(QPainter& p, const TimelinePaintInput& in, int row)
{
    const TimelineLayout& L = *in.layout;
    const TimelineRow& info = L.rows()[size_t(row)];
    const TrackData* track = in.data->track(info.ref);
    if (!track)
        return;
    const QRect r = L.rowRect(row);
    const int width = L.viewSize().width();
    enter(TimelinePaintStats::Background);
    p.fillRect(QRect(m_headerWidth, r.top(), width - m_headerWidth, r.height()),
        (row % 2) ? m_laneAlt : m_lane);
    if (m_r21) {
        // R21: each row starts with a light line flanked by a darker line on both sides.
        p.fillRect(QRect(m_headerWidth, r.top() - 1, width - m_headerWidth, 3), m_laneFlank);
        p.fillRect(QRect(m_headerWidth, r.top(), width - m_headerWidth, 1), m_rowLine);
    } else {
        p.fillRect(QRect(m_headerWidth, r.bottom(), width - m_headerWidth, 1), m_line);
    }
    // In/out range: a tint on the lanes (under the clips).
    const TimelineData& d = *in.data;
    if (d.markIn >= 0 || d.markOut >= 0) {
        const double x0 = d.markIn >= 0 ? L.frameToX(double(d.markIn)) : m_headerWidth;
        const double x1 = d.markOut >= 0 ? L.frameToX(double(d.markOut)) : width;
        QColor tint = m_accent;
        tint.setAlpha(22);
        p.fillRect(QRectF(x0, r.top(), x1 - x0, r.height() - 1), tint);
    }

    // Clips sliding into place may still be drawn where the model no longer has them.
    const double slack = in.anim ? in.anim->maxShiftFrames() : 0.0;
    // Removed clips fading out on this row, under the clips that replace them.
    if (in.anim)
        paintGhosts(p, in, info.ref);
    // Only the clips under what is painted (marks and keys reach a few pixels past a clip).
    constexpr int kReach = 12;
    std::vector<std::pair<int, int>>& spans = m_spans;
    spans.clear();
    for (const QRect& d : m_dirty) {
        if (d.bottom() >= r.top() - 2 && d.top() <= r.bottom() + 2)
            spans.emplace_back(std::max(m_headerWidth, d.left() - kReach),
                std::min(width, d.right() + 1 + kReach));
    }
    std::sort(spans.begin(), spans.end());
    size_t merged = 0;
    for (size_t i = 0; i < spans.size(); ++i) {
        if (merged > 0 && spans[i].first <= spans[merged - 1].second)
            spans[merged - 1].second = std::max(spans[merged - 1].second, spans[i].second);
        else
            spans[merged++] = spans[i];
    }
    spans.resize(merged);
    // Removed clips fading out on this row, under the clips that replace them.
    if (in.anim)
        paintGhosts(p, in, info.ref);
    m_ranges.clear();
    size_t done = 0; // clips before this one are painted
    for (const auto& [x0, x1] : spans) {
        if (x1 <= x0)
            continue;
        const auto range = TimelineLayout::clipRange(
            *track, L.xToFrame(x0) - slack, L.xToFrame(x1) + slack);
        const size_t from = std::max(range.first, done);
        if (range.second <= from)
            continue;
        for (size_t i = from; i < range.second; ++i) {
            if (in.anim)
                paintAnimatedClip(p, in, row, *track, track->clips[i]);
            else
                paintClip(p, in, row, *track, track->clips[i]);
            // Boring Detector: a wash over too long and too short shots.
            if (track->type == TrackType::Video && boring::limits().on) {
                const ClipData& c = track->clips[i];
                const boring::Mark mark
                    = boring::markOf(c.duration, in.data->fps, boring::limits());
                if (mark != boring::Mark::None)
                    p.fillRect(L.clipRect(row, c), boring::markColor(mark));
            }
        }
        if (!m_ranges.empty() && from <= m_ranges.back().second + 2)
            m_ranges.back().second = range.second;
        else
            m_ranges.emplace_back(from, range.second);
        done = range.second;
    }
    for (const auto& [first, last] : m_ranges)
        paintTransitions(p, in, row, *track, first, last);
    enter(TimelinePaintStats::Background);

    // Hidden video / muted audio / locked tracks are dimmed as a whole.
    const bool off = info.ref.type == TrackType::Audio ? track->muted : !track->enabled;
    if (off || track->locked) {
        p.fillRect(QRect(m_headerWidth, r.top(), width - m_headerWidth, r.height()),
            withAlpha(sc().shadow, track->locked ? 70 : 110));
    }
    if (track->locked) {
        // Diagonal hatching marks locked tracks (one drawLines call, buffer reused).
        m_lines.clear();
        for (int x = m_headerWidth - r.height(); x < width; x += 12)
            m_lines.emplace_back(x, r.bottom(), x + r.height(), r.top());
        p.setPen(withAlpha(m_text, 18));
        p.drawLines(m_lines.data(), int(m_lines.size()));
    }
}

int64_t silenceShift(const ClipData& clip, const SilenceAnchor& anchor, Rational fps)
{
    const double perFrameUs = 1e6 / fps.toDouble() * (clip.speed > 0.0 ? clip.speed : 1.0);
    return clip.start - anchor.start
        - std::llround(double(clip.sourceInUs - anchor.sourceInUs) / perFrameUs);
}

void TimelinePainter::paintClip(QPainter& p, const TimelinePaintInput& in, int row,
    const TrackData& track, const ClipData& clip)
{
    const TimelineLayout& L = *in.layout;
    enter(TimelinePaintStats::Body);
    QRectF r = L.clipRect(row, clip);
    // Animations: the drawn rect differs from the model; frame-based marks follow by dx.
    const double modelLeft = r.left();
    if (in.anim)
        in.anim->displayClip(clip.id, r, L);
    const double animDx = r.left() - modelLeft;
    const double viewRight = L.viewSize().width();
    const double visLeft = std::max(r.left(), double(m_headerWidth));
    const double visRight = std::min(r.right(), viewRight);
    if (visRight <= visLeft && r.width() >= 1)
        return;
    if (!wants(r.adjusted(-8, -2, 8, 2)))
        return;
    const bool selected = in.selected->contains(clip.id);
    // Clip colour: the clip's own, else the colour of its media pool item (O(1) lookup).
    const MediaItem* poolItem
        = in.mediaPool && !clip.mediaId.isEmpty() ? in.mediaPool->item(clip.mediaId) : nullptr;
    const QColor base = clipColor(clip, track.type, poolItem);

    // Sub-pixel / tiny clips (zoomed far out): one rectangle with a dark line at its start, so
    // a run of short clips still shows as separate clips instead of one merged block.
    if (r.width() < 4) {
        const double w = std::max(1.0, r.width());
        p.fillRect(QRectF(r.left(), r.top(), w, r.height()),
            selected ? sc().selection : (clip.enabled ? base.lighter(115) : base.darker(200)));
        if (w >= 2)
            p.fillRect(QRectF(r.left(), r.top(), 1.0, r.height()), base.darker(260));
        return;
    }

    const double bandH = r.height() >= kMinBandRow ? bandHeightPx() : r.height();
    const QRectF visible(visLeft, r.top(), visRight - visLeft, r.height());
    // The name band sits at the BOTTOM of the clip, the picture / waveform above it.
    const double bandTop = r.bottom() - bandH;
    const QRectF band(visLeft, bandTop, visible.width(), bandH);
    const QRectF content(visLeft, r.top(), visible.width(), r.height() - bandH);

    p.fillRect(band, base);
    // R21: video and audio bodies keep the clip colour (the picture sits in a black frame, the
    // waveform is drawn on it); other kinds get a darker body.
    const bool mediaBody = m_r21
        && (((clip.kind == ClipKind::Media || clip.kind == ClipKind::Nested)
                && (track.type == TrackType::Video || track.type == TrackType::Audio))
            || ((clip.kind == ClipKind::Title || clip.kind == ClipKind::Subtitle)
                && sc().clipText.isValid()));
    const QColor contentColor = mediaBody ? base : base.darker(165);
    p.fillRect(content, contentColor);
    if (mediaBody && bandH < r.height() && track.type == TrackType::Audio)
        p.fillRect(QRectF(visLeft, content.bottom() - 1, visible.width(), 1), base.darker(145));

    // Offline media (the file was moved or deleted): a red body saying so, like Resolve.
    // A clip whose pool item was deleted is offline too.
    const bool offline = in.mediaPool && !clip.mediaId.isEmpty()
        && (poolItem ? in.mediaPool->isOffline(clip.mediaId) : clip.kind == ClipKind::Media);
    if (offline) {
        p.fillRect(content, sc().negative.darker(160));
        if (content.height() >= 12 && visible.width() > 60) {
            p.setFont(m_smallFont);
            p.setPen(sc().textOn(sc().negative.darker(160)));
            p.drawText(content.adjusted(6, 0, -4, 0), Qt::AlignVCenter | Qt::AlignLeft,
                qtr("Media Offline"));
        }
    } else if (content.height() >= 6) {
        switch (clip.kind) {
        case ClipKind::Media:
        case ClipKind::Nested:
            if (track.type == TrackType::Video) {
                enter(TimelinePaintStats::Thumbnails);
                if (!m_r21) {
                    if (in.thumbnails != ClipThumbnails::None)
                        paintThumbnails(p, in, clip,
                            QRectF(r.left(), content.top(), r.width(), content.height()), content);
                } else if (in.thumbnails != ClipThumbnails::None && content.height() > 8) {
                    // A black frame one pixel inside the clip colour's rim, the picture in it.
                    const QRectF frame = content.adjusted(2, 2, -2, 0);
                    p.fillRect(frame, Qt::black);
                    paintThumbnails(p, in, clip,
                        QRectF(r.left() + 3, content.top() + 3, r.width() - 6, content.height() - 4),
                        frame.adjusted(1, 1, -1, -1));
                }
            } else {
                const QRectF full(r.left(), content.top(), r.width(), content.height());
                enter(TimelinePaintStats::Waveform);
                if (in.waveforms && wants(content))
                    paintWaveform(p, in, clip, full, content,
                        m_r21 ? mixColors(base, Qt::white, 0.82) : base.lighter(165));
                paintVolumeLine(p, in, clip, r, content);
            }
            break;
        case ClipKind::Solid:
            p.fillRect(content.adjusted(0, 2, 0, -2),
                clip.solidColor.isValid() ? clip.solidColor : sc().solidClip);
            break;
        case ClipKind::Adjustment: {
            // Diagonal hatching: the clip shows no picture, it processes what is below.
            m_lines.clear();
            const double h = content.height();
            const double first = std::floor((content.left() - h - r.left()) / 9.0) * 9.0 + r.left();
            for (double x = first; x < content.right(); x += 9)
                m_lines.emplace_back(QPointF(x, content.bottom()), QPointF(x + h, content.top()));
            const QRectF near = content.intersected(QRectF(m_headerWidth - h - 2, content.top(),
                m_viewSize.width() - m_headerWidth + 2 * h + 4, content.height()));
            drawUncut(p, near, content, [&](QPainter& on) {
                on.save();
                on.setClipRect(content, Qt::IntersectClip);
                on.setPen(QPen(base.lighter(135), 1));
                on.setRenderHint(QPainter::Antialiasing, true);
                for (const QLineF& line : m_lines)
                    on.drawLine(line);
                on.restore();
            }, true);
            break;
        }
        case ClipKind::Generator:
            // A muted swatch strip reads as "generated picture" next to media thumbnails.
            p.fillRect(content.adjusted(0, 2, 0, -2), base.darker(120));
            break;
        case ClipKind::Subtitle:
        case ClipKind::Title:
            if (content.height() >= 14 && visible.width() > 30) {
                p.setFont(m_smallFont);
                p.setPen(m_r21 && sc().clipText.isValid() ? sc().clipText : base.lighter(170));
                // Rect-based drawText clips to the content; titles are rare, so the layout
                // cost is acceptable here.
                // One line: a lower third's "Name / Role" reads "Name Role".
                p.drawText(content.adjusted(6, 0, -4, 0), Qt::AlignVCenter | Qt::AlignLeft,
                    clip.title.staticValue(keys::Text)
                        .toString()
                        .replace(QLatin1Char('\n'), QLatin1Char(' ')));
            }
            break;
        }
    }

    // Colour strip: along the bottom of the picture, or along the top edge of a low row.
    if (in.colorStrip && !offline && clip.kind == ClipKind::Media && track.type == TrackType::Video) {
        enter(TimelinePaintStats::Thumbnails);
        const bool low = content.height() < 6;
        const double h = low ? 3.0 : std::clamp(std::floor(content.height() / 5.0), 4.0, 10.0);
        const double y = low ? r.top() + 1 : content.bottom() - h;
        paintColorStrip(p, in, clip, r, QRectF(visLeft, y, visible.width(), h));
    }

    // Edges: highlight on top, dark outline around.
    enter(TimelinePaintStats::Body);
    if (m_r21) {
        // R21: a one pixel rim a little darker than the clip colour, a near-black outline outside it.
        const QColor rim = base.darker(114);
        p.fillRect(QRectF(visLeft, r.top(), visible.width(), 1), rim);
        p.fillRect(QRectF(visLeft, r.bottom() - 1, visible.width(), 1), rim);
        p.fillRect(QRectF(r.left(), r.top(), 1, r.height()), rim);
        p.fillRect(QRectF(r.right() - 1, r.top(), 1, r.height()), rim);
        const QColor outline(0x15, 0x15, 0x15);
        p.fillRect(QRectF(visLeft, r.top() - 1, visible.width(), 1), outline);
        p.fillRect(QRectF(visLeft, r.bottom(), visible.width(), 1), outline);
        p.fillRect(QRectF(r.left() - 1, r.top() - 1, 1, r.height() + 2), outline);
        p.fillRect(QRectF(r.right(), r.top() - 1, 1, r.height() + 2), outline);
    } else {
        p.fillRect(QRectF(visLeft, r.top(), visible.width(), 1), base.lighter(140));
        p.setPen(base.darker(230));
        p.setBrush(Qt::NoBrush);
        p.drawRect(QRectF(r.left(), r.top(), r.width() - 1, r.height() - 1));
    }

    enter(TimelinePaintStats::Text);
    // Flags of the media pool item: small squares at the right end of the name band.
    const quint32 flags = poolItem ? poolItem->flags : 0;
    const int flagMarks = flags != 0 && bandH >= 10 ? flagCount(flags) : 0;
    const double flagsW = flagMarks > 0 ? flagMarks * (kFlagMark + 2) + 2 : 0;
    // Name (sticky: stays readable when the clip start is scrolled off), duration, fx badge.
    const bool hasFx = !clip.effects.isEmpty();
    // A clip with a composition (Compositing page) gets a node badge left of the fx badge.
    const bool hasComp = clip.composition.has_value();
    const double badgeW = (hasFx ? 18 : 0) + (hasComp ? 20 : 0) + flagsW;
    // A linked clip (video + audio pair) shows a small link glyph before its name.
    const double glyphW = clip.linkGroup != 0 && visible.width() > 60 ? 14.0 : 0.0;
    // R21 prints the clip's duration (seconds:frames) after the name, e.g. "36:00".
    const int fpsInt = std::max(1, timecode::framesPerSecond(in.data->fps));
    // Formatted and measured once per length, and only for clips wide enough to show it.
    int durW = 0;
    bool showDur = false;
    if (m_r21 && visible.width() > 60 && bandH >= 12) {
        NameCache& entry = m_names[clip.id];
        if (entry.durFrames != clip.duration || entry.durFps != fpsInt) {
            entry.durFrames = clip.duration;
            entry.durFps = fpsInt;
            entry.dur = QStringLiteral("%1:%2")
                            .arg(clip.duration / fpsInt)
                            .arg(clip.duration % fpsInt, 2, 10, QLatin1Char('0'));
            entry.durW = m_smallFm.horizontalAdvance(entry.dur);
        }
        durW = entry.durW;
        showDur = visible.width() > durW + 60;
    }
    int nameRoom = int(visible.width() - 10 - badgeW - glyphW);
    if (showDur)
        nameRoom -= durW + 10;
    if (nameRoom > 12 && bandH >= 12) {
        p.setFont(m_smallFont);
        const QColor nameColor = m_r21 && sc().clipText.isValid() ? sc().clipText : sc().textOn(base);
        p.setPen(clip.enabled ? nameColor : m_textDim);
        const QString& label = clipLabel(in, clip);
        // Source timecode (view option): drawn after the name, which gives it room first.
        const QString& tc = in.sourceTimecode ? sourceTimecodeText(in, clip) : QString();
        const int tcW = tc.isEmpty() ? 0 : sourceTimecodeWidth(clip) + kSourceTcGap;
        const bool showTc = tcW > 0 && nameRoom - tcW > 40;
        const QString& name = elidedName(clip, label, showTc ? nameRoom - tcW : nameRoom);
        const double baseline = bandTop + (bandH + m_fontAscent) / 2.0 - 1;
        if (glyphW > 0) {
            // Two interlocked rounded links, drawn from scratch.
            const QPointF c(visLeft + 5 + 5, bandTop + bandH / 2.0);
            p.save();
            p.setRenderHint(QPainter::Antialiasing, true);
            p.setPen(QPen(p.pen().color(), 1.2));
            p.setBrush(Qt::NoBrush);
            p.translate(c);
            p.rotate(-45);
            p.drawRoundedRect(QRectF(-5, -2.2, 6.5, 4.4), 2.2, 2.2);
            p.drawRoundedRect(QRectF(-1.5, -2.2, 6.5, 4.4), 2.2, 2.2);
            p.restore();
        }
        NameCache& entry = m_names[clip.id];
        drawCached(p, QPointF(visLeft + 5 + glyphW, baseline), name, entry.elidedShaped);
        if (showDur)
            drawCached(p, QPointF(visLeft + 5 + glyphW + entry.elidedW + 10, baseline), entry.dur,
                entry.durShaped);
        if (showTc) {
            p.setPen(base.lighter(175));
            p.drawText(
                QPointF(visLeft + 5 + glyphW + elidedNameWidth(clip) + kSourceTcGap, baseline),
                tc);
            p.setPen(clip.enabled ? nameColor : m_textDim);
        }
    }
    enter(TimelinePaintStats::Badges);
    if (flagMarks > 0 && visible.width() > flagsW + 24) {
        const double right
            = std::min(r.right(), viewRight) - (hasFx ? 20 : 0) - (hasComp ? 20 : 0) - 3;
        double x = right - kFlagMark;
        const double y = bandTop + (bandH - kFlagMark) / 2.0;
        for (int i = int(flagPalette().size()) - 1; i >= 0; --i) {
            if (!(flags & (1u << i)))
                continue;
            p.fillRect(QRectF(x - 0.5, y - 0.5, kFlagMark + 1, kFlagMark + 1), base.darker(240));
            p.fillRect(QRectF(x, y, kFlagMark, kFlagMark), flagColor(i));
            x -= kFlagMark + 2;
        }
    }
    if (const QRectF badge = hasFx ? fxBadgeRect(r, viewRight) : QRectF(); !badge.isEmpty()) {
        p.fillRect(badge, base.darker(190));
        p.setPen(sc().keyframe);
        p.setFont(m_smallFont);
        p.drawText(badge, Qt::AlignCenter, QStringLiteral("fx"));
    }

    if (const QRectF badge = hasComp ? compBadgeRect(r, viewRight, hasFx) : QRectF();
        !badge.isEmpty()) {
        // Two linked node boxes, the picture of a node graph.
        p.fillRect(badge, base.darker(190));
        const double h = std::min(badge.height() - 4, 6.0);
        const QRectF a(badge.left() + 3, badge.center().y() - h / 2, h, h);
        const QRectF b(badge.right() - 3 - h, badge.center().y() - h / 2, h, h);
        p.setPen(sc().keyframe);
        p.drawLine(a.center(), b.center());
        p.fillRect(a, sc().keyframe);
        p.fillRect(b, sc().keyframe);
    }
    paintFades(p, in, clip, r, visible);
    if (r.height() >= 24)
        paintKeyframes(p, in, clip, r);
    if (in.retimeShown && in.retimeShown->contains(clip.id))
        paintRetime(p, in, clip, r, visible);
    if (in.elasticShown && in.elasticShown->contains(clip.id))
        paintElastic(p, in, clip, r, visible);
    if (clip.remix && r.height() >= 24)
        paintRemix(p, in, clip, r, visible);

    // Clip markers (spec 18.4): small coloured diamonds in the name band. Markers are
    // clip-local frames; only those inside the visible part of the clip are drawn.
    if (!clip.markers.isEmpty() && bandH >= 8) {
        p.setRenderHint(QPainter::Antialiasing, true);
        const double cy = bandTop + bandH / 2.0;
        for (const Marker& m : clip.markers) {
            if (m.frame < 0 || m.frame >= clip.duration)
                continue;
            const double x = L.frameToX(double(clip.start + m.frame)) + animDx;
            if (m.duration > 1) {
                // Ranged clip marker: a bar along the bottom of the name band to its end (cut
                // at the clip's end), under the name instead of over it.
                const int64_t endLocal = std::min(m.end(), clip.duration);
                const double x1 = L.frameToX(double(clip.start + endLocal)) + animDx;
                const double left = std::max(x, visLeft);
                const double right = std::min(x1, visRight);
                if (right > left) {
                    p.setPen(Qt::NoPen);
                    p.setBrush(withAlpha(m.color, 120)); // user data: the marker's colour
                    p.drawRoundedRect(QRectF(left, bandTop + bandH - 4, right - left, 3), 1.5, 1.5);
                }
            }
            if (x < visLeft - 4 || x > visRight + 4)
                continue;
            const QPointF pts[4] = {{x, cy - 4}, {x + 4, cy}, {x, cy + 4}, {x - 4, cy}};
            p.setPen(m.color.darker(170));
            p.setBrush(m.color);
            p.drawConvexPolygon(pts, 4);
        }
        p.setBrush(Qt::NoBrush);
        p.setRenderHint(QPainter::Antialiasing, false);
    }

    if (!clip.enabled)
        p.fillRect(visible, withAlpha(sc().shadow, 150));
    if (in.silence) {
        // Ripple Delete Silence: the silent areas that will be cut, red over the clip.
        const auto it = in.silence->constFind(clip.id);
        if (it != in.silence->constEnd()) {
            int64_t shift = 0;
            if (in.silenceAnchors) {
                const auto anchor = in.silenceAnchors->constFind(clip.id);
                if (anchor != in.silenceAnchors->constEnd())
                    shift = silenceShift(clip, anchor.value(), in.data->fps);
            }
            for (const auto& [from, to] : it.value()) {
                const double x0 = std::max(L.frameToX(double(from + shift)) + animDx, visLeft);
                const double x1 = std::min(L.frameToX(double(to + shift)) + animDx, visRight);
                if (x1 <= x0)
                    continue;
                p.fillRect(QRectF(x0, r.top(), x1 - x0, r.height()), withAlpha(sc().negative, 150));
                p.fillRect(QRectF(x0, r.top(), x1 - x0, 2), sc().negative);
            }
        }
    }
    if (selected) {
        p.setPen(QPen(sc().selection, 2));
        p.drawRect(QRectF(r.left() + 1, r.top() + 1, r.width() - 2, r.height() - 2));
    }
}

void TimelinePainter::drawUncut(QPainter& p, const QRectF& bounds, const QRectF& clip,
    const std::function<void(QPainter&)>& draw, bool lines)
{
    const QRectF tracks(m_headerWidth, rulerHeight(), m_viewSize.width() - m_headerWidth,
        m_viewSize.height() - rulerHeight());
    // (A block wider than any screen is drawn straight: no picture of that size.)
    if ((!m_partial && (!lines || tracks.contains(bounds))) || bounds.width() > 8192) {
        draw(p);
        return;
    }
    // Drawn on its own and copied over pixel for pixel.
    const double ratio = p.device()->devicePixelRatioF();
    const QPoint at(int(std::floor(bounds.left())) - 1, int(std::floor(bounds.top())) - 1);
    const QSize size(int(std::ceil(bounds.width())) + 3, int(std::ceil(bounds.height())) + 3);
    if (m_tile.width() < size.width() * ratio || m_tile.height() < size.height() * ratio
        || m_tile.devicePixelRatio() != ratio) {
        m_tile = QImage((size * ratio).expandedTo(m_tile.size()),
            QImage::Format_ARGB32_Premultiplied);
        m_tile.setDevicePixelRatio(ratio);
    }
    m_tile.fill(Qt::transparent);
    {
        QPainter own(&m_tile);
        own.translate(-at);
        own.setClipRect(clip);
        draw(own);
    }
    p.drawImage(QRectF(at, size), m_tile, QRectF(QPointF(0, 0), QSizeF(size) * ratio));
}

void TimelinePainter::paintThumbnails(QPainter& p, const TimelinePaintInput& in,
    const ClipData& clip, const QRectF& full, const QRectF& visible)
{
    const int tileH = int(full.height()) - 2;
    if (tileH < 10 || visible.width() < 6)
        return;
    const MediaItem* item = in.mediaPool ? in.mediaPool->item(clip.mediaId) : nullptr;
    double aspect = 16.0 / 9.0;
    if (item && item->info.width > 0 && item->info.height > 0) {
        aspect = double(item->info.width) / item->info.height;
        if (item->info.rotation == 90 || item->info.rotation == 270)
            aspect = 1.0 / aspect;
    }
    const double tileW = std::max(8.0, std::round(tileH * aspect));
    const double top = full.top() + 1;
    const TimelineLayout& L = *in.layout;
    const QColor placeholder = clipColor(clip, TrackType::Video).darker(210);
    const QColor separator = clipColor(clip, TrackType::Video).darker(260);

    p.save();
    p.setClipRect(visible.adjusted(1, 0, -1, 0), Qt::IntersectClip);
    // One tile at x showing timeline frame @p frame (placeholder until the cache has it).
    auto drawTile = [&](double x, int64_t frame) {
        const QRectF tile(x, top, tileW, tileH);
        if (!wants(tile))
            return;
        QImage image;
        if (m_thumbnails && (item || clip.kind == ClipKind::Nested))
            image = m_thumbnails(
                clipPreviewPath(clip, item), clip.sourceTimeUsAt(frame, in.data->fps), tileH);
        if (image.isNull()) {
            p.fillRect(tile.adjusted(0, 0, -1, 0), placeholder);
        } else {
            drawUncut(p, tile, visible.adjusted(1, 0, -1, 0),
                [&](QPainter& on) { on.drawImage(tile, image); });
        }
        p.fillRect(QRectF(x + tileW - 1, top, 1, tileH), separator);
    };
    if (in.thumbnails == ClipThumbnails::HeadTail) {
        // Resolve's "thumbnail" view: the first frame at the head, the last one at the tail
        // (only the head when the clip is too narrow for both).
        drawTile(full.left(), clip.start);
        if (full.width() >= 2 * tileW)
            drawTile(full.right() - tileW, clip.start + std::max<int64_t>(0, clip.duration - 1));
        p.restore();
        return;
    }
    // Tiles are anchored at the clip start so they do not swim while scrolling.
    const int firstTile = int(std::floor((visible.left() - full.left()) / tileW));
    for (int i = std::max(0, firstTile);; ++i) {
        const double x = full.left() + i * tileW;
        if (x >= visible.right() || x >= full.right())
            break;
        drawTile(x, clip.start + int64_t((x - full.left()) / L.pixelsPerFrame()));
    }
    p.restore();
}

void TimelinePainter::paintColorStrip(QPainter& p, const TimelinePaintInput& in,
    const ClipData& clip, const QRectF& clipRect, const QRectF& strip)
{
    if (!m_colors || !in.mediaPool || !wants(strip))
        return;
    const MediaItem* item = in.mediaPool->item(clip.mediaId);
    if (!item)
        return;
    const auto data = m_colors(item->path);
    if (!data || data->size() == 0)
        return;
    // Columns are counted from the clip start, so they do not swim while scrolling.
    const int first = std::max(0, int(std::floor(strip.left() - clipRect.left())));
    const double x0 = clipRect.left() + first;
    const double width = std::min(strip.right(), clipRect.right()) - x0;
    const int columns = int(std::ceil(width));
    if (columns <= 0)
        return;
    if (m_stripRow.width() < columns)
        m_stripRow = QImage(std::max(columns, m_viewSize.width()), 1, QImage::Format_RGB32);
    QRgb* out = reinterpret_cast<QRgb*>(m_stripRow.scanLine(0));
    const double perColumn = 1.0 / in.layout->pixelsPerFrame();
    const Rational fps = in.data->fps;
    // Source time (trim, slip, speed, reverse, retime curve): exact every kStripChunk columns,
    // straight in between.
    constexpr int kStripChunk = 8;
    int chunk = -1;
    double us0 = 0, us1 = 0;
    for (int c = 0; c < columns; ++c) {
        const int at = first + c;
        if (at / kStripChunk != chunk) {
            chunk = at / kStripChunk;
            const double f0 = chunk * kStripChunk * perColumn;
            us0 = double(retime::sourceTimeUs(clip, f0, fps));
            us1 = double(retime::sourceTimeUs(clip, f0 + kStripChunk * perColumn, fps));
        }
        int64_t us = int64_t(us0 + (us1 - us0) * (at % kStripChunk + 0.5) / kStripChunk);
        if (clip.loop && clip.sourceDurationUs > 0) {
            us %= clip.sourceDurationUs;
            if (us < 0)
                us += clip.sourceDurationUs;
        }
        out[c] = data->colorAt(us);
    }
    p.drawImage(QRectF(x0, strip.top(), width, strip.height()), m_stripRow,
        QRectF(0, 0, width, 1));
}

namespace {
// Speed bar field colours by kind of segment (SchemeColors speed* roles).
QColor speedColor(const retime::Segment& s)
{
    if (s.isFreeze())
        return sc().speedFreeze;
    if (s.isReverse())
        return sc().speedReverse;
    if (std::abs(s.speed - 1.0) < 1e-6)
        return sc().speedNormal;
    return s.speed < 1.0 ? sc().speedSlow : sc().speedFast;
}
} // namespace

void TimelinePainter::paintRemix(QPainter& p, const TimelinePaintInput& in, const ClipData& clip,
    const QRectF& rect, const QRectF& visible)
{
    const RemixPart& part = *clip.remix;
    p.save();
    p.setClipRect(visible, Qt::IntersectClip);
    p.setFont(m_smallFont);
    // A strip along the top: a colour for each stretch of eight bars of the song, so a part
    // that comes twice shows the same colour, and the bars played.
    const QFontMetrics fm(m_smallFont);
    const double h = std::min<double>(fm.height(), rect.height() / 3.0);
    const QRectF strip(rect.left() + 1, rect.top() + 1, rect.width() - 2, h);
    const QColor color = QColor::fromHsv((part.firstBar / 8 * 77 + 200) % 360, 140, 190);
    p.fillRect(strip, color);
    const QRectF shown = strip.intersected(visible);
    const QString text = part.barCount > 0
        ? qtr("Bars %1-%2").arg(part.firstBar + 1).arg(part.firstBar + part.barCount)
        : QString();
    if (h >= 8 && shown.width() > fm.horizontalAdvance(text) + 8) {
        p.setPen(Qt::black);
        p.drawText(shown.adjusted(4, 0, -4, 0), Qt::AlignVCenter | Qt::AlignLeft, text);
    }
    // Remix mode: a grip at the clip's end.
    if (in.remixModes && in.remixModes->contains(part.group)) {
        p.fillRect(QRectF(rect.right() - 4, rect.top(), 4, rect.height()), color);
        p.fillRect(QRectF(rect.right() - 3, rect.center().y() - 6, 1, 12), Qt::black);
    }
    p.restore();
}

void TimelinePainter::paintElastic(QPainter& p, const TimelinePaintInput& in,
    const ClipData& clip, const QRectF& rect, const QRectF& visible)
{
    const TimelineLayout& L = *in.layout;
    p.save();
    p.setClipRect(visible, Qt::IntersectClip);
    const double start = double(clip.start);
    // The attacks: short ticks from the top and the bottom edge.
    if (in.transients && *in.transients) {
        const double h = std::min(7.0, rect.height() / 5.0);
        p.setPen(withAlpha(sc().text, 190));
        for (double local : (*in.transients)(clip)) {
            const double x = std::floor(L.frameToX(start + local)) + 0.5;
            p.drawLine(QPointF(x, rect.top() + 1), QPointF(x, rect.top() + 1 + h));
            p.drawLine(QPointF(x, rect.bottom() - 1 - h), QPointF(x, rect.bottom() - 1));
        }
    }
    // Warp points: a line through the clip with a triangle at the top; between them the speed
    // of the stretch where it is not 100 %.
    p.setFont(m_smallFont);
    const QFontMetrics fm(m_smallFont);
    for (const retime::Segment& seg : retime::segments(clip)) {
        const double x0 = L.frameToX(start + double(seg.startLocal));
        const double x1 = L.frameToX(start + double(seg.endLocal));
        if (std::abs(seg.speed - 1.0) > 0.001) {
            const QString text = retime::formatPercent(seg.speed);
            const QRectF field = QRectF(x0, rect.top(), x1 - x0, rect.height()).intersected(visible);
            if (field.width() > fm.horizontalAdvance(text) + 10 && field.height() >= fm.height())
                p.setPen(sc().text),
                p.drawText(field.adjusted(5, 0, -5, -2), Qt::AlignHCenter | Qt::AlignBottom, text);
        }
        if (seg.startKey >= 0 && seg.startLocal > 0) {
            const double x = std::floor(x0) + 0.5;
            p.setPen(QPen(sc().keyframe, 1));
            p.drawLine(QPointF(x, rect.top()), QPointF(x, rect.bottom()));
            const QPointF tri[3] = {{x - 5, rect.top()}, {x + 5, rect.top()}, {x, rect.top() + 7}};
            p.setRenderHint(QPainter::Antialiasing, true);
            p.setPen(Qt::NoPen);
            p.setBrush(sc().keyframe);
            p.drawConvexPolygon(tri, 3);
            p.setRenderHint(QPainter::Antialiasing, false);
        }
    }
    p.restore();
}

void TimelinePainter::paintRetime(QPainter& p, const TimelinePaintInput& in, const ClipData& clip,
    const QRectF& rect, const QRectF& visible)
{
    const retimebar::Geometry g = retimebar::geometry(clip, rect, *in.layout);
    if (g.isEmpty())
        return;
    p.save();
    p.setClipRect(visible, Qt::IntersectClip);
    p.setFont(m_smallFont);
    const QFontMetrics fm(m_smallFont);
    for (const retimebar::SegmentField& f : g.fields) {
        p.fillRect(f.rect, speedColor(f.segment));
        p.fillRect(QRectF(f.rect.left(), f.rect.bottom() - 1, f.rect.width(), 1),
            withAlpha(sc().shadow, 120));
        // Speed text (sticky inside the visible part of the field) and the menu arrow.
        const QRectF shown = f.rect.intersected(visible);
        const QString text
            = f.segment.isFreeze() ? qtr("Freeze 0%") : retime::formatPercent(f.segment.speed);
        if (shown.width() > fm.horizontalAdvance(text) + retimebar::kArrowWidth + 12) {
            p.setPen(sc().textOn(speedColor(f.segment)));
            // Clear of a speed point's handle at the field start.
            const double inset = f.segment.startKey >= 0 && f.segment.startLocal > 0
                ? retimebar::kHandleHalfWidth + 3
                : 4;
            p.drawText(shown.adjusted(inset, 0, -retimebar::kArrowWidth - 2, 0),
                Qt::AlignVCenter | Qt::AlignLeft, text);
        }
        if (f.arrow.width() >= 6) {
            const QPointF c = f.arrow.center();
            const QPointF tri[3]
                = {{c.x() - 3, c.y() - 1.5}, {c.x() + 3, c.y() - 1.5}, {c.x(), c.y() + 2.5}};
            p.setRenderHint(QPainter::Antialiasing, true);
            p.setPen(Qt::NoPen);
            p.setBrush(sc().textOn(speedColor(f.segment)));
            p.drawConvexPolygon(tri, 3);
            p.setRenderHint(QPainter::Antialiasing, false);
        }
    }
    // Speed points: a line through the clip, the slide handle in the bar, the retime handle
    // at the bottom; ramped points get a round slide handle.
    const AnimatedValue* curve = retime::curve(clip);
    for (const retimebar::PointMarks& m : g.points) {
        p.fillRect(QRectF(m.x - 0.5, g.bar.bottom(), 1, rect.bottom() - g.bar.bottom()),
            withAlpha(sc().snap, 170));
        bool ramp = false;
        if (curve) {
            const qsizetype i = curve->indexOf(m.localFrame);
            ramp = i >= 0 && keyInterp(curve->keys[i]) != Interp::Linear;
        }
        p.setRenderHint(QPainter::Antialiasing, true);
        p.setPen(QPen(withAlpha(sc().shadow, 180), 1));
        p.setBrush(sc().snap);
        const QRectF top = m.top.adjusted(1, 2, -1, -2);
        if (ramp)
            p.drawEllipse(top);
        else
            p.drawRoundedRect(top, 1.5, 1.5);
        const QRectF b = m.bottom;
        const QPointF tri[3]
            = {{b.left() + 1, b.bottom()}, {b.right() - 1, b.bottom()}, {b.center().x(), b.top()}};
        p.drawConvexPolygon(tri, 3);
        p.setRenderHint(QPainter::Antialiasing, false);
    }
    // Retime handle of the clip end.
    p.fillRect(g.endHandle.adjusted(1, 2, -1, -2), sc().snap);
    p.restore();
}

namespace {
/// Columns per waveform request on retimed clips (the curve is treated as straight inside).
constexpr int kRetimeChunkPx = 16;
/// Below this speed, in either direction, retimed audio is muted (AudioMixer's
/// kMinAudibleSpeed).
constexpr double kMinAudibleSpeed = 0.02;
/// Color Waveforms by Pitch: a dark ground, so the three colours read on every clip colour and
/// in every scheme. Mids and highs carry less energy than the bass: their share is raised.
constexpr QRgb kPitchGround = qRgb(0x1a, 0x1c, 0x20);
constexpr QRgb kPitchLow = qRgb(0xff, 0x5c, 0x4d);
constexpr QRgb kPitchMid = qRgb(0x5f, 0xd3, 0x5f);
constexpr QRgb kPitchHigh = qRgb(0x55, 0xc4, 0xff);
constexpr float kPitchMidGain = 1.5f;
constexpr float kPitchHighGain = 2.5f;
} // namespace

void TimelinePainter::paintWaveform(QPainter& p, const TimelinePaintInput& in, const ClipData& clip,
    const QRectF& full, const QRectF& visible, const QColor& color)
{
    const double mid = full.center().y();
    const double half = full.height() / 2.0 - 2;
    const int columns = int(visible.width());
    if (columns <= 0 || half < 1)
        return;
    const TimelineLayout& L = *in.layout;
    const Rational fps = in.data->fps;
    bool ok = false;
    // (Nested timelines have no bands: they keep the plain waveform.)
    bool pitch = in.pitchColors && m_bands && clip.kind != ClipKind::Nested;
    if (pitch) {
        m_bandLow.assign(size_t(columns), 0.0f);
        m_bandMid.assign(size_t(columns), 0.0f);
        m_bandHigh.assign(size_t(columns), 0.0f);
    }
    // A looping clip repeats its media: ask for one stretch per round (#91). Fills
    // the pitch bands of the same columns too.
    const double mediaUs = clip.loop ? double(clip.sourceDurationUs) : 0.0;
    const auto request = [&](const QString& path, double us, double perColumn, int n, int at) {
        bool got = true;
        while (got && n > 0) {
            double from = us;
            int m = n;
            if (mediaUs > 0 && perColumn > 0) {
                from = std::fmod(us, mediaUs);
                if (from < 0)
                    from += mediaUs;
                m = int(std::clamp(std::ceil((mediaUs - from) / perColumn), 1.0, double(n)));
            }
            got = m_waveforms(path, from, perColumn, m, m_peaks.data() + at, m_rms.data() + at);
            pitch = pitch && got
                && m_bands(path, from, perColumn, m, m_bandLow.data() + at,
                    m_bandMid.data() + at, m_bandHigh.data() + at);
            us += m * perColumn;
            at += m;
            n -= m;
        }
        return got;
    };
    if (m_waveforms && in.mediaPool) {
        const MediaItem* item = in.mediaPool->item(clip.mediaId);
        if ((item || clip.kind == ClipKind::Nested) && !retime::isRetimed(clip)) {
            const double usPerFrame = fps.isValid() ? 1e6 * fps.den / fps.num : 0;
            const double startFrame = L.xToFrame(visible.left()) - double(clip.start);
            const double startUs = double(clip.sourceInUs) + startFrame * usPerFrame;
            m_peaks.resize(size_t(columns)); // capacity is kept between paints
            m_rms.resize(size_t(columns));
            ok = request(clipPreviewPath(clip, item), startUs, usPerFrame / L.pixelsPerFrame(),
                columns, 0);
        } else if (item || clip.kind == ClipKind::Nested) {
            // Retimed: the waveform follows the retime curve in chunks of kRetimeChunkPx
            // columns (each a straight piece of the curve); freeze pieces are drawn silent, as the
            // mixer plays them, and reversed pieces show the source's waveform backwards.
            m_peaks.assign(size_t(columns), 0.0f);
            m_rms.assign(size_t(columns), 0.0f);
            const QString path = clipPreviewPath(clip, item);
            ok = true;
            for (int c0 = 0; c0 < columns && ok; c0 += kRetimeChunkPx) {
                const int n = std::min(kRetimeChunkPx, columns - c0);
                const double f0 = L.xToFrame(visible.left() + c0) - double(clip.start);
                const double f1 = L.xToFrame(visible.left() + c0 + n) - double(clip.start);
                const double us0 = double(retime::sourceTimeUs(clip, f0, fps));
                const double us1 = double(retime::sourceTimeUs(clip, f1, fps));
                const double perColumn = (us1 - us0) / n;
                const double speed = perColumn * L.pixelsPerFrame() / retime::frameUs(fps);
                if (std::abs(speed) < kMinAudibleSpeed)
                    continue; // muted
                if (speed > 0) {
                    ok = request(path, us0, perColumn, n, c0);
                } else {
                    // Reversed: the columns cover the source from us1 up to us0; the first
                    // column on screen is the last of them.
                    ok = request(path, us1, -perColumn, n, c0);
                    std::reverse(m_peaks.data() + c0, m_peaks.data() + c0 + n);
                    std::reverse(m_rms.data() + c0, m_rms.data() + c0 + n);
                    if (pitch) {
                        for (auto* v : {&m_bandLow, &m_bandMid, &m_bandHigh})
                            std::reverse(v->data() + c0, v->data() + c0 + n);
                    }
                }
            }
        }
    }
    p.setPen(color);
    if (!ok) {
        p.drawLine(QPointF(visible.left(), mid), QPointF(visible.right(), mid));
        return;
    }
    // Like Resolve: mirrored around the centre, linear in amplitude (0 dBFS = the full half
    // height, never normalised per clip), scaled by the clip's volume at each column (the
    // level line, keys included) and clipped at the top. The peaks are drawn in the waveform
    // colour, the RMS body over them a little lighter.
    const auto vol = clip.audio.values.constFind(keys::VolumeDb);
    const bool animated = vol != clip.audio.values.cend() && !vol->keys.isEmpty();
    const auto gainAt = [](double db) { return db <= -144.0 ? 0.0 : std::pow(10.0, db / 20.0); };
    const double constantGain
        = gainAt(vol == clip.audio.values.cend() ? keys::defaultValue(keys::VolumeDb) : vol->base);
    const double clipStart = double(clip.start);
    if (pitch) {
        // The outline is the peak; inside, from the centre out, bass, mids and highs in the
        // share of their RMS. m_lines: one third of the columns per colour.
        m_lines.resize(size_t(columns) * 3);
        size_t count[3] = {0, 0, 0};
        const double left = visible.left() + 0.5;
        for (int c = 0; c < columns; ++c) {
            const double gain = animated
                ? gainAt(vol->valueAtTime(L.xToFrame(left + c) - clipStart))
                : constantGain;
            const double a = std::clamp(double(m_peaks[size_t(c)]) * gain, 0.0, 1.0) * half;
            const float lo = m_bandLow[size_t(c)];
            const float mi = m_bandMid[size_t(c)] * kPitchMidGain;
            const float hi = m_bandHigh[size_t(c)] * kPitchHighGain;
            const float sum = lo + mi + hi;
            if (a < 0.5 || sum <= 0.0f)
                continue;
            // Drawn highs first (the whole height), mids over them, bass over both.
            const double reach[3] = {a * lo / sum, a * (lo + mi) / sum, a};
            for (int band = 0; band < 3; ++band) {
                if (reach[band] >= 0.5)
                    m_lines[size_t(band) * size_t(columns) + count[band]++]
                        = QLineF(left + c, mid - reach[band], left + c, mid + reach[band]);
            }
        }
        p.fillRect(visible, QColor(kPitchGround));
        const QRgb colors[3] = {kPitchLow, kPitchMid, kPitchHigh};
        for (int band = 2; band >= 0; --band) {
            p.setPen(QColor(colors[band]));
            p.drawLines(m_lines.data() + size_t(band) * size_t(columns), int(count[band]));
        }
        return;
    }
    // m_lines: the peak lines in [0, columns), the RMS lines in [columns, 2 * columns).
    m_lines.resize(size_t(columns) * 2);
    const double x0 = visible.left() + 0.5;
    for (int c = 0; c < columns; ++c) {
        const double gain
            = animated ? gainAt(vol->valueAtTime(L.xToFrame(x0 + c) - clipStart)) : constantGain;
        const double a = std::clamp(double(m_peaks[size_t(c)]) * gain, 0.0, 1.0) * half;
        const double r = std::clamp(double(m_rms[size_t(c)]) * gain, 0.0, 1.0) * half;
        m_lines[size_t(c)] = QLineF(x0 + c, mid - a, x0 + c, mid + a);
        m_lines[size_t(columns + c)] = QLineF(x0 + c, mid - r, x0 + c, mid + r);
    }
    // Columns too small to show are dropped.
    const auto tiny = [](const QLineF& l) { return l.y2() - l.y1() < 1.0; };
    const auto rmsBegin = m_lines.begin() + columns;
    const std::ptrdiff_t peakCount
        = std::remove_if(m_lines.begin(), rmsBegin, tiny) - m_lines.begin();
    const std::ptrdiff_t rmsCount = std::remove_if(rmsBegin, m_lines.end(), tiny) - rmsBegin;
    p.drawLines(m_lines.data(), int(peakCount));
    p.setPen(color.lighter(125));
    p.drawLines(m_lines.data() + columns, int(rmsCount));
    p.fillRect(QRectF(visible.left(), mid, visible.width(), 1), color.darker(130));
}

void TimelinePainter::paintVolumeLine(QPainter& p, const TimelinePaintInput& in,
    const ClipData& clip, const QRectF& clipRect, const QRectF& visible)
{
    namespace ll = levellines;
    const QRectF area = ll::levelArea(clipRect);
    if (area.isEmpty())
        return;
    const TimelineLayout& L = *in.layout;
    const auto it = clip.audio.values.constFind(keys::VolumeDb);
    const bool animated = it != clip.audio.values.cend() && !it->keys.isEmpty();
    const double clipStart = double(clip.start);
    m_lines.clear();
    if (!animated) {
        const double db = it == clip.audio.values.cend() ? 0.0 : it->base;
        const double y = ll::yForDb(area, db);
        m_lines.emplace_back(visible.left(), y, visible.right(), y);
    } else {
        // The exact curve (eases included), sampled every kStepPx over the visible part, so
        // what is drawn is what the hit test and the mixer use.
        constexpr double kStepPx = 2.0;
        double prevX = visible.left();
        double prevY = ll::yForDb(area, it->valueAtTime(L.xToFrame(prevX) - clipStart));
        for (double x = prevX + kStepPx; prevX < visible.right(); x += kStepPx) {
            x = std::min(x, visible.right());
            const double y = ll::yForDb(area, it->valueAtTime(L.xToFrame(x) - clipStart));
            m_lines.emplace_back(prevX, prevY, x, y);
            prevX = x;
            prevY = y;
        }
    }
    p.save();
    p.setClipRect(visible, Qt::IntersectClip);
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setPen(QPen(sc().levelLine, 1.3));
    p.drawLines(m_lines.data(), int(m_lines.size()));
    if (animated) {
        // Keys on the line: diamonds, selected ones filled with the selection colour. The
        // path string is built once (no allocation per key and paint).
        static const QString kVolumePath = levelops::volumePath();
        const bool anySelected = in.selectedKeys && !in.selectedKeys->isEmpty();
        for (const Keyframe& k : it->keys) {
            if (k.frame < 0 || k.frame >= clip.duration)
                continue;
            const double x = L.frameToX(clipStart + double(k.frame));
            if (x < visible.left() - ll::kKeyRadius || x > visible.right() + ll::kKeyRadius)
                continue;
            const bool sel = anySelected
                && in.selectedKeys->contains(KeyframeRef {clip.id, kVolumePath, k.frame});
            p.setPen(sc().shadow);
            p.setBrush(sel ? sc().selection : sc().levelLine);
            drawDiamond(p, QPointF(x, ll::yForDb(area, k.value)), ll::kKeyRadius + 0.5);
        }
        p.setBrush(Qt::NoBrush);
    }
    p.restore();
}

void TimelinePainter::paintFades(QPainter& p, const TimelinePaintInput& in, const ClipData& clip,
    const QRectF& r, const QRectF& visible)
{
    namespace ll = levellines;
    const TimelineLayout& L = *in.layout;
    const double ppf = L.pixelsPerFrame();
    const bool hovered = in.hoverClip == clip.id;
    if (clip.fadeInFrames <= 0 && clip.fadeOutFrames <= 0 && !hovered)
        return;
    p.save();
    p.setClipRect(visible, Qt::IntersectClip);
    p.setRenderHint(QPainter::Antialiasing, true);
    // The faded part: a shaded wedge from the corner to where the fade reaches full level,
    // its edge the fade curve: the fade's shape (spec 59), straight when linear. Audio gain
    // is sin of that shape (like crossfades); the line shows the shape for both kinds.
    const double top = r.top() + 1;
    const double bottom = r.bottom() - 1;
    const auto wedge = [&](bool head) {
        constexpr int kSteps = 24;
        QPolygonF poly;
        QPolygonF line;
        for (int i = 0; i <= kSteps; ++i)
            line << ll::fadeCurvePoint(clip, r, L, head, double(i) / kSteps);
        poly << QPointF(line.last().x(), top) << QPointF(line.first().x(), top);
        poly += line;
        p.setPen(Qt::NoPen);
        p.setBrush(withAlpha(sc().shadow, 90));
        p.drawPolygon(poly);
        p.setBrush(Qt::NoBrush);
        p.setPen(QPen(withAlpha(sc().bright, 200), 1.2));
        p.drawPolyline(line);
    };
    if (clip.fadeInFrames > 0)
        wedge(true);
    if (clip.fadeOutFrames > 0)
        wedge(false);
    if (hovered || clip.fadeInFrames > 0 || clip.fadeOutFrames > 0) {
        for (const bool head : {true, false}) {
            const QRectF h = ll::fadeHandleRect(clip, r, L, head);
            if (h.isEmpty() || (!hovered && (head ? clip.fadeInFrames : clip.fadeOutFrames) == 0))
                continue;
            p.setPen(sc().shadow);
            p.setBrush(sc().bright);
            p.drawRect(h.adjusted(0.5, 0.5, -0.5, -0.5));
            // The curve handle: a dot in the middle of the fade line.
            const QRectF dot = ll::fadeCurveHandleRect(clip, r, L, head);
            if (!dot.isEmpty()) {
                p.setPen(sc().shadow);
                p.setBrush(sc().bright);
                p.drawEllipse(dot.adjusted(0.5, 0.5, -0.5, -0.5));
            }
        }
    }
    p.restore();
}

void TimelinePainter::paintKeyframes(
    QPainter& p, const TimelinePaintInput& in, const ClipData& clip, const QRectF& r)
{
    const TimelineLayout& L = *in.layout;
    const double bandH = r.height() >= kMinBandRow ? bandHeightPx() : 0.0;
    const double y = r.bottom() - bandH - 5;
    const double left = std::max(r.left(), double(m_headerWidth)) - 4;
    const double right = std::min(r.right(), double(L.viewSize().width())) + 4;
    bool penSet = false;
    // Every parameter's keys, masks and grade included (spec 49.3).
    keyframeops::clipMarkFrames(clip, m_marks);
    for (const int64_t frame : m_marks) {
        const double x = L.frameToX(double(clip.start + frame));
        if (x < left || x > right)
            continue;
        if (!penSet) {
            p.setPen(sc().shadow);
            p.setBrush(sc().keyframe);
            p.setRenderHint(QPainter::Antialiasing, true);
            penSet = true;
        }
        drawDiamond(p, QPointF(x, y), 3.5);
    }
    if (penSet) {
        p.setRenderHint(QPainter::Antialiasing, false);
        p.setBrush(Qt::NoBrush);
    }
}

QRectF TimelinePainter::compBadgeRect(const QRectF& r, double viewRight, bool hasFx)
{
    return fxBadgeRect(r, viewRight).translated(hasFx ? -20 : 0, 0);
}

QRectF TimelinePainter::fxBadgeRect(const QRectF& r, double viewRight)
{
    constexpr double badgeW = 18;
    const double visLeft = std::max(r.left(), double(timelinemetrics::defaultHeaderWidth()));
    const double visRight = std::min(r.right(), viewRight);
    const double bandH = r.height() >= kMinBandRow ? bandHeightPx() : r.height();
    if (r.width() < 4 || visRight - visLeft <= 30 || bandH < 12)
        return {};
    return QRectF(visRight - badgeW - 3, r.bottom() - bandH + 2, badgeW, bandH - 4);
}

void TimelinePainter::paintTransitionBlock(QPainter& p, const QRectF& r, bool in, bool selected)
{
    // A bevelled block: light face, bright top/left edges, dark bottom/right edges and a
    // diagonal showing the direction of the blend.
    p.fillRect(r, withAlpha(mixColors(sc().transition, sc().bright, 0.6), 150));
    p.fillRect(QRectF(r.left(), r.top(), r.width(), 1), withAlpha(sc().bright, 200));
    p.fillRect(QRectF(r.left(), r.top(), 1, r.height()), withAlpha(sc().bright, 160));
    p.fillRect(QRectF(r.left(), r.bottom() - 1, r.width(), 1), withAlpha(sc().shadow, 160));
    p.fillRect(QRectF(r.right() - 1, r.top(), 1, r.height()), withAlpha(sc().shadow, 160));
    drawUncut(p, r, r, [&](QPainter& on) {
        on.setRenderHint(QPainter::Antialiasing, true);
        on.setPen(QPen(withAlpha(sc().shadow, 200), 1));
        if (in)
            on.drawLine(r.bottomLeft() + QPointF(1, -1), r.topRight() + QPointF(-1, 1));
        else
            on.drawLine(r.topLeft() + QPointF(1, 1), r.bottomRight() + QPointF(-1, -1));
        on.setRenderHint(QPainter::Antialiasing, false);
    }, true);
    if (selected) {
        // Same colour as a selected clip's outline.
        p.setPen(QPen(sc().selection, 2));
        p.setBrush(Qt::NoBrush);
        p.drawRect(r.adjusted(1, 1, -1, -1));
    }
}

void TimelinePainter::paintTransitions(QPainter& p, const TimelinePaintInput& in, int row,
    const TrackData& track, size_t first, size_t last)
{
    const TimelineLayout& L = *in.layout;
    // Transitions at a cut reach into the neighbour: look one clip further.
    const size_t from = first > 0 ? first - 1 : 0;
    const size_t to = std::min(track.clips.size(), last + 1);
    const QRect rr = L.rowRect(row);
    const double top = rr.top() + 3;
    const double h = rr.height() - 6;
    // Zoomed out, a short transition is still drawn a few pixels wide around its centre, so
    // it can be seen and clicked (TimelineWidget::transitionAt(), spec 48.4).
    auto blockRect = [top, h](double x0, double x1) {
        constexpr double kMinWidth = 4.0;
        if (x1 - x0 < kMinWidth) {
            const double centre = (x0 + x1) / 2.0;
            x0 = centre - kMinWidth / 2.0;
            x1 = centre + kMinWidth / 2.0;
        }
        return QRectF(x0, top, x1 - x0, h);
    };
    for (size_t i = from; i < to; ++i) {
        const ClipData& c = track.clips[i];
        // Animations: the transition blocks move with their clip's drawn edges.
        double dxIn = 0, dxOut = 0;
        if (in.anim && (c.transitionIn || c.transitionOut)) {
            const QRectF model = L.clipRect(row, c);
            const QRectF shown = shownRect(in, c.id, model);
            dxIn = shown.left() - model.left();
            dxOut = shown.right() - model.right();
        }
        if (c.transitionIn) {
            const bool touching = i > 0 && track.clips[i - 1].end() == c.start;
            const double d = double(c.transitionIn->duration);
            const double f0
                = touching ? double(c.start - c.transitionIn->framesBeforeCut()) : double(c.start);
            paintTransitionBlock(p, blockRect(L.frameToX(f0) + dxIn, L.frameToX(f0 + d) + dxIn),
                true, in.transition == TransitionRef {c.id, true});
        }
        if (c.transitionOut) {
            const bool touching = i + 1 < track.clips.size() && track.clips[i + 1].start == c.end();
            const double d = double(c.transitionOut->duration);
            const double f1 = touching ? double(c.end() - c.transitionOut->framesBeforeCut()) + d
                                       : double(c.end());
            paintTransitionBlock(p, blockRect(L.frameToX(f1 - d) + dxOut, L.frameToX(f1) + dxOut),
                false, in.transition == TransitionRef {c.id, false});
        }
    }
}

// ---- Animations (only while TimelineAnimator runs) ----

QRectF TimelinePainter::shownRect(const TimelinePaintInput& in, quint64 clipId, QRectF rect)
{
    if (in.anim)
        in.anim->displayClip(clipId, rect, *in.layout);
    return rect;
}

void TimelinePainter::paintAnimatedClip(QPainter& p, const TimelinePaintInput& in, int row,
    const TrackData& track, const ClipData& clip)
{
    QRectF r = in.layout->clipRect(row, clip);
    const double opacity = in.anim->displayClip(clip.id, r, *in.layout);
    if (opacity >= 1.0) {
        paintClip(p, in, row, track, clip);
        return;
    }
    p.setOpacity(opacity);
    paintClip(p, in, row, track, clip);
    p.setOpacity(1.0);
}

void TimelinePainter::paintGhosts(QPainter& p, const TimelinePaintInput& in, TrackRef track)
{
    // Painted like clips (paintClip() finds a ghost's rect by id), on a track of the right
    // type so they keep their colours.
    static const TrackData kGhostTracks[3] = {
        [] {
            TrackData t;
            t.type = TrackType::Video;
            return t;
        }(),
        [] {
            TrackData t;
            t.type = TrackType::Audio;
            return t;
        }(),
        [] {
            TrackData t;
            t.type = TrackType::Subtitle;
            return t;
        }(),
    };
    const TimelineLayout& L = *in.layout;
    for (const TimelineAnimator::Ghost& g : in.anim->ghosts()) {
        if (!(g.track == track))
            continue;
        const double x0 = L.frameToX(g.start);
        const double x1 = L.frameToX(g.end);
        if (x1 < m_headerWidth || x0 > L.viewSize().width())
            continue;
        paintAnimatedClip(p, in, -1, kGhostTracks[int(track.type)], g.clip);
    }
}

void TimelinePainter::paintAnimationOverlays(QPainter& p, const TimelinePaintInput& in)
{
    const TimelineLayout& L = *in.layout;
    // Blade / trim flashes: a soft highlight-colour glow with a thin core line, wiping down the
    // clip row and easing out. Palette highlight only, no white or yellow.
    for (const TimelineAnimator::FlashView& f : in.anim->flashes()) {
        const QRect rr = L.rowRect(L.rowOf(f.track));
        if (rr.isEmpty() || f.strength <= 0.0)
            continue;
        const double x = std::round(L.frameToX(double(f.frame))) + 0.5;
        const double h = (rr.height() - 2) * f.wipe;
        QLinearGradient glow(x - 6, 0, x + 6, 0);
        const QColor edge = withAlpha(sc().highlight, 0);
        const QColor mid = withAlpha(sc().highlight, int(std::lround(90 * f.strength)));
        glow.setColorAt(0.0, edge);
        glow.setColorAt(0.5, mid);
        glow.setColorAt(1.0, edge);
        p.fillRect(QRectF(x - 6, rr.top() + 1, 12, h), glow);
        p.fillRect(QRectF(x - 0.75, rr.top() + 1, 1.5, h),
            withAlpha(
                mixColors(sc().highlight, sc().bright, 0.35), int(std::lround(200 * f.strength))));
    }
}

// ---- Overlays (drawn above clips, below headers/ruler) ----

void TimelinePainter::paintOverlays(QPainter& p, const TimelinePaintInput& in)
{
    const TimelineLayout& L = *in.layout;
    const TimelineOverlay& o = *in.overlay;
    const QSize view = L.viewSize();
    clipTo(p, QRect(
        m_headerWidth, rulerHeight(), view.width() - m_headerWidth, view.height() - rulerHeight()));

    for (const TimelineGhost& g : o.ghosts) {
        const QRect rr = g.row >= 0 ? L.rowRect(g.row) : g.band;
        if (rr.isEmpty())
            continue;
        const double x0 = L.frameToX(double(g.start));
        const double x1 = L.frameToX(double(g.start + g.duration));
        const QRectF r(x0, rr.top() + 1, std::max(2.0, x1 - x0), rr.height() - 2);
        p.fillRect(r, withAlpha(m_text, 46));
        p.setPen(QPen(withAlpha(m_text, 190), 1, Qt::DashLine));
        p.setBrush(Qt::NoBrush);
        p.drawRect(r.adjusted(0.5, 0.5, -0.5, -0.5));
        if (r.width() > 30) {
            p.setFont(m_smallFont);
            p.setPen(m_text);
            p.drawText(QPointF(std::max(x0, double(m_headerWidth)) + 5, r.top() + m_fontAscent + 2),
                g.name);
        }
    }
    if (o.dropClip) {
        if (const auto loc = editops::findClip(*in.data, o.dropClip)) {
            const int row = L.rowOf(loc->track);
            const ClipData& c = in.data->track(loc->track)->clips[size_t(loc->clipIndex)];
            p.setPen(QPen(m_accent, 2));
            p.setBrush(withAlpha(m_accent, 40));
            p.drawRect(shownRect(in, c.id, L.clipRect(row, c)).adjusted(1, 1, -1, -1));
            p.setBrush(Qt::NoBrush);
        }
    }
    if (o.dropTransitionRow >= 0) {
        const QRect rr = L.rowRect(o.dropTransitionRow);
        const double x0 = L.frameToX(double(o.dropTransitionFrom));
        const double x1 = L.frameToX(double(o.dropTransitionTo));
        paintTransitionBlock(
            p, QRectF(x0, rr.top() + 3, std::max(4.0, x1 - x0), rr.height() - 6), true);
        p.setPen(QPen(m_accent, 2));
        p.drawRect(QRectF(x0, rr.top() + 3, std::max(4.0, x1 - x0), rr.height() - 6));
    }
    if (in.gapRow >= 0 && in.gapEnd > in.gapStart) {
        const QRect rr = L.rowRect(in.gapRow);
        const double x0 = L.frameToX(double(in.gapStart));
        const double x1 = L.frameToX(double(in.gapEnd));
        const QRectF r(x0, rr.top() + 2, std::max(2.0, x1 - x0), rr.height() - 4);
        p.fillRect(r, withAlpha(m_accent, 55));
        p.setPen(QPen(m_accent, 1));
        p.drawRect(r.adjusted(0.5, 0.5, -0.5, -0.5));
    }
    // Selected edit point: a thick bracket on the selected side(s) of the cut. Animations:
    // it widens and brightens once when selected or trimmed (TimelineAnimator::editPulse()).
    const double pulse = in.anim ? in.anim->editPulse() : 0.0;
    const double bracketW = 3.0 + 1.5 * pulse;
    const QColor bracket
        = pulse > 0.0 ? mixColors(sc().snap, sc().highlight, 0.6 * pulse) : sc().snap;
    QVector<std::pair<quint64, quint64>> edits {{in.editTailClip, in.editHeadClip}};
    edits += in.moreEdits;
    for (const auto& [tailClip, headClip] : std::as_const(edits)) {
        for (const quint64 id : {tailClip, headClip}) {
            if (!id)
                continue;
            const auto loc = editops::findClip(*in.data, id);
            if (!loc)
                continue;
            const int row = L.rowOf(loc->track);
            const ClipData& c = in.data->track(loc->track)->clips[size_t(loc->clipIndex)];
            const QRectF cr = shownRect(in, c.id, L.clipRect(row, c));
            const bool tail = id == tailClip;
            const double x = tail ? cr.right() - bracketW : cr.left();
            p.fillRect(QRectF(x, cr.top(), bracketW, cr.height()), bracket);
        }
    }
    if (o.bladeFrame && o.bladeRow >= 0) {
        const QRect rr = L.rowRect(o.bladeRow);
        const double x = std::round(L.frameToX(double(*o.bladeFrame))) + 0.5;
        p.setPen(QPen(sc().playhead, 1, Qt::DashLine));
        p.drawLine(QPointF(x, rr.top()), QPointF(x, rr.bottom()));
    }
    if (in.anim) {
        // Snap indicator fading in / out.
        if (const auto snap = in.anim->snapLine(o.snapFrame)) {
            const double x = std::round(L.frameToX(double(snap->first))) + 0.5;
            p.setPen(QPen(withAlpha(sc().snap, int(std::lround(255 * snap->second))), 1));
            p.drawLine(QPointF(x, rulerHeight()), QPointF(x, view.height()));
        }
    } else if (o.snapFrame) {
        const double x = std::round(L.frameToX(double(*o.snapFrame))) + 0.5;
        p.setPen(QPen(sc().snap, 1));
        p.drawLine(QPointF(x, rulerHeight()), QPointF(x, view.height()));
    }
    draginfo::paint(p, o.dragInfo, m_smallFont,
        QRect(
            m_headerWidth, rulerHeight(), view.width() - m_headerWidth, view.height() - rulerHeight()));
    clipTo(p, QRect(QPoint(0, 0), view));
}

// ---- Headers ----

namespace {

/// Auto select (Resolve's "<|>" button): two chevrons around a vertical bar with a cap.
void paintAutoSelectGlyph(QPainter& p, const QRect& r, const QColor& color)
{
    const QPointF c = QRectF(r).center();
    p.save();
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setBrush(Qt::NoBrush);
    if (style::resolveLook()) {
        // Kinoklip icon set: four corner brackets round a centre dot (a selection target).
        p.setPen(QPen(color, 1.3, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        QPainterPath path;
        for (const int sx : {-1, 1}) {
            for (const int sy : {-1, 1}) {
                path.moveTo(c.x() + sx * 6.0, c.y() + sy * 2.6);
                path.lineTo(c.x() + sx * 6.0, c.y() + sy * 6.0);
                path.lineTo(c.x() + sx * 2.6, c.y() + sy * 6.0);
            }
        }
        p.drawPath(path);
        p.setPen(Qt::NoPen);
        p.setBrush(color);
        p.drawEllipse(c, 1.5, 1.5);
        p.restore();
        return;
    }
    p.setPen(QPen(color, 1.2, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    QPainterPath path;
    path.moveTo(c.x() - 4.4, c.y() - 2.8); // left chevron
    path.lineTo(c.x() - 7.0, c.y());
    path.lineTo(c.x() - 4.4, c.y() + 2.8);
    path.moveTo(c.x() + 4.4, c.y() - 2.8); // right chevron
    path.lineTo(c.x() + 7.0, c.y());
    path.lineTo(c.x() + 4.4, c.y() + 2.8);
    path.moveTo(c.x(), c.y() - 4.2); // bar
    path.lineTo(c.x(), c.y() + 4.2);
    path.moveTo(c.x() - 1.4, c.y() - 4.2); // caps
    path.lineTo(c.x() + 1.4, c.y() - 4.2);
    path.moveTo(c.x() - 1.4, c.y() + 4.2);
    path.lineTo(c.x() + 1.4, c.y() + 4.2);
    p.drawPath(path);
    p.restore();
}

/// Track enable (Resolve's film strip button): a rounded frame with perforations.
void paintFilmGlyph(QPainter& p, const QRect& r, const QColor& color)
{
    const QRectF f = QRectF(r).adjusted(3.5, 4.5, -3.5, -4.5);
    p.save();
    p.setRenderHint(QPainter::Antialiasing, true);
    if (style::resolveLook()) {
        // Kinoklip icon set: a rounded frame with a small play triangle (the track plays).
        p.setPen(QPen(color, 1.3, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p.setBrush(Qt::NoBrush);
        p.drawRoundedRect(f, 2.2, 2.2);
        const QPointF m = f.center();
        p.setBrush(color);
        p.drawPolygon(QPolygonF({{m.x() - 1.8, m.y() - 2.4}, {m.x() + 2.4, m.y()}, {m.x() - 1.8, m.y() + 2.4}}));
        p.restore();
        return;
    }
    // Resolve's enable glyph is drawn in outline: the strip's edge, the frame window, and
    // the perforations as small dots down both sides.
    p.setPen(QPen(color, 1.1));
    p.setBrush(Qt::NoBrush);
    p.drawRoundedRect(f, 1.5, 1.5);
    p.drawRect(QRectF(f.left() + 3.0, f.top() + 1.6, f.width() - 6.0, f.height() - 3.2));
    p.setPen(Qt::NoPen);
    p.setBrush(color);
    for (int i = 0; i < 3; ++i) {
        const double y = f.top() + 1.4 + i * (f.height() - 3.2) / 2.0;
        p.drawRect(QRectF(f.left() + 0.9, y, 1.2, 0.9));
        p.drawRect(QRectF(f.right() - 2.1, y, 1.2, 0.9));
    }
    p.restore();
}

/// Sync lock: two arrows chasing each other round a circle (the usual "in sync" symbol).
void paintSyncGlyph(QPainter& p, const QRect& r, const QColor& color)
{
    const QPointF c = QRectF(r).center();
    constexpr double radius = 4.2;
    p.save();
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setBrush(Qt::NoBrush);
    p.setPen(QPen(color, 1.4, Qt::SolidLine, Qt::RoundCap));
    const QRectF circle(c.x() - radius, c.y() - radius, 2 * radius, 2 * radius);
    p.drawArc(circle, 20 * 16, 130 * 16);
    p.drawArc(circle, 200 * 16, 130 * 16);
    // Arrow heads at the arcs' ends (counter-clockwise ends at 150 and 330 degrees).
    p.setPen(Qt::NoPen);
    p.setBrush(color);
    for (const double deg : {150.0, 330.0}) {
        const double a = deg * M_PI / 180.0;
        const QPointF tip(c.x() + radius * std::cos(a), c.y() - radius * std::sin(a));
        const QPointF dir(std::sin(a), std::cos(a)); // counter-clockwise tangent
        const QPointF out(std::cos(a), -std::sin(a));
        QPolygonF head;
        head << tip + dir * 2.6 << tip + out * 2.0 - dir * 0.4 << tip - out * 2.0 - dir * 0.4;
        p.drawPolygon(head);
    }
    p.restore();
}

} // namespace

void TimelinePainter::paintHeaders(QPainter& p, const TimelinePaintInput& in)
{
    const TimelineLayout& L = *in.layout;
    const QSize view = L.viewSize();
    clipTo(p, QRect(0, rulerHeight(), m_headerWidth, view.height() - rulerHeight()));
    p.fillRect(QRect(0, rulerHeight(), m_headerWidth, view.height()),
        m_r21 ? m_window.darker(121) : m_window.darker(108));
    if (!L.audioHidden())
        paintDivider(p, QRect(0, L.dividerY(), m_headerWidth, sectionGap()));

    const QFontMetrics smallMetrics(m_smallFont);
    for (int row = 0; row < int(L.rows().size()); ++row) {
        const QRect r = L.rowRect(row);
        if (r.bottom() < rulerHeight() || r.top() > view.height())
            continue;
        const TrackRef ref = L.rows()[size_t(row)].ref;
        const TrackData& track = *in.data->track(ref);
        const bool video = ref.type == TrackType::Video;
        const bool subtitle = ref.type == TrackType::Subtitle;
        const QColor strip = video ? sc().videoTrack
            : subtitle             ? sc().subtitleTrack
                                   : sc().audioTrack;
        p.fillRect(QRect(0, r.top(), m_headerWidth, r.height()),
            m_r21 ? m_window.darker(121) : m_window);
        p.fillRect(QRect(0, r.top(), 3, r.height()), strip);
        if (m_r21)
            p.fillRect(QRect(0, r.top(), m_headerWidth, 1), m_hline);
        else
            p.fillRect(QRect(0, r.bottom(), m_headerWidth, 1), m_line);

        // R21 cell lines: one down the left of the row, and under the top row (patch and
        // buttons) with two short ones around the patch.
        if (m_r21 && L.nameBelowButtons(row)) {
            const int cell = headerPatchH() + 8;
            p.fillRect(QRect(11, r.top(), 1, r.height()), m_hline);
            p.fillRect(QRect(headerPatchX() - 4, r.top(), 1, cell), m_hline);
            p.fillRect(QRect(headerPatchX() + headerPatchW() + 3, r.top(), 1, cell), m_hline);
            p.fillRect(QRect(11, r.top() + cell, m_headerWidth - 12, 1), m_hline);
        }

        // Destination patch with the short name ("V1"). Resolve paints the active destination
        // as a dark red plate with a red outline; an inactive one is a plain dark plate.
        const QRect patch = L.headerButtonRect(row, HeaderButton::Target);
        // Subtitle tracks have no source patch: their label is never "targeted".
        const bool targeted = !subtitle && (video ? in.targetVideo : in.targetAudio) == ref.index;
        const QColor patchColor = mixColors(m_window, sc().negative, m_r21 ? 0.17 : 0.40);
        p.setRenderHint(QPainter::Antialiasing, true);
        p.setPen(targeted ? mixColors(m_window, sc().negative, m_r21 ? 0.58 : 0.75)
                          : m_line.lighter(220));
        p.setBrush(targeted ? patchColor : m_window.darker(125));
        p.drawRoundedRect(QRectF(patch).adjusted(0.5, 0.5, -0.5, -0.5), 3, 3);
        p.setRenderHint(QPainter::Antialiasing, false);
        p.setFont(m_boldFont);
        p.setPen(m_text);
        const QString shortName = (video             ? QStringLiteral("V")
                                          : subtitle ? QStringLiteral("ST")
                                                     : QStringLiteral("A"))
            + QString::number(ref.index + 1);
        p.drawText(patch, Qt::AlignCenter, shortName);

        // Buttons from the right.
        const QColor buttonFace
            = m_r21 ? mixColors(m_window.darker(121), m_text, 0.15) : m_window.darker(118);
        const QColor toggledFace = mixColors(buttonFace, m_text, 0.12);
        int buttonsLeft = m_headerWidth;
        for (HeaderButton b : L.buttonsFor(ref.type)) {
            const QRect br = L.headerButtonRect(row, b);
            buttonsLeft = std::min(buttonsLeft, br.left());
            bool on = false;
            QColor onColor;
            const QPixmap* icon = nullptr;
            switch (b) {
            case HeaderButton::Lock:
                on = track.locked;
                onColor = sc().locked;
                icon = on ? &m_iconLock : &m_iconUnlock;
                break;
            case HeaderButton::Visible:
                // Painted film glyph (Resolve's track enable): bright while the track is on.
                on = !track.enabled;
                onColor = m_window.darker(118);
                break;
            case HeaderButton::Mute:
                on = track.muted;
                onColor = sc().muted;
                break;
            case HeaderButton::Solo:
                on = track.solo;
                onColor = sc().soloed;
                break;
            case HeaderButton::AutoSelect:
                on = track.autoSelect;
                onColor = toggledFace;
                break;
            case HeaderButton::SyncLock:
                on = track.syncLock;
                onColor = toggledFace;
                break;
            case HeaderButton::Automation:
                on = in.automationOpen && in.automationOpen->contains(track.id);
                onColor = toggledFace;
                break;
            case HeaderButton::Arm:
                on = std::find(in.voiceOver.armedTracks.begin(), in.voiceOver.armedTracks.end(),
                         track.id)
                != in.voiceOver.armedTracks.end();
                onColor = in.voiceOver.recording ? sc().negative : sc().negative.darker(130);
                break;
            default:
                break;
            }
            // The painted toggles (enable, auto select, sync lock) show their state by the
            // glyph's brightness; their plate only lifts a little when active.
            // Like Resolve, lock, auto select, enable and sync lock are bare glyphs on the
            // header (no plate); only the lettered buttons (S, M, R) and the automation
            // button sit on a small rounded tile.
            const bool painted = b == HeaderButton::Visible || b == HeaderButton::SyncLock
                || b == HeaderButton::AutoSelect;
            const bool bare = painted || b == HeaderButton::Lock;
            const bool active = b == HeaderButton::Visible ? !on : on;
            if (!bare) {
                p.setRenderHint(QPainter::Antialiasing, true);
                p.setPen(Qt::NoPen);
                p.setBrush(on ? onColor : buttonFace);
                if (m_r21)
                    p.drawRoundedRect(QRectF(br).adjusted(2.5, 2.5, -2.5, -2.5), 3.0, 3.0);
                else
                    p.drawRoundedRect(QRectF(br).adjusted(0.5, 0.5, -0.5, -0.5), 3.0, 3.0);
                p.setBrush(Qt::NoBrush);
                p.setRenderHint(QPainter::Antialiasing, false);
            }
            const QColor glyph = active ? m_text : m_glyphOff;
            if (icon && !icon->isNull()) {
                const double dpr = icon->devicePixelRatio();
                const QSizeF s = QSizeF(icon->size()) / dpr;
                const bool faded = b == HeaderButton::Lock && !on;
                if (b == HeaderButton::Lock && on) {
                    // Locked: a small plate in the locked colour behind the padlock.
                    p.setRenderHint(QPainter::Antialiasing, true);
                    p.setPen(Qt::NoPen);
                    p.setBrush(sc().locked);
                    p.drawRoundedRect(QRectF(br).adjusted(2.5, 2.5, -2.5, -2.5), 3.0, 3.0);
                    p.setBrush(Qt::NoBrush);
                    p.setRenderHint(QPainter::Antialiasing, false);
                }
                const double oldOpacity = p.opacity();
                if (faded)
                    p.setOpacity(oldOpacity * m_offOpacity);
                p.drawPixmap(QPointF(br.center().x() - s.width() / 2 + 0.5,
                                 br.center().y() - s.height() / 2 + 0.5),
                    *icon);
                p.setOpacity(oldOpacity);
            }
            if (b == HeaderButton::Arm) {
                p.setFont(m_boldFont);
                const bool usable = in.voiceOver.present && in.voiceOver.available;
                p.setPen(on ? sc().textOn(onColor) : usable ? m_text : sc().textDisabled);
                p.drawText(br, Qt::AlignCenter, qtr("R"));
                if (on) {
                    // Input level of the armed track: a thin bar along the header's foot.
                    const QRect bar(46, r.bottom() - 5, m_headerWidth - 46 - 8, 3);
                    p.fillRect(bar, m_window.darker(150));
                    // dBFS scale, -48 dB at the left edge; red above -6, yellow above -18.
                    const double db = in.voiceOver.peak > 0.0f
                        ? 20.0 * std::log10(double(in.voiceOver.peak))
                        : -96.0;
                    const double level = std::clamp((db + 48.0) / 48.0, 0.0, 1.0);
                    p.fillRect(QRect(bar.left(), bar.top(), int(level * bar.width()), bar.height()),
                        db > -6.0        ? sc().negative
                            : db > -18.0 ? sc().neutral
                                         : sc().positive);
                    if (in.voiceOver.clipped)
                        p.fillRect(QRect(bar.right() - 3, bar.top() - 1, 4, bar.height() + 2),
                            sc().negative);
                }
            }
            if (b == HeaderButton::Mute || b == HeaderButton::Solo) {
                // Resolve prints the letter: M and S, bright while on.
                p.setFont(m_boldFont);
                p.setPen(on ? sc().textOn(onColor) : mixColors(m_window, m_text, 0.55));
                p.drawText(br, Qt::AlignCenter, b == HeaderButton::Mute ? qtr("M") : qtr("S"));
            }
            if (b == HeaderButton::SyncLock)
                paintSyncGlyph(p, br, glyph);
            if (b == HeaderButton::Visible)
                paintFilmGlyph(p, br, glyph);
            if (b == HeaderButton::AutoSelect)
                paintAutoSelectGlyph(p, br, glyph);
            if (painted && !active) {
                // Off: a diagonal strike through the glyph, with a gap in the picture.
                p.setRenderHint(QPainter::Antialiasing, true);
                const QPointF c = QRectF(br).center();
                p.setPen(QPen(m_window, 3.5, Qt::SolidLine, Qt::RoundCap));
                p.drawLine(c + QPointF(-6, 6), c + QPointF(6, -6));
                p.setPen(QPen(glyph, 1.5, Qt::SolidLine, Qt::RoundCap));
                p.drawLine(c + QPointF(-6, 6), c + QPointF(6, -6));
                p.setRenderHint(QPainter::Antialiasing, false);
            }
            if (b == HeaderButton::Automation) {
                // Painted glyph: a curve with a point on it.
                p.setRenderHint(QPainter::Antialiasing, true);
                p.setPen(QPen(glyph, 1.5));
                p.setBrush(Qt::NoBrush);
                QPainterPath path;
                path.moveTo(br.left() + 3, br.bottom() - 5);
                path.cubicTo(br.left() + 7, br.bottom() - 5, br.left() + 8, br.top() + 5,
                    br.right() - 3, br.top() + 5);
                p.drawPath(path);
                p.setBrush(p.pen().color());
                p.drawEllipse(QPointF(br.center().x(), br.center().y()), 1.8, 1.8);
                p.setRenderHint(QPainter::Antialiasing, false);
                p.setBrush(Qt::NoBrush);
            }
        }

        // Track name, then the clip count on the second line if there is room. With the
        // buttons on the second line (Audio page) the name runs up to the meter.
        const bool twoLines = L.twoLineHeader(row);
        const bool nameBelow = L.nameBelowButtons(row);
        const int nameLeft = patch.right() + 8;
        const int nameRight = twoLines ? m_headerWidth - 4 - kHeaderMeterWidth : buttonsLeft;
        const int nameRoom = nameRight - 6 - nameLeft;
        const QString name = track.name.isEmpty() ? (video             ? qtr("Video %1")
                                                            : subtitle ? qtr("Subtitle %1")
                                                                       : qtr("Audio %1"))
                                                        .arg(ref.index + 1)
                                                  : track.name;
        if (nameBelow) {
            // Resolve: the name has a line of its own under the patch and buttons, bold.
            const QRect nr = L.headerNameRect(row);
            const QFont nameFont = uifonts::font(uifonts::Role::SmallEmphasis, m_font);
            p.setFont(nameFont);
            p.setPen(m_text);
            const QFontMetrics boldMetrics(nameFont);
            const bool audioPageHdr = L.audioPageHeaders() && ref.type == TrackType::Audio;
            // Audio channel layout ("2.0" = stereo): at the right of the patch row, or of the
            // name line when the buttons reach that far.
            const QString layout = video || subtitle || audioPageHdr ? QString()
                : track.mix.mono                                     ? QStringLiteral("1.0")
                                                                     : QStringLiteral("2.0");
            const int layoutWidth = layout.isEmpty() ? 0 : smallMetrics.horizontalAdvance(layout);
            int buttonsRight = 0;
            for (HeaderButton b : L.buttonsFor(ref.type))
                buttonsRight = std::max(buttonsRight, L.headerButtonRect(row, b).right());
            const bool layoutOnNameLine = buttonsRight + 4 > m_headerWidth - 8 - layoutWidth;
            const int nameWidth = layoutWidth > 0 && layoutOnNameLine
                ? std::min(nr.width(), m_headerWidth - 8 - layoutWidth - 6 - nr.left())
                : nr.width();
            p.drawText(QPointF(nr.left(), nr.center().y() + boldMetrics.ascent() / 2.0 - 1),
                boldMetrics.elidedText(name, Qt::ElideRight, nameWidth));
            if (r.height() - L.rows()[size_t(row)].laneHeight >= kClipCountMinHeight
                && !audioPageHdr) {
                // The clip count under the name, dim.
                p.setFont(m_smallFont);
                p.setPen(m_textDim);
                const QString count = track.clips.size() == 1
                    ? qtr("1 Clip")
                    : qtr("%1 Clips").arg(track.clips.size());
                p.drawText(QPointF(nr.left(), nr.bottom() + m_fontAscent - 2), count);
            }
            if (!layout.isEmpty()) {
                p.setFont(m_smallFont);
                p.setPen(m_textDim);
                const QRect line = layoutOnNameLine ? nr : patch;
                p.drawText(QRect(0, line.top(), m_headerWidth - 8, line.height()),
                    Qt::AlignVCenter | Qt::AlignRight, layout);
            }
        } else if (nameRoom > 10) {
            p.setFont(m_smallFont);
            p.setPen(m_text);
            p.drawText(QPointF(nameLeft, patch.center().y() + m_fontAscent / 2.0 - 1),
                smallMetrics.elidedText(name, Qt::ElideRight, nameRoom));
        }
        const bool audioPage = L.audioPageHeaders() && ref.type == TrackType::Audio;
        if (r.height() >= 44 && !nameBelow) {
            p.setFont(m_smallFont);
            p.setPen(m_textDim);
            // Audio page: the channel format instead of the clip count.
            const QString second = audioPage ? (track.mix.mono ? qtr("Mono") : qtr("Stereo"))
                : track.clips.size() == 1    ? qtr("1 Clip")
                                             : qtr("%1 Clips").arg(track.clips.size());
            // Two-line headers: left of the buttons, centred on their line.
            const double baseline = twoLines
                ? L.headerButtonRect(row, HeaderButton::Mute).center().y() + m_fontAscent / 2.0 - 1
                : patch.bottom() + 6 + m_fontAscent;
            if (!twoLines || smallMetrics.horizontalAdvance(second) + 12 < buttonsLeft - 4)
                p.drawText(QPointF(12, baseline), second);
        }
        if (audioPage && in.headerMeter) {
            // Level meter at the header's right edge (scheme zone colours, like the mixer).
            const QRect m = L.headerMeterRect(row);
            const auto [leftDb, rightDb] = (*in.headerMeter)(track.id);
            const int bars = track.mix.mono ? 1 : 2;
            const int w = bars == 1 ? m.width() : (m.width() - 1) / 2;
            const float levels[2] = {leftDb, rightDb};
            for (int b = 0; b < bars; ++b) {
                const QRect bar(m.left() + b * (w + 1), m.top(), w, m.height());
                p.fillRect(bar, m_window.darker(150));
                const double t = std::clamp((double(levels[b]) + 60.0) / 60.0, 0.0, 1.0);
                const int h = int(t * bar.height());
                if (h > 0) {
                    const QColor c = levels[b] > -6.0f ? sc().negative
                        : levels[b] > -18.0f           ? sc().neutral
                                                       : sc().positive;
                    p.fillRect(QRect(bar.left(), bar.bottom() - h + 1, bar.width(), h), c);
                }
            }
        }
    }
    clipTo(p, QRect(QPoint(0, 0), view));
    p.fillRect(QRect(m_headerWidth - 1, rulerHeight(), 1, view.height()), m_r21 ? m_hline : m_line);
}

// ---- Ruler ----

void TimelinePainter::paintRuler(QPainter& p, const TimelinePaintInput& in)
{
    const TimelineLayout& L = *in.layout;
    const TimelineData& d = *in.data;
    const int width = L.viewSize().width();
    const QColor bg = sc().ruler;
    p.fillRect(QRect(0, 0, width, rulerHeight()), bg);

    // Top-left corner: playhead timecode.
    p.fillRect(m_r21 ? QRect(0, 0, m_headerWidth, rulerHeight() - 1)
                     : QRect(0, 0, m_headerWidth, rulerHeight()),
        m_r21 ? m_window.darker(121) : bg);
    const QFont tcFont = uifonts::font(uifonts::Role::Timecode, m_font);
    p.setFont(tcFont);
    p.setPen(m_timecode);
    if (!m_r21)
        p.drawText(QRect(10, 0, m_headerWidth - 14, rulerHeight()), Qt::AlignVCenter | Qt::AlignLeft,
            timecode::formatRecord(in.playhead, d));
    else if (in.cornerTimecode)
        p.drawText(QRect(0, 0, m_headerWidth - 1, rulerHeight() - 1), Qt::AlignCenter,
            timecode::formatRecord(in.playhead, d));

    clipTo(p, QRect(m_headerWidth, 0, width - m_headerWidth, rulerHeight()));
    // In/out shading.
    if (d.markIn >= 0 || d.markOut >= 0) {
        const double x0 = d.markIn >= 0 ? L.frameToX(double(d.markIn)) : m_headerWidth;
        const double x1 = d.markOut >= 0 ? L.frameToX(double(d.markOut)) : width;
        QColor shade = m_accent;
        shade.setAlpha(70);
        p.fillRect(QRectF(x0, rulerHeight() - 9, x1 - x0, 9), shade);
        p.setPen(m_accent.lighter(130));
        // Bracket-like edges in the lower half, clear of the labels.
        const QColor edge = m_accent.lighter(120);
        if (d.markIn >= 0) {
            p.fillRect(QRectF(x0, rulerHeight() - 14, 2, 14), edge);
            p.fillRect(QRectF(x0, rulerHeight() - 14, 6, 2), edge);
        }
        if (d.markOut >= 0) {
            p.fillRect(QRectF(x1 - 2, rulerHeight() - 14, 2, 14), edge);
            p.fillRect(QRectF(x1 - 6, rulerHeight() - 14, 6, 2), edge);
        }
    }

    const int fpsInt = std::max(1, timecode::framesPerSecond(d.fps));
    const double ppf = L.pixelsPerFrame();
    const int64_t major = majorTickFrames(ppf, fpsInt);
    const int64_t minor = minorTickFrames(major, ppf);
    const auto [f0, f1] = L.visibleFrames();
    // R21: ticks hang from the top of the ruler. Minor ticks are short and faint; a major tick
    // is 2 px wide, bright at the top and fading out over 24 px; the label sits right of it.
    m_lines.clear();
    if (!m_r21) {
        // Without the Resolve look the ticks stand on the bottom of the ruler.
        if (minor > 0) {
            for (int64_t f = (f0 / minor) * minor; f <= f1; f += minor) {
                const double x = std::round(L.frameToX(double(f))) + 0.5;
                m_lines.emplace_back(x, rulerHeight() - (f % major == 0 ? 12 : 5), x, rulerHeight());
            }
        } else {
            for (int64_t f = (f0 / major) * major; f <= f1; f += major) {
                const double x = std::round(L.frameToX(double(f))) + 0.5;
                m_lines.emplace_back(x, rulerHeight() - 12, x, rulerHeight());
            }
        }
        p.setPen(m_textDim);
        p.drawLines(m_lines.data(), int(m_lines.size()));
        p.setFont(uifonts::font(uifonts::Role::Ruler, m_font));
        p.setPen(m_text);
        for (int64_t f = std::max<int64_t>(0, (f0 / major - 1) * major); f <= f1; f += major) {
            const double x = std::round(L.frameToX(double(f)));
            p.drawText(QPointF(x + 4, 11), timecode::formatRecord(f, d));
        }
    } else {
    if (minor > 0) {
        for (int64_t f = (f0 / minor) * minor; f <= f1; f += minor) {
            if (f % major == 0)
                continue;
            const double x = std::round(L.frameToX(double(f))) + 0.5;
            m_lines.emplace_back(x, 0, x, 9);
        }
    }
    p.setPen(mixColors(m_window, m_text, 0.1));
    p.drawLines(m_lines.data(), int(m_lines.size()));
    QLinearGradient fade(0, 0, 0, 24);
    fade.setColorAt(0, mixColors(m_window, m_text, 0.32));
    fade.setColorAt(1, m_window);
    const QBrush fadeBrush(fade);
    for (int64_t f = (f0 / major) * major; f <= f1; f += major) {
        const double x = std::round(L.frameToX(double(f)));
        p.fillRect(QRectF(x, 0, 2, 24), fadeBrush);
    }
    p.setFont(uifonts::font(uifonts::Role::Ruler, m_font));
    p.setPen(mixColors(m_window, m_text, 0.5));
    // Start one step early so a label whose tick is just off-screen still shows its text.
    for (int64_t f = std::max<int64_t>(0, (f0 / major - 1) * major); f <= f1; f += major) {
        const double x = std::round(L.frameToX(double(f)));
        p.drawText(QPointF(x + 6, 23), timecode::formatRecord(f, d));
    }
    }

    // Render cache status: a thin bar along the top of the ruler, red where a section needs
    // caching, blue where it is cached (Resolve's render cache indicator).
    if (in.cache && !in.cache->isEmpty()) {
        constexpr int kCacheBarHeight = 3;
        for (const CacheBarRange& r : *in.cache) {
            if (r.end <= f0 || r.start > f1)
                continue;
            const double x0 = L.frameToX(double(r.start));
            const double x1 = L.frameToX(double(r.end));
            p.fillRect(QRectF(x0, 0, std::max(1.0, x1 - x0), kCacheBarHeight),
                r.cached ? sc().cached : sc().uncached);
        }
    }

    // Markers: small coloured flags on the ruler bottom. A ranged marker (spec 18.11) also
    // gets a band in its colour across its range, at the height of the flag.
    p.setRenderHint(QPainter::Antialiasing, true);
    for (const Marker& m : d.markers) {
        const double x = L.frameToX(double(m.frame));
        if (m.duration > 1) {
            const double x1 = L.frameToX(double(m.end()));
            if (x1 >= m_headerWidth && x <= width) {
                const QRectF band(x, rulerHeight() - 14.0, std::max(1.0, x1 - x), 8.0);
                p.fillRect(band, withAlpha(m.color, 110)); // user data: the marker's colour
                p.fillRect(QRectF(band.left(), band.bottom() - 2, band.width(), 2), m.color);
            }
        }
        if (x < m_headerWidth - 8 || x > width + 8)
            continue;
        const QPointF pts[5] = {{x - 5, rulerHeight() - 14.0}, {x + 5, rulerHeight() - 14.0},
            {x + 5, rulerHeight() - 6.0}, {x, rulerHeight() - 1.0}, {x - 5, rulerHeight() - 6.0}};
        if (in.selectedMarkers.contains(m.frame)) {
            // A white ring inside a dark one: visible on light and dark rulers.
            p.setBrush(Qt::NoBrush);
            p.setPen(QPen(Qt::black, 5));
            p.drawConvexPolygon(pts, 5);
            p.setPen(QPen(Qt::white, 3));
            p.drawConvexPolygon(pts, 5);
        }
        p.setPen(m.color.darker(160));
        p.setBrush(m.color);
        p.drawConvexPolygon(pts, 5);
    }
    p.setBrush(Qt::NoBrush);
    p.setRenderHint(QPainter::Antialiasing, false);
    clipTo(p, QRect(QPoint(0, 0), L.viewSize()));
    p.fillRect(QRect(0, rulerHeight() - 1, width, 1), m_r21 ? m_rulerLine : m_line);
    p.fillRect(QRect(m_headerWidth - 1, 0, 1, rulerHeight()), m_r21 ? m_hline : m_line);
}

void TimelinePainter::paintVim(QPainter& p, const TimelinePaintInput& in)
{
    const VimPaint& v = in.vim;
    if (!v.cursor && v.visual == 0)
        return;
    const TimelineLayout& L = *in.layout;
    const QSize view = L.viewSize();
    clipTo(p, QRect(
        m_headerWidth, rulerHeight(), view.width() - m_headerWidth, view.height() - rulerHeight()));
    if (v.cursor) {
        // The cursor track: a faint band and an accent edge on its left.
        const int row = L.rowOf(v.cursorTrack);
        if (row >= 0) {
            const QRect r = L.rowRect(row);
            p.fillRect(QRect(m_headerWidth, r.top(), view.width() - m_headerWidth, r.height()),
                withAlpha(m_accent, 30));
            p.fillRect(QRect(m_headerWidth, r.top(), 3, r.height()), m_accent);
        }
    }
    if (v.visual != 0) {
        int row0 = L.rowOf(v.visual == 1 ? v.trackTo : v.trackFrom);
        int row1 = L.rowOf(v.trackTo);
        if (row0 < 0 || row1 < 0)
            return;
        if (row0 > row1)
            std::swap(row0, row1);
        const double x0 = L.frameToX(double(std::min(v.frameFrom, v.frameTo)));
        const double x1 = L.frameToX(double(std::max(v.frameFrom, v.frameTo) + 1));
        const QRectF r(x0, L.rowRect(row0).top(), std::max(2.0, x1 - x0),
            L.rowRect(row1).bottom() - L.rowRect(row0).top() + 1);
        p.fillRect(r, withAlpha(m_accent, v.visual == 2 ? 36 : 70));
        p.setPen(QPen(m_accent, 1, v.visual == 2 ? Qt::DashLine : Qt::SolidLine));
        p.setBrush(Qt::NoBrush);
        p.drawRect(r.adjusted(0.5, 0.5, -0.5, -0.5));
    }
    clipTo(p, QRect(QPoint(0, 0), view));
}

void TimelinePainter::paintPlayhead(QPainter& p, const TimelinePaintInput& in)
{
    const TimelineLayout& L = *in.layout;
    // Animations: the line glides to a jump target (the playhead value itself is instant).
    const double frame = in.anim ? in.anim->playheadFrame(in.playhead) : double(in.playhead);
    const double x = std::round(L.frameToX(frame)) + 0.5;
    const QSize view = L.viewSize();
    if (x < m_headerWidth || x > view.width())
        return;
    p.setPen(QPen(sc().playhead, 1));
    // Head: a shield at the top of the ruler, 15 px wide, pointing down (R21); otherwise a
    // downward-pointing pentagon above the ruler's bottom edge.
    const double w = kPlayheadHeadHalfWidthPx + (m_r21 ? 1.5 : 0.0);
    p.drawLine(QPointF(x, m_r21 ? 0 : rulerHeight() - 10), QPointF(x, view.height()));
    const QPointF pts[5] = {{x - w, m_r21 ? 0.5 : 2}, {x + w, m_r21 ? 0.5 : 2},
        {x + w, m_r21 ? 7.5 : rulerHeight() - 12.0}, {x, m_r21 ? 12.5 : rulerHeight() - 5.0},
        {x - w, m_r21 ? 7.5 : rulerHeight() - 12.0}};
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setPen(sc().playhead.darker(140));
    p.setBrush(sc().playhead);
    p.drawConvexPolygon(pts, 5);
    p.setBrush(Qt::NoBrush);
    p.setRenderHint(QPainter::Antialiasing, false);
}

} // namespace kk
