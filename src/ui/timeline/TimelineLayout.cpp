// SPDX-License-Identifier: GPL-3.0-or-later
// TimelineLayout implementation: row stacking, zoom maths and hit-testing.
#include "ui/timeline/TimelineLayout.h"

#include <algorithm>
#include <cmath>

namespace kk {

using namespace timelinemetrics;

void TimelineLayout::setHeightScale(double scale)
{
    m_heightScale = std::clamp(scale, kMinHeightScale, kMaxHeightScale);
}

double TimelineLayout::maxHeightScaleFor(const TimelineData& data) const
{
    const double half = rowAreaHeight() / 2.0;
    double limit = kMaxHeightScale;
    auto consider = [&](const TrackData& t, double typeScale) {
        const int lane = m_laneHeights.value(t.id, 0) + m_automationHeights.value(t.id, 0);
        const double base = std::max(1.0, std::round(trackHeight(t) * typeScale));
        limit = std::min(limit, (half - lane) / base);
    };
    for (const TrackData& t : data.subtitleTracks)
        consider(t, m_videoHeightScale);
    for (const TrackData& t : data.videoTracks)
        consider(t, m_videoHeightScale);
    for (const TrackData& t : data.audioTracks)
        consider(t, m_audioHeightScale);
    return std::clamp(limit, 1.0, kMaxHeightScale);
}

void TimelineLayout::rebuild(const TimelineData& data)
{
    // Scaled row height; at least the smallest track height so the header buttons fit.
    auto scaled
        = [this](int h) { return std::max(kMinTrackHeight, int(std::lround(h * m_heightScale))); };
    m_rows.clear();
    m_rows.reserve(data.subtitleTracks.size() + data.videoTracks.size() + data.audioTracks.size());
    int y = trackTopPad();
    // Subtitle tracks sit above every video track (like Resolve): ST(n) first, ST1 last.
    for (int i = int(data.subtitleTracks.size()) - 1; i >= 0; --i) {
        const TrackData& t = data.subtitleTracks[size_t(i)];
        const int h = scaled(int(std::lround(trackHeight(t) * m_videoHeightScale)));
        m_rows.push_back({TrackRef {TrackType::Subtitle, i}, y, h, 0, t.id});
        y += h;
    }
    // Video tracks grow upwards from the divider: V(n) first, V1 last.
    for (int i = int(data.videoTracks.size()) - 1; i >= 0; --i) {
        const TrackData& t = data.videoTracks[size_t(i)];
        const int lane = m_laneHeights.value(t.id, 0);
        const int h = scaled(int(std::lround(trackHeight(t) * m_videoHeightScale))) + lane;
        m_rows.push_back({TrackRef {TrackType::Video, i}, y, h, lane, t.id});
        y += h;
    }
    m_videoHeight = y;
    if (!m_audioHidden)
        y += sectionGap();
    for (int i = 0; i < int(data.audioTracks.size()) && !m_audioHidden; ++i) {
        const TrackData& t = data.audioTracks[size_t(i)];
        const int automation = m_automationHeights.value(t.id, 0);
        const int lane = m_laneHeights.value(t.id, 0) + automation;
        const int h = scaled(int(std::lround(trackHeight(t) * m_audioHeightScale))) + lane;
        m_rows.push_back({TrackRef {TrackType::Audio, i}, y, h, lane, t.id, automation});
        y += h;
    }
    m_contentHeight = y;
    m_scrollY = std::clamp(m_scrollY, 0, maxScrollY());
}

std::optional<ScrollAnchor> TimelineLayout::scrollAnchor() const
{
    if (m_scrollY <= 0)
        return std::nullopt;
    // The first row reaching below the top edge (the divider gap belongs to the row above).
    for (const TimelineRow& row : m_rows) {
        if (row.top + row.height > m_scrollY || &row == &m_rows.back())
            return ScrollAnchor {row.trackId, m_scrollY - row.top};
    }
    return std::nullopt;
}

void TimelineLayout::restoreScrollAnchor(const ScrollAnchor& anchor)
{
    for (const TimelineRow& row : m_rows) {
        if (row.trackId == anchor.trackId) {
            setScrollY(row.top + anchor.offset);
            return;
        }
    }
}

int TimelineLayout::trackHeight(const TrackData& track)
{
    if (track.height > 0)
        return std::clamp(track.height, kMinTrackHeight, kMaxTrackHeight);
    switch (track.type) {
    case TrackType::Video:
        return defaultVideoHeight();
    case TrackType::Audio:
        return defaultAudioHeight();
    case TrackType::Subtitle:
        break;
    }
    return kDefaultSubtitleHeight;
}

// ---- Horizontal ----

double TimelineLayout::setPixelsPerFrame(double pixelsPerFrame, double anchorX)
{
    const double anchorFrame = xToFrame(anchorX);
    m_pixelsPerFrame = std::clamp(pixelsPerFrame, kMinPixelsPerFrame, kMaxPixelsPerFrame);
    // Solve frameToX(anchorFrame) == anchorX for the scroll.
    m_scrollX = std::max(0.0, m_headerWidth + anchorFrame * m_pixelsPerFrame - anchorX);
    return m_scrollX;
}

int64_t TimelineLayout::nearestFrameAtX(double x) const
{
    return std::max<int64_t>(0, std::llround(xToFrame(x)));
}

int64_t TimelineLayout::frameAtX(double x) const
{
    return std::max<int64_t>(0, int64_t(std::floor(xToFrame(x))));
}

std::pair<int64_t, int64_t> TimelineLayout::visibleFrames() const
{
    const int64_t first = std::max<int64_t>(0, int64_t(std::floor(xToFrame(m_headerWidth))));
    const int64_t last = int64_t(std::ceil(xToFrame(m_viewSize.width())));
    return {first, std::max(first, last)};
}

double TimelineLayout::fitPixelsPerFrame(int64_t frames) const
{
    // 5 % margin on the right so the last clip end is visible and grabbable.
    const double width = std::max(50.0, trackAreaWidth() * 0.95);
    return std::clamp(
        width / double(std::max<int64_t>(frames, 1)), kMinPixelsPerFrame, kMaxPixelsPerFrame);
}

// ---- Vertical ----

int TimelineLayout::verticalOffset() const
{
    const int area = rowAreaHeight();
    if (m_rowsFromTop || m_contentHeight >= area)
        return 0;
    // Audio hidden (#27): no divider to centre; the video tracks stack up from the bottom of the
    // view (V1 last), so the room of the audio tracks goes to the video side.
    if (m_audioHidden)
        return area - m_contentHeight;
    // Put the divider at the vertical centre (moved by the user: m_dividerShift), as far as the
    // rows allow.
    return std::clamp(area / 2 + m_dividerShift - m_videoHeight, 0, area - m_contentHeight);
}

void TimelineLayout::setDividerShift(int px)
{
    const int area = rowAreaHeight();
    if (m_rowsFromTop || m_contentHeight >= area) {
        m_dividerShift = px; // kept for when the rows fit again
        return;
    }
    m_dividerShift = std::clamp(px, m_videoHeight - area / 2, area - m_contentHeight + m_videoHeight - area / 2);
}

void TimelineLayout::dragDivider(int dy, int shift0, int scroll0)
{
    if (m_rowsFromTop || m_contentHeight >= rowAreaHeight()) {
        setScrollY(scroll0 - dy);
        return;
    }
    setDividerShift(shift0 + dy);
}

int TimelineLayout::dividerY() const
{
    return rulerHeight() + verticalOffset() + m_videoHeight - m_scrollY;
}

QRect TimelineLayout::rowRect(int index) const
{
    if (index < 0 || index >= int(m_rows.size()))
        return {};
    const TimelineRow& row = m_rows[size_t(index)];
    return QRect(
        0, rulerHeight() + verticalOffset() + row.top - m_scrollY, m_viewSize.width(), row.height);
}

int TimelineLayout::rowAtY(double y) const
{
    if (y < rulerHeight())
        return -1;
    const double contentY = y - rulerHeight() - verticalOffset() + m_scrollY;
    // Rows are sorted by top: binary search for the last row starting at or above contentY.
    auto it = std::upper_bound(m_rows.cbegin(), m_rows.cend(), contentY,
        [](double v, const TimelineRow& r) { return v < r.top; });
    if (it == m_rows.cbegin())
        return -1;
    --it;
    if (contentY >= it->top + it->height)
        return -1; // in the divider or below the last row
    return int(it - m_rows.cbegin());
}

int TimelineLayout::rowOf(TrackRef ref) const
{
    for (size_t i = 0; i < m_rows.size(); ++i) {
        if (m_rows[i].ref == ref)
            return int(i);
    }
    return -1;
}

// ---- Headers ----

const std::vector<HeaderButton>& TimelineLayout::headerButtons(TrackType type)
{
    // Listed from the right edge; shown left to right in Resolve's order: lock, auto select,
    // then enable (video) or solo and mute (audio), with the sync lock after them.
    static const std::vector<HeaderButton> video {HeaderButton::SyncLock, HeaderButton::Visible,
        HeaderButton::AutoSelect, HeaderButton::Lock};
    static const std::vector<HeaderButton> audio {HeaderButton::SyncLock, HeaderButton::Arm,
        HeaderButton::Mute, HeaderButton::Solo, HeaderButton::AutoSelect, HeaderButton::Lock};
    static const std::vector<HeaderButton> subtitle {HeaderButton::SyncLock, HeaderButton::Visible,
        HeaderButton::AutoSelect, HeaderButton::Lock};
    switch (type) {
    case TrackType::Video:
        return video;
    case TrackType::Audio:
        return audio;
    case TrackType::Subtitle:
        break;
    }
    return subtitle;
}

const std::vector<HeaderButton>& TimelineLayout::buttonsFor(TrackType type) const
{
    static const std::vector<HeaderButton> audioPage {HeaderButton::Mute, HeaderButton::Solo,
        HeaderButton::Arm, HeaderButton::SyncLock, HeaderButton::Lock, HeaderButton::AutoSelect,
        HeaderButton::Automation};
    return m_audioPageHeaders && type == TrackType::Audio ? audioPage : headerButtons(type);
}

bool TimelineLayout::twoLineHeader(int row) const
{
    if (!m_audioPageHeaders || row < 0 || row >= int(m_rows.size())
        || m_rows[size_t(row)].ref.type != TrackType::Audio)
        return false;
    const QRect r = rowRect(row);
    return r.height() - m_rows[size_t(row)].laneHeight >= twoLineHeaderMinHeight();
}

bool TimelineLayout::nameBelowButtons(int row) const
{
    if (row < 0 || row >= int(m_rows.size()) || twoLineHeader(row))
        return false;
    // The Audio page's audio headers carry too many buttons to cluster beside the patch.
    if (m_audioPageHeaders && m_rows[size_t(row)].ref.type == TrackType::Audio)
        return false;
    // Room for the button line plus a name line under it.
    return m_rows[size_t(row)].height - m_rows[size_t(row)].laneHeight >= kNameBelowMinHeight;
}

QRect TimelineLayout::headerMeterRect(int row) const
{
    const QRect r = rowRect(row);
    if (r.isEmpty() || !m_audioPageHeaders || m_rows[size_t(row)].ref.type != TrackType::Audio)
        return {};
    const int lane = m_rows[size_t(row)].laneHeight;
    return QRect(m_headerWidth - 4 - kHeaderMeterWidth, r.top() + 3, kHeaderMeterWidth,
        r.height() - lane - 6);
}

QRect TimelineLayout::headerButtonRect(int row, HeaderButton button) const
{
    const QRect r = rowRect(row);
    if (r.isEmpty() || button == HeaderButton::None)
        return {};
    // Buttons sit on the first line of the header, vertically centred in small rows.
    int y = r.top() + std::min(r21() ? 4 : 6, (r.height() - headerPatchH()) / 2);
    if (button == HeaderButton::Target)
        return QRect(headerPatchX(), y, headerPatchW(), headerPatchH());
    // The buttons are centred on the patch's line.
    y -= (headerButtonSize() - headerPatchH()) / 2;
    const TrackType type = m_rows[size_t(row)].ref.type;
    // Audio page: the buttons and meter leave no room for the name on one line, so tall
    // headers put the buttons on a second line (the name keeps the first).
    if (twoLineHeader(row))
        y += headerButtonSize() + kHeaderLineGap;
    const auto& buttons = buttonsFor(type);
    // Rows too low for a name line keep that arrangement with the Resolve look: its patch sits
    // further right, so buttons placed from the right edge ran into it (Cut page audio tracks).
    const bool audioPageRow = m_audioPageHeaders && type == TrackType::Audio;
    if (nameBelowButtons(row) || (r21() && !audioPageRow)) {
        // Resolve's arrangement: the buttons follow the patch from the left, in the reverse of
        // the list order (the list runs from the right edge), the name has the line below.
        int left = headerPatchX() + headerPatchW() + (r21() ? 4 : 8);
        // A narrow header (Cut page) moves the buttons closer together instead of cutting them.
        const int step = std::min(headerButtonSize() + kHeaderButtonGap,
            (m_headerWidth - 2 - left) / std::max(1, int(buttons.size())));
        for (auto it = buttons.rbegin(); it != buttons.rend(); ++it) {
            if (*it == button)
                return QRect(left, y, std::min(headerButtonSize(), step), headerButtonSize());
            left += step;
        }
        return {};
    }
    int x = m_headerWidth - 8 - headerButtonSize();
    if (m_audioPageHeaders && type == TrackType::Audio)
        x -= kHeaderMeterWidth + 2; // the meter sits at the right edge
    for (HeaderButton b : buttons) {
        if (b == button)
            return QRect(x, y, headerButtonSize(), headerButtonSize());
        x -= headerButtonSize() + kHeaderButtonGap;
    }
    return {};
}

QRect TimelineLayout::headerNameRect(int row) const
{
    const QRect patch = headerButtonRect(row, HeaderButton::Target);
    if (patch.isEmpty())
        return {};
    // The same bounds as TimelinePainter's track name.
    if (nameBelowButtons(row)) {
        // Rows tall enough for the clip count under the name pull the name up to the patch row.
        const bool countBelow = m_rows[size_t(row)].height - m_rows[size_t(row)].laneHeight
            >= kClipCountMinHeight;
        const int top = patch.bottom() + (countBelow && !r21() ? 2 : kHeaderLineGap + 3);
        return QRect(headerNameX(), top, m_headerWidth - 2 * headerNameX(), kHeaderNameLine);
    }
    int right = m_headerWidth;
    if (twoLineHeader(row)) {
        right = m_headerWidth - 4 - kHeaderMeterWidth;
    } else {
        for (HeaderButton b : buttonsFor(m_rows[size_t(row)].ref.type))
            right = std::min(right, headerButtonRect(row, b).left());
    }
    const int left = patch.right() + 4;
    if (right - 2 - left < 14)
        return {};
    return QRect(left, patch.top(), right - 2 - left, patch.height());
}

// ---- Clips ----

std::pair<size_t, size_t> TimelineLayout::clipRange(const TrackData& track, double f0, double f1)
{
    const auto& clips = track.clips;
    const auto first = std::upper_bound(clips.cbegin(), clips.cend(), f0,
        [](double f, const ClipData& c) { return f < double(c.end()); });
    const auto last = std::lower_bound(
        first, clips.cend(), f1, [](const ClipData& c, double f) { return double(c.start) < f; });
    return {size_t(first - clips.cbegin()), size_t(last - clips.cbegin())};
}

QRectF TimelineLayout::clipRect(int row, const ClipData& clip) const
{
    const QRect r = rowRect(row);
    const double x0 = frameToX(double(clip.start));
    const double x1 = frameToX(double(clip.end()));
    const int lane = r.isEmpty() ? 0 : m_rows[size_t(row)].laneHeight;
    return r21() ? QRectF(x0, r.top() + 2, x1 - x0, r.height() - lane - 3)
                  : QRectF(x0, r.top() + 1, x1 - x0, r.height() - lane - 2);
}

QRect TimelineLayout::laneRect(int index) const
{
    const QRect r = rowRect(index);
    if (r.isEmpty() || m_rows[size_t(index)].laneHeight <= 0)
        return {};
    // The keyframe lane: the whole lane without the automation lane at the bottom.
    const int total = m_rows[size_t(index)].laneHeight;
    const int lane = total - m_rows[size_t(index)].automationHeight;
    if (lane <= 0)
        return {};
    return QRect(r.left(), r.bottom() + 1 - total, r.width(), lane);
}

QRect TimelineLayout::automationLaneRect(int index) const
{
    const QRect r = rowRect(index);
    if (r.isEmpty() || m_rows[size_t(index)].automationHeight <= 0)
        return {};
    const int lane = m_rows[size_t(index)].automationHeight;
    return QRect(r.left(), r.bottom() + 1 - lane, r.width(), lane);
}

TimelineHit TimelineLayout::hitTest(const TimelineData& data, QPointF pos) const
{
    TimelineHit hit;
    hit.frame = xToFrame(pos.x());
    if (pos.y() < rulerHeight()) {
        if (pos.x() >= m_headerWidth)
            hit.area = TimelineHit::Area::Ruler;
        return hit;
    }
    if (!m_audioHidden && !m_rows.empty() && m_videoHeight > 0 && pos.y() >= dividerY() - 1
        && pos.y() < dividerY() + sectionGap() + 1) {
        hit.area = TimelineHit::Area::Divider;
        return hit;
    }
    hit.row = rowAtY(pos.y());
    if (hit.row < 0)
        return hit;
    const TimelineRow& row = m_rows[size_t(hit.row)];
    hit.track = row.ref;

    if (pos.x() < m_headerWidth) {
        const QRect r = rowRect(hit.row);
        // Video tracks stack upwards from the divider, so their free edge is the top one (the
        // track grows upwards, like in Resolve); the other tracks resize at the bottom.
        const bool onFreeEdge = row.ref.type == TrackType::Video
            ? pos.y() < r.top() + kResizeGrabPx
            : pos.y() >= r.bottom() + 1 - kResizeGrabPx;
        hit.area = onFreeEdge ? TimelineHit::Area::HeaderResize : TimelineHit::Area::Header;
        if (hit.area == TimelineHit::Area::Header) {
            const QPoint p = pos.toPoint();
            if (headerButtonRect(hit.row, HeaderButton::Target).contains(p))
                hit.button = HeaderButton::Target;
            for (HeaderButton b : buttonsFor(row.ref.type)) {
                if (headerButtonRect(hit.row, b).contains(p))
                    hit.button = b;
            }
        }
        return hit;
    }

    hit.area = TimelineHit::Area::Track;
    const TrackData* track = data.track(row.ref);
    if (!track)
        return hit;
    // The keyframe / curve lane below the clips has no clip parts (its widget takes input).
    if (row.laneHeight > 0 && pos.y() >= rowRect(hit.row).bottom() + 1 - row.laneHeight)
        return hit;
    // Look at the clips within one grab zone of the pointer; at most a few qualify.
    const double zoneFrames = kEdgeGrabPx / m_pixelsPerFrame;
    const auto [first, last] = clipRange(*track, hit.frame - zoneFrames, hit.frame + zoneFrames);
    double bestDistance = kEdgeGrabPx + 1.0;
    for (size_t i = first; i < last; ++i) {
        const ClipData& c = track->clips[i];
        const double x0 = frameToX(double(c.start));
        const double x1 = frameToX(double(c.end()));
        const bool inside = pos.x() >= x0 && pos.x() < x1;
        // Short clips keep a body to grab: the edge zone is at most a third of the width.
        const double zone = std::min<double>(kEdgeGrabPx, (x1 - x0) / 3.0);
        if (inside && hit.part == ClipPart::None) {
            hit.area = TimelineHit::Area::Clip;
            hit.clipId = c.id;
            hit.part = ClipPart::Body;
        }
        // At a cut both neighbours are equally close: a small penalty for being outside the
        // clip makes the side the pointer is on win.
        const double outside = inside ? 0.0 : 0.5;
        const double dHead = std::abs(pos.x() - x0) + outside;
        const double dTail = std::abs(pos.x() - x1) + outside;
        // Edge zones extend a little outside the clip (into a gap) so thin edges are easy to
        // grab; inside, they must stay within the clip's own zone.
        if (dHead <= std::max(zone, 2.0) + outside && (inside || pos.x() < x0)
            && dHead < bestDistance) {
            bestDistance = dHead;
            hit.area = TimelineHit::Area::Clip;
            hit.clipId = c.id;
            hit.part = ClipPart::Head;
        }
        if (dTail <= std::max(zone, 2.0) + outside && (inside || pos.x() >= x1)
            && dTail < bestDistance) {
            bestDistance = dTail;
            hit.area = TimelineHit::Area::Clip;
            hit.clipId = c.id;
            hit.part = ClipPart::Tail;
        }
    }
    // An edge shared by two touching clips is an edit point (roll in the trim tool).
    if (hit.part == ClipPart::Head || hit.part == ClipPart::Tail) {
        const int index = track->indexOfClip(hit.clipId);
        const auto& clips = track->clips;
        if (hit.part == ClipPart::Head && index > 0
            && clips[size_t(index - 1)].end() == clips[size_t(index)].start) {
            hit.cutLeft = clips[size_t(index - 1)].id;
            hit.cutRight = hit.clipId;
        } else if (hit.part == ClipPart::Tail && index + 1 < int(clips.size())
            && clips[size_t(index + 1)].start == clips[size_t(index)].end()) {
            hit.cutLeft = hit.clipId;
            hit.cutRight = clips[size_t(index + 1)].id;
        }
    }
    return hit;
}

} // namespace kk
