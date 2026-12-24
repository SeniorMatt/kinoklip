// SPDX-License-Identifier: GPL-3.0-or-later
// TimelineController, part 2: delete / ripple delete / ripple cut (clips, gaps, in-out ranges),
// clipboard, selection commands (forward / backward, nearest edit or clip), join, swap, match
// frame, track targeting by number, marker deletion, clip duration and speed.
#include "core/EditBehaviour.h"
#include "core/Project.h"
#include "core/RetimeOps.h"
#include "core/SelectionModel.h"
#include "core/Timeline.h"
#include "ui/common/AppContext.h"
#include "ui/keyframes/KeyframeCommands.h"
#include "ui/timeline/TimelineController.h"
#include "ui/timeline/TimelineEditUtil.h"

#include <QSet>

#include <algorithm>
#include <cmath>
#include <limits>

namespace kk {

namespace ops = editops;
using timelineedit::runEdit;

namespace {

/// Id of the clip next to @p clipId on its track (@p direction -1 = previous, +1 = next), or 0.
quint64 neighbourOf(const TimelineData& data, quint64 clipId, int direction)
{
    const auto loc = ops::findClip(data, clipId);
    if (!loc)
        return 0;
    const auto& clips = data.track(loc->track)->clips;
    const int i = loc->clipIndex + (direction < 0 ? -1 : 1);
    return i >= 0 && i < int(clips.size()) ? clips[size_t(i)].id : 0;
}

} // namespace

bool TimelineController::hasMarkedRange() const
{
    const TimelineData& d = timeline()->data();
    return d.markIn >= 0 && d.markOut > d.markIn;
}

// ---- Delete, ripple delete, ripple cut ----

namespace {
/// Removes the ruler markers on the frames of @p selected. Returns whether any was there.
bool removeMarkers(TimelineData& data, const QVector<Marker>& selected)
{
    return data.markers.removeIf([&](const Marker& m) {
        return std::any_of(selected.cbegin(), selected.cend(),
            [&](const Marker& s) { return s.frame == m.frame; });
    }) > 0;
}

/// Where the playhead goes when [in, out) is ripple deleted with nothing selected: it stays on
/// the same picture (earlier: unchanged; later: moves left with it; inside: the cut point), so
/// a stale In/Out range somewhere else does not throw it across the timeline.
int64_t playheadAfterRangeRemoval(int64_t playhead, int64_t in, int64_t out)
{
    if (playhead < in)
        return playhead;
    return playhead < out ? in : playhead - (out - in);
}
} // namespace

void TimelineController::deleteSelection()
{
    // Keys selected on their own (a volume key on a level line, spec 31.2): delete them.
    if (m_ctx.selection->clips().isEmpty() && !m_ctx.selection->keyframes().isEmpty()) {
        keyframecommands::deleteSelected(m_ctx);
        return;
    }
    if (const auto t = m_ctx.selection->transition()) {
        deleteTransition(*t); // Backspace on a selected transition (spec 13.10)
        return;
    }
    if (m_selectedGap) {
        // A selected gap is removed by either delete key (spec 10.5).
        rippleDeleteSelection();
        return;
    }
    const QVector<quint64> ids = effectiveSelection();
    const QVector<Marker> markers = m_ctx.selection->markers();
    if (!ids.isEmpty()) {
        runEdit(project(), tr("Delete"), [&](TimelineData& data) {
            const bool removed = removeMarkers(data, markers);
            return ops::liftClips(data, ids) > 0 || removed;
        });
        m_ctx.selection->clear();
        return;
    }
    if (!markers.isEmpty()) {
        deleteSelectedMarkers();
        return;
    }
    // Nothing selected: the marked range on the auto-select tracks (spec 10.7). The marks
    // stay, they still describe the (now empty) range.
    if (hasMarkedRange()) {
        const TimelineData& d = timeline()->data();
        const int64_t in = d.markIn;
        const int64_t out = d.markOut;
        runEdit(project(), tr("Lift Range"), [&](TimelineData& data) {
            return ops::liftRange(data, in, out, ops::autoSelectTracks());
        });
    }
}

void TimelineController::rippleDeleteSelection()
{
    // Keys selected on their own (a volume key on a level line, spec 31.2): delete them.
    if (m_ctx.selection->clips().isEmpty() && !m_ctx.selection->keyframes().isEmpty()) {
        keyframecommands::deleteSelected(m_ctx);
        return;
    }
    if (const auto t = m_ctx.selection->transition()) {
        deleteTransition(*t); // a transition has no length of its own to ripple
        return;
    }
    if (const auto gap = m_selectedGap) {
        setSelectedGap(std::nullopt);
        closeGapAt(gap->track, gap->start);
        return;
    }
    const QVector<quint64> ids = effectiveSelection();
    const QVector<Marker> markers = m_ctx.selection->markers();
    if (!ids.isEmpty()) {
        // Later clips on the tracks of the deleted clips close up; the other auto-select
        // tracks follow where they have room, keeping sync (spec 10.2-10.4).
        runEdit(project(), tr("Ripple Delete"), [&](TimelineData& data) {
            const bool removed = removeMarkers(data, markers);
            return ops::rippleDeleteClips(data, ids, ops::RippleScope::AllTracks) > 0 || removed;
        });
        m_ctx.selection->clear();
        return;
    }
    if (!markers.isEmpty()) {
        deleteSelectedMarkers();
        return;
    }
    if (hasMarkedRange()) {
        // Extract the marked range on the auto-select tracks (spec 10.8).
        const TimelineData& d = timeline()->data();
        const int64_t in = d.markIn;
        const int64_t out = d.markOut;
        const int64_t playhead = timeline()->playhead();
        const bool changed = runEdit(project(), tr("Ripple Delete Range"), [&](TimelineData& data) {
            if (!ops::extractRangeSynced(data, in, out, ops::autoSelectTracks()))
                return false;
            data.markIn = -1; // the range no longer exists
            data.markOut = -1;
            return true;
        });
        if (changed)
            setPlayheadAfterEdit(playheadAfterRangeRemoval(playhead, in, out));
        return;
    }
    // Nothing selected: optionally (EditBehaviour) ripple delete the clips under the playhead
    // on the auto-select tracks (spec 49.6), or close the gap under the playhead on the
    // target video track; by default nothing happens (spec 10.5).
    const EditBehaviour behaviour = EditBehaviour::fromSettings();
    if (behaviour.rippleDeleteClipAtPlayhead) {
        const TimelineData& d = timeline()->data();
        const int64_t playhead = timeline()->playhead();
        const ops::TrackFilter onTrack = ops::autoSelectTracks();
        QVector<quint64> under;
        auto collect = [&](TrackType type, const std::vector<TrackData>& tracks) {
            for (int i = 0; i < int(tracks.size()); ++i) {
                const ClipData* c = tracks[size_t(i)].clipAt(playhead);
                if (c && onTrack(TrackRef {type, i}, tracks[size_t(i)]))
                    under.append(c->id);
            }
        };
        collect(TrackType::Video, d.videoTracks);
        collect(TrackType::Audio, d.audioTracks);
        if (!under.isEmpty()) {
            runEdit(project(), tr("Ripple Delete"), [&](TimelineData& data) {
                return ops::rippleDeleteClips(data, under, ops::RippleScope::AllTracks) > 0;
            });
            return;
        }
    }
    if (behaviour.rippleDeleteGapAtPlayhead) {
        const TrackRef ref {TrackType::Video, std::max(0, m_targetVideo)};
        closeGapAt(ref, timeline()->playhead());
    }
}

void TimelineController::rippleCut()
{
    const QVector<quint64> ids = effectiveSelection();
    if (!ids.isEmpty()) {
        const ops::Clipboard board = ops::copyClips(timeline()->data(), ids);
        if (runEdit(project(), tr("Ripple Cut"), [&](TimelineData& data) {
                return ops::rippleDeleteClips(data, ids, ops::RippleScope::AllTracks) > 0;
            })) {
            m_clipboard = board;
            m_ctx.selection->clear();
        }
        return;
    }
    if (!hasMarkedRange())
        return;
    const TimelineData& d = timeline()->data();
    const int64_t in = d.markIn;
    const int64_t out = d.markOut;
    const int64_t playhead = timeline()->playhead();
    const ops::Clipboard board = ops::copyRange(d, in, out, ops::autoSelectTracks());
    if (board.isEmpty())
        return; // nothing to cut (an empty range is not put on the clipboard)
    const bool changed = runEdit(project(), tr("Ripple Cut"), [&](TimelineData& data) {
        if (!ops::extractRangeSynced(data, in, out, ops::autoSelectTracks()))
            return false;
        data.markIn = -1;
        data.markOut = -1;
        return true;
    });
    if (changed) {
        m_clipboard = board;
        setPlayheadAfterEdit(playheadAfterRangeRemoval(playhead, in, out));
    }
}

void TimelineController::deleteGaps()
{
    runEdit(project(), tr("Delete Gaps"),
        [&](TimelineData& data) { return ops::deleteGaps(data, ops::autoSelectTracks()) > 0; });
}

// ---- Clipboard ----

void TimelineController::copy()
{
    const QVector<quint64> ids = effectiveSelection();
    if (ids.isEmpty() && copyTransition())
        return;
    if (!ids.isEmpty()) {
        m_transitionBoard.reset();
        m_clipboard = ops::copyClips(timeline()->data(), ids);
        return;
    }
    // Nothing selected: the marked range on the auto-select tracks (spec 16.5).
    if (hasMarkedRange()) {
        const TimelineData& d = timeline()->data();
        const ops::Clipboard board
            = ops::copyRange(d, d.markIn, d.markOut, ops::autoSelectTracks());
        if (!board.isEmpty())
            m_clipboard = board;
    }
}

void TimelineController::cut()
{
    const QVector<quint64> ids = effectiveSelection();
    if (!ids.isEmpty()) {
        m_transitionBoard.reset();
        m_clipboard = ops::copyClips(timeline()->data(), ids);
        runEdit(project(), tr("Cut"),
            [&](TimelineData& data) { return ops::liftClips(data, ids) > 0; });
        m_ctx.selection->clear();
        return;
    }
    if (!hasMarkedRange())
        return;
    const TimelineData& d = timeline()->data();
    const int64_t in = d.markIn;
    const int64_t out = d.markOut;
    const int64_t playhead = timeline()->playhead();
    const ops::Clipboard board = ops::copyRange(d, in, out, ops::autoSelectTracks());
    if (board.isEmpty())
        return;
    if (runEdit(project(), tr("Cut"), [&](TimelineData& data) {
            return ops::liftRange(data, in, out, ops::autoSelectTracks());
        }))
        m_clipboard = board;
}

// ---- Linking ----

void TimelineController::linkSelection()
{
    const QVector<quint64> ids = m_ctx.selection->clips();
    if (ids.size() < 1)
        return;
    const TimelineData& d = timeline()->data();
    // Already one group (every selected clip shares a non-zero group): the toggle unlinks.
    quint64 group = 0;
    bool oneGroup = true;
    for (quint64 id : ids) {
        const ClipData* c = ops::clipById(d, id);
        if (!c || c->linkGroup == 0 || (group != 0 && c->linkGroup != group)) {
            oneGroup = false;
            break;
        }
        group = c->linkGroup;
    }
    if (oneGroup) {
        unlinkSelection();
        return;
    }
    runEdit(project(), tr("Link Clips"),
        [&](TimelineData& data) { return ops::linkClips(data, ids) != 0; });
}

// ---- Selection commands ----

void TimelineController::selectClipsFromPlayhead(bool forward, bool allTracks)
{
    const TimelineData& d = timeline()->data();
    const int64_t f = timeline()->playhead();
    const ops::TrackFilter accept = allTracks ? ops::unlockedTracks() : ops::autoSelectTracks();
    QVector<quint64> ids;
    for (const TrackType type : {TrackType::Video, TrackType::Audio}) {
        const auto& list = d.tracks(type);
        for (size_t i = 0; i < list.size(); ++i) {
            if (!accept(TrackRef {type, int(i)}, list[i]))
                continue;
            for (const ClipData& c : list[i].clips) {
                if (forward ? c.start >= f : c.end() <= f)
                    ids.append(c.id);
            }
        }
    }
    m_ctx.selection->setClips(videoClipCurrent(ids));
}

void TimelineController::selectNearestEdit()
{
    const TimelineData& d = timeline()->data();
    const int64_t f = timeline()->playhead();
    const ops::TrackFilter accept = ops::autoSelectTracks();
    // Video tracks first; audio only if no video track has an edit.
    for (const TrackType type : {TrackType::Video, TrackType::Audio}) {
        const auto& list = d.tracks(type);
        int64_t best = std::numeric_limits<int64_t>::max();
        EditPointSelection edit;
        for (size_t t = 0; t < list.size(); ++t) {
            if (!accept(TrackRef {type, int(t)}, list[t]))
                continue;
            const auto& clips = list[t].clips;
            for (size_t i = 0; i < clips.size(); ++i) {
                const ClipData& c = clips[i];
                const bool cutBefore = i > 0 && clips[i - 1].end() == c.start;
                // Head (with the touching tail as a roll), and a free tail.
                const int64_t dh = std::abs(c.start - f);
                if (dh < best) {
                    best = dh;
                    edit = {cutBefore ? clips[i - 1].id : 0, c.id};
                }
                const bool cutAfter = i + 1 < clips.size() && clips[i + 1].start == c.end();
                const int64_t dt = std::abs(c.end() - f);
                if (!cutAfter && dt < best) {
                    best = dt;
                    edit = {c.id, 0};
                }
            }
        }
        if (!edit.isEmpty()) {
            setSelectedEdit(edit);
            return;
        }
    }
}

void TimelineController::selectNearestClipOrGap()
{
    const TimelineData& d = timeline()->data();
    const int64_t f = timeline()->playhead();
    if (const ClipData* c = ops::clipUnderFrame(d, f, ops::autoSelectTracks())) {
        setSelectedEdit({});
        setSelectedGap(std::nullopt);
        m_ctx.selection->setClips({c->id});
        return;
    }
    selectGapAt(TrackRef {TrackType::Video, std::max(0, m_targetVideo)}, f);
}

// ---- Join, swap ----

void TimelineController::joinSelection()
{
    // Pairs (left, right) to join: the selected edit point and the selected touching clips,
    // each with the linked parts cut at the same frame.
    QVector<std::pair<quint64, quint64>> pairs;
    const TimelineData& d = timeline()->data();
    const auto addPair = [&](quint64 left, quint64 right) {
        const auto add = [&pairs](quint64 l, quint64 r) {
            const std::pair<quint64, quint64> p {l, r};
            if (!pairs.contains(p))
                pairs.append(p);
        };
        add(left, right);
        if (!m_linked)
            return;
        const QVector<quint64> rightLinks = ops::linkedClips(d, right);
        for (quint64 l : ops::linkedClips(d, left)) {
            const quint64 r = neighbourOf(d, l, +1);
            if (l != left && r && rightLinks.contains(r))
                add(l, r);
        }
    };
    if (m_selectedEdit.tailClip && m_selectedEdit.headClip)
        addPair(m_selectedEdit.tailClip, m_selectedEdit.headClip);
    const QVector<quint64> ids = effectiveSelection();
    for (quint64 id : ids) {
        const quint64 r = neighbourOf(d, id, +1);
        if (r && ids.contains(r))
            addPair(id, r);
    }
    if (pairs.isEmpty()) {
        emit editRefused(tr("Join Clips: select an edit point or two touching clips"));
        return;
    }
    // Right to left, so a chain a|b|c joins into a: joining (b, c) first keeps the pair
    // (a, b) valid.
    std::sort(pairs.begin(), pairs.end(), [&d](const auto& x, const auto& y) {
        return ops::clipById(d, x.first)->start > ops::clipById(d, y.first)->start;
    });
    const bool changed = runEdit(project(), tr("Join Clips"), [&](TimelineData& data) {
        bool any = false;
        for (const auto& [left, right] : std::as_const(pairs))
            any |= ops::joinClips(data, left, right);
        return any;
    });
    if (changed) {
        setSelectedEdit({});
        return;
    }
    // Nothing joined: say why (the first pair's reason).
    QString reason;
    switch (ops::joinRefusal(timeline()->data(), pairs.first().first, pairs.first().second)) {
    case ops::JoinRefusal::Locked:
        reason = tr("Join Clips: the track is locked");
        break;
    case ops::JoinRefusal::Transition:
        reason = tr("Join Clips: a transition is between the clips");
        break;
    case ops::JoinRefusal::NotNeighbours:
        reason = tr("Join Clips: the clips do not touch");
        break;
    default:
        reason = tr("Join Clips: the clips don't continue the same source");
        break;
    }
    emit editRefused(reason);
}

void TimelineController::swapSelection(int direction)
{
    const quint64 primary = m_ctx.selection->currentClip();
    if (!primary)
        return;
    const TimelineData& d = timeline()->data();
    const quint64 neighbour = neighbourOf(d, primary, direction);
    if (!neighbour)
        return;
    // Linked parts swap along when their neighbour is linked to the primary's neighbour.
    QVector<quint64> partners;
    if (m_linked) {
        const QVector<quint64> neighbourLinks = ops::linkedClips(d, neighbour);
        for (quint64 id : ops::linkedClips(d, primary)) {
            if (id != primary && neighbourLinks.contains(neighbourOf(d, id, direction)))
                partners.append(id);
        }
    }
    runEdit(project(), tr("Swap Clips"), [&](TimelineData& data) {
        if (!ops::swapWithNeighbour(data, primary, direction))
            return false;
        for (quint64 id : std::as_const(partners))
            ops::swapWithNeighbour(data, id, direction);
        return true;
    });
}

// ---- Match frame, targeting, markers ----

void TimelineController::matchFrame()
{
    if (!m_matchFrame)
        return;
    const TimelineData& d = timeline()->data();
    const int64_t f = timeline()->playhead();
    const ClipData* clip = nullptr;
    for (quint64 id : m_ctx.selection->clips()) {
        const ClipData* c = ops::clipById(d, id);
        if (c && c->contains(f) && c->kind == ClipKind::Media) {
            clip = c;
            break;
        }
    }
    if (!clip) {
        if (const TrackData* t = d.track(TrackRef {TrackType::Video, m_targetVideo}))
            clip = t->clipAt(f);
    }
    if (!clip || clip->kind != ClipKind::Media) {
        clip = ops::clipUnderFrame(d, f, ops::autoSelectTracks());
    }
    if (!clip || clip->kind != ClipKind::Media || clip->mediaId.isEmpty())
        return;
    m_matchFrame(clip->mediaId, clip->sourceTimeUsAt(f, d.fps), clip->sourceInUs,
        clip->sourceTimeUsAt(clip->end(), d.fps));
}

bool TimelineController::openClipInSourceViewer(quint64 clipId, int64_t frame)
{
    const TimelineData& d = timeline()->data();
    const ClipData* clip = ops::clipById(d, clipId);
    if (!m_matchFrame || !clip || clip->kind != ClipKind::Media || clip->mediaId.isEmpty())
        return false;
    const int64_t f = std::clamp(frame, clip->start, clip->end() - 1);
    m_matchFrame(clip->mediaId, clip->sourceTimeUsAt(f, d.fps), clip->sourceInUs,
        clip->sourceTimeUsAt(clip->end(), d.fps));
    return true;
}

void TimelineController::setTargetByNumber(TrackType type, int number)
{
    const int index = number - 1;
    if (index >= 0 && index < int(timeline()->data().tracks(type).size()))
        setTargetTrack(type, index);
}

void TimelineController::toggleAutoSelectByNumber(TrackType type, int number)
{
    const int index = number - 1;
    if (index >= 0 && index < int(timeline()->data().tracks(type).size()))
        toggleTrackFlag(TrackRef {type, index}, FlagAutoSelect);
}

void TimelineController::deleteMarkerAtPlayhead()
{
    const int64_t f = timeline()->playhead();
    runEdit(project(), tr("Delete Marker"), [&](TimelineData& data) {
        const auto before = data.markers.size();
        data.markers.removeIf([f](const Marker& m) { return m.frame == f; });
        return data.markers.size() != before;
    });
}

void TimelineController::deleteSelectedMarkers()
{
    const QVector<Marker> markers = m_ctx.selection->markers();
    if (markers.isEmpty())
        return;
    runEdit(project(), markers.size() > 1 ? tr("Delete Markers") : tr("Delete Marker"),
        [&](TimelineData& data) { return removeMarkers(data, markers); });
}

void TimelineController::setSelectedMarkersColor(const QColor& color)
{
    runEdit(project(), tr("Change Marker Color"), [&](TimelineData& data) {
        bool changed = false;
        for (Marker& m : data.markers) {
            if (m.color != color && m_ctx.selection->isMarkerSelected(m.frame)) {
                m.color = color;
                changed = true;
            }
        }
        return changed;
    });
}

void TimelineController::deleteAllMarkers()
{
    runEdit(project(), tr("Delete All Markers"), [](TimelineData& data) {
        if (data.markers.isEmpty())
            return false;
        data.markers.clear();
        return true;
    });
}

void TimelineController::slipSlideSelection(int64_t frames, bool slide)
{
    const QVector<quint64> ids = effectiveSelection();
    if (ids.isEmpty() || frames == 0)
        return;
    runEdit(project(), slide ? tr("Slide Clip") : tr("Slip Clip"),
        [&](TimelineData& data) { return applyBodyTrim(data, ids, frames, slide) != 0; });
}

void TimelineController::setAllTracksLocked(bool locked)
{
    runEdit(project(), locked ? tr("Lock All Tracks") : tr("Unlock All Tracks"),
        [locked](TimelineData& data) {
            bool any = false;
            for (const TrackType type : {TrackType::Video, TrackType::Audio, TrackType::Subtitle}) {
                for (TrackData& t : data.tracks(type)) {
                    if (t.locked != locked) {
                        t.locked = locked;
                        any = true;
                    }
                }
            }
            return any;
        });
}

bool TimelineController::resetSelectionSpeed()
{
    const QVector<quint64> ids = effectiveSelection();
    if (ids.isEmpty())
        return false;
    return runEdit(project(), tr("Reset Clip Speed"), [&](TimelineData& data) {
        bool any = false;
        for (quint64 id : ids) {
            if (ops::clipById(data, id))
                any |= retimeops::resetClip(data, id);
        }
        return any;
    });
}

// ---- Duration and speed ----

bool TimelineController::setSelectionDuration(int64_t frames)
{
    const QVector<quint64> ids = effectiveSelection();
    if (ids.isEmpty() || frames < 1)
        return false;
    return runEdit(project(), tr("Change Clip Duration"), [&](TimelineData& data) {
        bool any = false;
        QSet<quint64> done;
        for (quint64 id : ids) {
            const ClipData* c = ops::clipById(data, id);
            if (!c || done.contains(id))
                continue;
            // A clip and its linked partners with the same edge and length change together in
            // ONE ripple, as the Trim tool does: trimmed one by one, each would ripple the other
            // sync-locked tracks again (shifted twice, a gap left; owner report 1.8.1).
            QVector<quint64> group {id};
            // (Linked Selection off: the partners are other tracks like any, no group.)
            for (quint64 other : ops::linkedClips(data, id)) {
                const ClipData* o = ops::clipById(data, other);
                if (m_linked && other != id && o && o->end() == c->end()
                    && o->duration == c->duration && !done.contains(other))
                    group.append(other);
            }
            for (quint64 g : std::as_const(group))
                done.insert(g);
            // ripple: the other sync-locked tracks follow (spec 8.18, 97)
            any |= ops::rippleTrimSynced(data, group, false, frames - c->duration, false) != 0;
        }
        return any;
    });
}

bool TimelineController::nudgeSelectionSpeed(int deltaPercent)
{
    constexpr double kMinNudgedSpeed = 0.10; ///< 10 %: the slowest a nudge goes
    constexpr double kMaxNudgedSpeed = 100.0; ///< 10000 %, the Change Clip Speed dialog limit
    const QVector<quint64> ids = effectiveSelection();
    if (ids.isEmpty() || deltaPercent == 0)
        return false;
    const QString label = deltaPercent > 0 ? tr("Increase Clip Speed") : tr("Decrease Clip Speed");
    return runEdit(project(), label, [&](TimelineData& data) {
        return timelineedit::applyClipSpeedsSynced(data, ids, [&](const ClipData& c) {
            if (!(c.speed > 0.0) || retime::hasCurve(c) || c.speed > kMaxNudgedSpeed)
                return 0.0; // (above the limit, e.g. fit to fill: a nudge must not cut it down)
            // Whole tenths of a percent, so repeated nudges do not drift (1.1 + 0.1 ...).
            return std::clamp(std::round(c.speed * 1000.0 + deltaPercent * 10.0) / 1000.0,
                kMinNudgedSpeed, kMaxNudgedSpeed);
        });
    });
}

bool TimelineController::setSelectionSpeed(double speed)
{
    const QVector<quint64> ids = effectiveSelection();
    if (ids.isEmpty() || !(speed > 0.0))
        return false;
    return runEdit(project(), tr("Change Clip Speed"), [&](TimelineData& data) {
        return timelineedit::applyClipSpeedsSynced(
            data, ids, [speed](const ClipData&) { return speed; });
    });
}

} // namespace kk
