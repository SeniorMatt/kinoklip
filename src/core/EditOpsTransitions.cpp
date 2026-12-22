// SPDX-License-Identifier: GPL-3.0-or-later
// EditOps: transition windows, length / alignment changes and media-handle checks
// (declared in EditOps.h, spec 13.5 / 13.7 / 13.9).
#include "core/EditOps.h"
#include "core/EditBehaviour.h"
#include "core/EditOpsInternal.h"
#include "core/EffectRegistry.h"

#include <algorithm>

namespace kk::editops {

using namespace detail;

namespace {

/// The clips around one transition edge: the clip itself, the edge, the neighbour at the cut.
struct EdgeClips
{
    const ClipData* clip = nullptr;
    const ClipData* outgoing = nullptr; ///< left side of the cut (nullptr: fade-in)
    const ClipData* incoming = nullptr; ///< right side of the cut (nullptr: fade-out)
    const TrackData* track = nullptr;
};

EdgeClips edgeClips(const TimelineData& data, quint64 clipId, bool head)
{
    EdgeClips e;
    const auto loc = findClip(data, clipId);
    if (!loc)
        return e;
    e.track = data.track(loc->track);
    const auto& clips = e.track->clips;
    const size_t i = size_t(loc->clipIndex);
    e.clip = &clips[i];
    if (head) {
        e.incoming = e.clip;
        if (i > 0 && clips[i - 1].end() == e.clip->start)
            e.outgoing = &clips[i - 1];
    } else {
        e.outgoing = e.clip;
        if (i + 1 < clips.size() && clips[i + 1].start == e.clip->end())
            e.incoming = &clips[i + 1];
    }
    return e;
}

/// Frames before the cut for a transition of @p d frames (as TransitionData::framesBeforeCut).
int64_t beforeCut(int64_t d, TransitionAlignment alignment)
{
    TransitionData t;
    t.duration = d;
    t.alignment = alignment;
    return t.framesBeforeCut();
}

/// Ripple-trims clip @p clipId (and, with @p linked, linked clips whose same edge is on the
/// same frame) by @p delta frames at its head or tail; the sync-locked tracks follow.
void rippleTrimLinked(TimelineData& data, quint64 clipId, bool head, int64_t delta, bool linked)
{
    const ClipData* clip = clipById(data, clipId);
    if (!clip || delta == 0)
        return;
    const int64_t edge = head ? clip->start : clip->end();
    QVector<quint64> ids {clipId};
    if (linked) {
        for (quint64 id : linkedClips(data, clipId)) {
            const ClipData* other = clipById(data, id);
            if (id != clipId && other && (head ? other->start : other->end()) == edge)
                ids.append(id);
        }
    }
    rippleTrimSynced(data, ids, head, delta);
}

} // namespace

bool transitionOverlapped(const TransitionData& t)
{
    return t.overlap == TransitionOverlap::On
        || (t.overlap == TransitionOverlap::Unset && EditBehaviour::overlapTransitions());
}

bool transitionRipples(const TransitionData& t)
{
    return t.overlap == TransitionOverlap::On
        || (t.overlap != TransitionOverlap::Off && EditBehaviour::overlapTransitions());
}

quint64 cutNeighbour(const TimelineData& data, quint64 clipId, bool head)
{
    const EdgeClips e = edgeClips(data, clipId, head);
    if (!e.clip)
        return 0;
    const ClipData* other = head ? e.outgoing : e.incoming;
    return other ? other->id : 0;
}

std::optional<std::pair<int64_t, int64_t>> transitionWindow(
    const TimelineData& data, quint64 clipId, bool head)
{
    const EdgeClips e = edgeClips(data, clipId, head);
    if (!e.clip)
        return std::nullopt;
    const std::optional<TransitionData>& slot = head ? e.clip->transitionIn : e.clip->transitionOut;
    if (!slot)
        return std::nullopt;
    const int64_t d = std::max<int64_t>(1, slot->duration);
    if (e.outgoing && e.incoming) {
        const int64_t start
            = e.incoming->start - std::clamp<int64_t>(slot->framesBeforeCut(), 0, d);
        return std::make_pair(start, start + d);
    }
    const int64_t len = std::min(d, e.clip->duration);
    return head ? std::make_pair(e.clip->start, e.clip->start + len)
                : std::make_pair(e.clip->end() - len, e.clip->end());
}

int64_t maxTransitionDuration(const TimelineData& data, quint64 clipId, bool head,
    TransitionAlignment alignment, bool limitByHandles)
{
    const EdgeClips e = edgeClips(data, clipId, head);
    if (!e.clip)
        return 0;
    if (!e.outgoing || !e.incoming)
        return e.clip->duration; // a fade lies inside its clip
    const int64_t a = e.outgoing->duration;
    const int64_t b = e.incoming->duration;
    // Before the cut the window lies in the outgoing clip (and needs incoming handles), after
    // it in the incoming clip (and needs outgoing handles).
    const int64_t tailHandle
        = limitByHandles ? maxTailExtension(*e.outgoing, data.fps) : kUnbounded;
    const int64_t headHandle
        = limitByHandles ? maxHeadExtension(*e.incoming, data.fps) : kUnbounded;
    switch (alignment) {
    case TransitionAlignment::StartOnCut:
        return std::max<int64_t>(0, std::min(b, tailHandle));
    case TransitionAlignment::EndOnCut:
        return std::max<int64_t>(0, std::min(a, headHandle));
    case TransitionAlignment::Centre:
        break;
    }
    // d/2 frames before the cut, d - d/2 after: d <= 2a + 1 (before) and d <= 2b (after).
    const int64_t before = std::min(a, headHandle);
    const int64_t after = std::min(b, tailHandle);
    return std::max<int64_t>(0, std::min(2 * before + 1, 2 * after));
}

HandleShortfall transitionShortfall(const TimelineData& data, quint64 clipId, bool head,
    int64_t duration, TransitionAlignment alignment)
{
    HandleShortfall s;
    const EdgeClips e = edgeClips(data, clipId, head);
    if (!e.outgoing || !e.incoming || duration < 1)
        return s;
    const int64_t before = beforeCut(duration, alignment);
    const int64_t after = duration - before;
    s.outgoing = std::max<int64_t>(0, after - maxTailExtension(*e.outgoing, data.fps));
    s.incoming = std::max<int64_t>(0, before - maxHeadExtension(*e.incoming, data.fps));
    return s;
}

int64_t setTransitionDuration(TimelineData& data, quint64 clipId, bool head, int64_t frames)
{
    const auto loc = findClip(data, clipId);
    if (!loc || data.track(loc->track)->locked)
        return 0;
    ClipData& clip = data.track(loc->track)->clips[size_t(loc->clipIndex)];
    std::optional<TransitionData>& slot = head ? clip.transitionIn : clip.transitionOut;
    if (!slot)
        return 0;
    const int64_t limit
        = std::max<int64_t>(1, maxTransitionDuration(data, clipId, head, slot->alignment, false));
    slot->duration = std::clamp<int64_t>(frames, 1, limit);
    return slot->duration;
}

namespace {

/// Overlap model: ripples the track from the transition (fromDuration, fromAlignment) to
/// (wantDuration, wantAlignment) at the cut of @p clipId's edge, the clips giving or taking back
/// the frames of the window. Takes the nearest feasible length between the two (stepping towards
/// the old one) and returns it; nothing moves when that is the old one.
int64_t rippleOverlap(TimelineData& data, quint64 clipId, bool head, int64_t fromDuration,
    TransitionAlignment fromAlignment, int64_t wantDuration, TransitionAlignment wantAlignment,
    bool linked)
{
    const EdgeClips e = edgeClips(data, clipId, head);
    if (!e.clip || !e.outgoing || !e.incoming)
        return fromDuration;
    const int64_t outId = e.outgoing->id;
    const int64_t inId = e.incoming->id;
    const int64_t outLen = e.outgoing->duration;
    const int64_t inLen = e.incoming->duration;
    const int64_t tailRoom = maxTailExtension(*e.outgoing, data.fps);
    const int64_t headRoom = maxHeadExtension(*e.incoming, data.fps);
    const int64_t fromBefore = fromDuration > 0 ? beforeCut(fromDuration, fromAlignment) : 0;
    const int64_t fromAfter = fromDuration > 0 ? fromDuration - fromBefore : 0;
    // The overlap is the media both clips give to the window: its frames after the cut come
    // off the outgoing tail, those before the cut off the incoming head, so a longer
    // transition shortens the clips and the track closes up by the difference.
    const auto feasible = [&](int64_t d) {
        const int64_t before = d > 0 ? beforeCut(d, wantAlignment) : 0;
        const int64_t after = d - before;
        const int64_t da = after - fromAfter;
        const int64_t db = before - fromBefore;
        return outLen - da >= std::max<int64_t>(d > 0 ? 1 : 0, before)
            && inLen - db >= std::max<int64_t>(d > 0 ? 1 : 0, after) && -da <= tailRoom
            && -db <= headRoom;
    };
    int64_t target = std::max<int64_t>(0, wantDuration);
    const int64_t step = target > fromDuration ? -1 : 1;
    while (target != fromDuration && !feasible(target))
        target += step;
    const int64_t before = target > 0 ? beforeCut(target, wantAlignment) : 0;
    const int64_t da = (target - before) - fromAfter;
    const int64_t db = before - fromBefore;
    if (da)
        rippleTrimLinked(data, quint64(outId), false, -da, linked);
    if (db)
        rippleTrimLinked(data, quint64(inId), true, db, linked);
    return target;
}

} // namespace

int64_t setTransitionDurationOverlap(
    TimelineData& data, quint64 clipId, bool head, int64_t frames, bool linked)
{
    const EdgeClips e = edgeClips(data, clipId, head);
    if (!e.clip || !e.outgoing || !e.incoming)
        return setTransitionDuration(data, clipId, head, frames); // a fade: nothing to ripple
    const std::optional<TransitionData>& slot = head ? e.clip->transitionIn : e.clip->transitionOut;
    if (!slot || e.track->locked)
        return 0;
    if (!transitionRipples(*slot))
        return setTransitionDuration(data, clipId, head, frames);
    const int64_t current = std::max<int64_t>(1, slot->duration);
    // A transition made without an overlap gets the whole new length as one.
    const int64_t applied = transitionOverlapped(*slot) ? current : 0;
    const TransitionAlignment alignment = slot->alignment;
    const int64_t limit
        = std::max<int64_t>(1, maxTransitionDuration(data, clipId, head, alignment, false));
    const int64_t wanted = std::clamp<int64_t>(frames, 1, limit);
    const int64_t done
        = rippleOverlap(data, clipId, head, applied, alignment, wanted, alignment, linked);
    if (ClipData* clip = clipById(data, clipId)) {
        std::optional<TransitionData>& now = head ? clip->transitionIn : clip->transitionOut;
        if (!now)
            return 0;
        now->duration = done > 0 ? done : wanted; // clips too short: a length without overlap
        if (done > 0)
            now->overlap = TransitionOverlap::On;
        return now->duration;
    }
    return 0;
}

void overlapAfterPlace(TimelineData& data, quint64 clipId, bool head, int64_t previousDuration,
    TransitionAlignment previousAlignment, bool linked)
{
    const EdgeClips e = edgeClips(data, clipId, head);
    if (!e.clip || !e.outgoing || !e.incoming || e.track->locked)
        return;
    const std::optional<TransitionData>& slot = head ? e.clip->transitionIn : e.clip->transitionOut;
    if (!slot)
        return;
    const int64_t wanted = slot->duration;
    const TransitionAlignment alignment = slot->alignment;
    const int64_t done = rippleOverlap(data, clipId, head, std::max<int64_t>(0, previousDuration),
        previousAlignment, wanted, alignment, linked);
    // Nothing fits (clips too short): the transition keeps its length without an overlap.
    if (done < 1)
        return;
    if (ClipData* clip = clipById(data, clipId)) {
        std::optional<TransitionData>& now = head ? clip->transitionIn : clip->transitionOut;
        if (now) {
            now->duration = done;
            now->overlap = TransitionOverlap::On;
        }
    }
}

bool setTransitionOverlap(TimelineData& data, quint64 clipId, bool head, bool on, bool linked)
{
    const EdgeClips e = edgeClips(data, clipId, head);
    if (!e.clip || !e.outgoing || !e.incoming || e.track->locked)
        return false;
    const std::optional<TransitionData>& slot = head ? e.clip->transitionIn : e.clip->transitionOut;
    if (!slot)
        return false;
    const bool was = transitionOverlapped(*slot);
    const TransitionOverlap flag = on ? TransitionOverlap::On : TransitionOverlap::Off;
    if (was == on && slot->overlap == flag)
        return false;
    const int64_t duration = std::max<int64_t>(1, slot->duration);
    const TransitionAlignment alignment = slot->alignment;
    int64_t done = duration;
    if (was != on) {
        done = rippleOverlap(data, clipId, head, on ? 0 : duration, alignment, on ? duration : 0,
            alignment, linked);
        if (on && done < 1)
            return false; // the clips are too short to overlap at all
    }
    ClipData* clip = clipById(data, clipId);
    std::optional<TransitionData>& now = head ? clip->transitionIn : clip->transitionOut;
    now->overlap = flag;
    if (on)
        now->duration = done;
    return true;
}

bool placeTransitionOverlap(TimelineData& data, quint64 clipId, bool head,
    const TransitionData& transition, bool linked)
{
    if (!head) {
        if (const quint64 next = cutNeighbour(data, clipId, false)) {
            clipId = next;
            head = true;
        }
    }
    // The overlap a transition already at this cut has (the incoming clip's own wins).
    int64_t previous = 0;
    TransitionAlignment previousAlignment = TransitionAlignment::Centre;
    if (const ClipData* in = clipById(data, clipId)) {
        const ClipData* left = head ? clipById(data, cutNeighbour(data, clipId, true)) : nullptr;
        const std::optional<TransitionData>* there = nullptr;
        if (head && in->transitionIn)
            there = &in->transitionIn;
        else if (left && left->transitionOut)
            there = &left->transitionOut;
        if (there && transitionOverlapped(**there)) {
            previous = (*there)->duration;
            previousAlignment = (*there)->alignment;
        }
    }
    // Without the preference and with nothing overlapped at this edge: Resolve's placement.
    if (!EditBehaviour::overlapTransitions() && previous == 0)
        return placeTransition(data, clipId, head, transition);
    if (!placeTransition(data, clipId, head, transition, false))
        return false;
    overlapAfterPlace(data, clipId, head, previous, previousAlignment, linked);
    return true;
}

bool removeTransitionOverlap(TimelineData& data, quint64 clipId, bool head, bool linked)
{
    const auto loc = findClip(data, clipId);
    if (!loc || data.track(loc->track)->locked)
        return false;
    ClipData* clip = clipById(data, clipId);
    std::optional<TransitionData>& slot = head ? clip->transitionIn : clip->transitionOut;
    if (!slot)
        return false;
    if (transitionOverlapped(*slot)) {
        // The frames the overlap took come back as far as the clips' media allows.
        const int64_t duration = slot->duration;
        const TransitionAlignment alignment = slot->alignment;
        rippleOverlap(data, clipId, head, duration, alignment, 0, alignment, linked);
        clip = clipById(data, clipId);
    }
    (head ? clip->transitionIn : clip->transitionOut).reset();
    return true;
}

bool setTransitionAlignment(
    TimelineData& data, quint64 clipId, bool head, TransitionAlignment alignment)
{
    const auto loc = findClip(data, clipId);
    if (!loc || data.track(loc->track)->locked)
        return false;
    const int64_t limit
        = std::max<int64_t>(1, maxTransitionDuration(data, clipId, head, alignment, false));
    ClipData& clip = data.track(loc->track)->clips[size_t(loc->clipIndex)];
    std::optional<TransitionData>& slot = head ? clip.transitionIn : clip.transitionOut;
    if (!slot || slot->alignment == alignment)
        return false;
    const int64_t oldDuration = slot->duration;
    const TransitionAlignment oldAlignment = slot->alignment;
    const bool ripples = transitionRipples(*slot);
    const int64_t applied = transitionOverlapped(*slot) ? oldDuration : 0;
    slot->alignment = alignment;
    slot->duration = std::min(slot->duration, limit);
    if (ripples)
        overlapAfterPlace(data, clipId, head, applied, oldAlignment, true);
    return true;
}

bool retypeTransition(TimelineData& data, quint64 clipId, bool head, const QString& typeId)
{
    const auto loc = findClip(data, clipId);
    if (!loc || data.track(loc->track)->locked)
        return false;
    ClipData* clip = clipById(data, clipId);
    std::optional<TransitionData>& slot = head ? clip->transitionIn : clip->transitionOut;
    if (!slot || !EffectRegistry::instance().find(typeId))
        return false;
    TransitionData made = EffectRegistry::instance().createTransition(typeId, slot->duration);
    made.duration = slot->duration;
    made.alignment = slot->alignment;
    made.overlap = slot->overlap;
    slot = made;
    return true;
}

bool placeTransition(TimelineData& data, quint64 clipId, bool head,
    const TransitionData& transition, bool limitByHandles)
{
    if (!head) {
        if (const quint64 next = cutNeighbour(data, clipId, false)) {
            clipId = next;
            head = true;
        }
    }
    const auto loc = findClip(data, clipId);
    if (!loc || data.track(loc->track)->locked)
        return false;
    int64_t limit = maxTransitionDuration(data, clipId, head, transition.alignment, limitByHandles);
    if (limitByHandles) {
        // Resolve shortens a transition to the media the clips have beyond the cut, but a sliver
        // of a transition (or none, clips cut at the end of their media) helps nobody: when the
        // handles give less than half of the length asked for, the transition keeps its length
        // and the frames beyond the media hold the clips' edge frames (issue 45).
        const int64_t wanted = std::max<int64_t>(1, transition.duration);
        if (limit < 1 || limit < (wanted + 1) / 2)
            limit = maxTransitionDuration(data, clipId, head, transition.alignment, false);
    }
    if (limit < 1)
        return false;
    const quint64 previous = head ? cutNeighbour(data, clipId, true) : 0;
    ClipData& clip = data.track(loc->track)->clips[size_t(loc->clipIndex)];
    std::optional<TransitionData>& slot = head ? clip.transitionIn : clip.transitionOut;
    slot = transition;
    slot->overlap = TransitionOverlap::Plain; // a copy of an overlapped one moves nothing by itself
    slot->duration = std::clamp<int64_t>(slot->duration, 1, limit);
    if (ClipData* left = previous ? clipById(data, previous) : nullptr)
        left->transitionOut.reset(); // one transition per cut
    return true;
}

bool transitionNeedsTrim(const TimelineData& data, quint64 clipId, bool head,
    const TransitionData& transition)
{
    if (!head) {
        clipId = cutNeighbour(data, clipId, false); // a tail with no next clip is a fade
        if (!clipId)
            return false;
    }
    if (EditBehaviour::overlapTransitions())
        return false; // the overlap gives the window its frames (spec 275)
    const ClipData* clip = clipById(data, clipId);
    const quint64 outId = cutNeighbour(data, clipId, true);
    if (!clip || !outId)
        return false;
    const ClipData* out = clipById(data, outId);
    if (clip->transitionIn || out->transitionOut)
        return false; // replacing a transition keeps its length (old projects stay as they are)
    const int64_t d = std::min(std::max<int64_t>(1, transition.duration),
        maxTransitionDuration(data, clipId, true, transition.alignment, false));
    return d >= 1 && transitionShortfall(data, clipId, true, d, transition.alignment).any();
}

bool trimForTransition(TimelineData& data, quint64 clipId, bool head, bool linked)
{
    if (EditBehaviour::overlapTransitions())
        return false; // overlap mode: placeTransitionOverlap() ripples instead
    if (!head) {
        const quint64 next = cutNeighbour(data, clipId, false);
        if (!next)
            return false;
        clipId = next;
    }
    const ClipData* in = clipById(data, clipId);
    const quint64 outId = cutNeighbour(data, clipId, true);
    if (!in || !in->transitionIn || !outId)
        return false;
    const int64_t a = clipById(data, outId)->duration;
    const int64_t b = in->duration;
    const TransitionData t = *in->transitionIn;
    // The longest length (down from the one asked for) whose trims still leave the window's
    // own frames in both clips: trimming the outgoing tail by x also takes x frames from the
    // frames before the cut.
    int64_t chosen = 0;
    HandleShortfall s;
    for (int64_t d = std::max<int64_t>(1, t.duration); d >= 1 && !chosen; --d) {
        const HandleShortfall c = transitionShortfall(data, clipId, true, d, t.alignment);
        const int64_t before = beforeCut(d, t.alignment);
        if (a - c.outgoing >= std::max<int64_t>(1, before)
            && b - c.incoming >= std::max<int64_t>(1, d - before)) {
            chosen = d;
            s = c;
        }
    }
    if (!chosen || (!s.any() && chosen == t.duration))
        return false;
    rippleTrimLinked(data, outId, false, -s.outgoing, linked);
    rippleTrimLinked(data, clipId, true, s.incoming, linked);
    std::optional<TransitionData>& made = clipById(data, clipId)->transitionIn;
    made->duration = chosen;
    if (s.any())
        made->overlap = TransitionOverlap::On; // a new length moves the clips along (#45)
    return true;
}

void fitTransitions(TimelineData& data, const QVector<quint64>& clipIds)
{
    for (quint64 id : clipIds) {
        if (!clipById(data, id))
            continue;
        for (const bool head : {true, false}) {
            ClipData* clip = clipById(data, id);
            std::optional<TransitionData>& slot = head ? clip->transitionIn : clip->transitionOut;
            if (!slot)
                continue;
            const quint64 next = head ? 0 : cutNeighbour(data, id, false);
            const ClipData* incoming = next ? clipById(data, next) : nullptr;
            const int64_t limit = maxTransitionDuration(data, id, head, slot->alignment, false);
            if (limit < 1 || (incoming && incoming->transitionIn))
                slot.reset();
            else
                slot->duration = std::clamp<int64_t>(slot->duration, 1, limit);
        }
    }
}

} // namespace kk::editops
