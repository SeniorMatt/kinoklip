// SPDX-License-Identifier: GPL-3.0-or-later
// TimelineController, part 3: the default transition (Ctrl+T) with the insufficient-handles
// question, transition alignment and length (spec 13.1-13.9).
#include "core/EditBehaviour.h"
#include "core/EffectRegistry.h"
#include "core/Project.h"
#include "core/SelectionModel.h"
#include "core/Timeline.h"
#include "ui/common/AppContext.h"
#include "ui/effects/EffectActions.h"
#include "ui/timeline/TimelineController.h"
#include "ui/timeline/TimelineEditUtil.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace kk {

namespace ops = editops;
using timelineedit::runEdit;

bool TimelineController::addTransition(const QString& typeId)
{
    const TimelineData& d = timeline()->data();
    // A given type fits only its own kind of track.
    std::optional<TrackType> onlyType;
    if (!typeId.isEmpty()) {
        const EffectDescriptor* desc = EffectRegistry::instance().find(typeId);
        if (!desc
            || (desc->category != EffectCategory::Transition
                && desc->category != EffectCategory::AudioTransition))
            return false;
        onlyType
            = desc->category == EffectCategory::Transition ? TrackType::Video : TrackType::Audio;
    }
    const int64_t playhead = timeline()->playhead();

    // Edges that get a transition: (clip id, head?).
    QVector<std::pair<quint64, bool>> edges;
    const QVector<quint64> selected = effectiveSelection();
    if (!m_selectedEdit.isEmpty()) {
        // The selected edit point (spec 13.2).
        if (m_selectedEdit.headClip)
            edges.append({m_selectedEdit.headClip, true});
        else
            edges.append({m_selectedEdit.tailClip, false});
    } else if (!selected.isEmpty()) {
        // Both ends of every selected clip (spec 13.2).
        for (quint64 id : selected) {
            edges.append({id, true});
            edges.append({id, false});
        }
    } else {
        // The edge closest to the playhead on the auto-select video tracks (spec 13.2).
        quint64 bestId = 0;
        bool bestHead = true;
        int64_t bestDistance = std::numeric_limits<int64_t>::max();
        const ops::TrackFilter accept = ops::autoSelectTracks();
        for (size_t i = 0; i < d.videoTracks.size(); ++i) {
            if (!accept(TrackRef {TrackType::Video, int(i)}, d.videoTracks[i]))
                continue;
            for (const ClipData& c : d.videoTracks[i].clips) {
                const int64_t dh = std::abs(c.start - playhead);
                const int64_t dt = std::abs(c.end() - playhead);
                if (dh < bestDistance) {
                    bestId = c.id;
                    bestHead = true;
                    bestDistance = dh;
                }
                if (dt < bestDistance) {
                    bestId = c.id;
                    bestHead = false;
                    bestDistance = dt;
                }
            }
        }
        if (bestId)
            edges.append({bestId, bestHead});
    }

    // A tail that touches the next clip is the same cut as that clip's head: the transition
    // is stored on the right-hand clip (transitionIn). Existing transitions are kept.
    struct Edge
    {
        quint64 clip;
        bool head;
        int64_t frames;
        TrackType type; ///< picks the default transition: Cross Dissolve / Cross Fade +3 dB
        bool needsTrim;
    };
    QVector<Edge> todo;
    QVector<std::pair<quint64, bool>> retype; ///< existing transitions to change to typeId
    const int64_t standard = project()->standardTransitionFrames();
    bool anyMissing = false;
    for (auto [clipId, head] : std::as_const(edges)) {
        if (!head) {
            if (const quint64 next = ops::cutNeighbour(d, clipId, false)) {
                clipId = next;
                head = true;
            }
        }
        const auto loc = ops::findClip(d, clipId);
        if (!loc || d.track(loc->track)->locked || (onlyType && loc->track.type != *onlyType))
            continue;
        const ClipData& clip = d.track(loc->track)->clips[size_t(loc->clipIndex)];
        if ((head ? clip.transitionIn : clip.transitionOut).has_value()) {
            // Ctrl+T keeps it; a chosen type replaces the type only.
            if (onlyType && (head ? clip.transitionIn : clip.transitionOut)->type != typeId)
                retype.append({clipId, head});
            continue;
        }
        if (std::any_of(todo.cbegin(), todo.cend(),
                [&](const Edge& e) { return e.clip == clipId && e.head == head; }))
            continue;
        const int64_t frames = std::min(standard,
            ops::maxTransitionDuration(d, clipId, head, TransitionAlignment::Centre, false));
        if (frames < 1)
            continue;
        TransitionData probe;
        probe.duration = frames;
        const bool needsTrim = ops::transitionNeedsTrim(d, clipId, head, probe);
        anyMissing |= needsTrim;
        todo.append({clipId, head, frames, loc->track.type, needsTrim});
    }
    if (todo.isEmpty() && retype.isEmpty())
        return false;

    // Not enough media for the transition (spec 13.7, 257): ask once for all edits.
    const HandleChoice choice = transitiontrim::choose(anyMissing);
    if (choice == HandleChoice::Cancel)
        return false;

    return runEdit(project(), tr("Add Transition"), [&](TimelineData& data) {
        bool changed = false;
        for (const auto& [clipId, head] : std::as_const(retype)) {
            changed |= ops::retypeTransition(data, clipId, head, typeId);
        }
        for (Edge e : std::as_const(todo)) {
            if (e.frames < 1)
                continue;
            ClipData* clip = ops::clipById(data, e.clip);
            std::optional<TransitionData>& slot = e.head ? clip->transitionIn : clip->transitionOut;
            // Default transition (Ctrl+T): the project's standard transition and length.
            slot = EffectRegistry::instance().createTransition(
                typeId.isEmpty() ? effectactions::defaultTransitionId(*project(), e.type) : typeId,
                e.frames);
            if (EditBehaviour::overlapTransitions())
                ops::overlapAfterPlace(
                    data, e.clip, e.head, 0, TransitionAlignment::Centre, ops::kOverlapLinked);
            else if (choice == HandleChoice::TrimClips && e.needsTrim)
                ops::trimForTransition(data, e.clip, e.head, m_linked);
            changed = true;
        }
        return changed;
    });
}

bool TimelineController::copyTransition()
{
    const auto ref = m_ctx.selection->transition();
    if (!ref)
        return false;
    const auto loc = ops::findClip(timeline()->data(), ref->clipId);
    const ClipData* clip = ops::clipById(timeline()->data(), ref->clipId);
    if (!loc || !clip)
        return false;
    const auto& slot = ref->head ? clip->transitionIn : clip->transitionOut;
    if (!slot)
        return false;
    m_transitionBoard = TransitionBoard {*slot, loc->track.type};
    return true;
}

bool TimelineController::pasteTransition()
{
    if (!m_transitionBoard)
        return false;
    const TimelineData& d = timeline()->data();
    // Targets: (clip id, head?). A selected transition, else the selected edit point, else
    // both ends of every selected clip (as Ctrl+T, spec 13.2).
    QVector<std::pair<quint64, bool>> edges;
    const QVector<quint64> selected = effectiveSelection();
    if (const auto t = m_ctx.selection->transition()) {
        edges.append({t->clipId, t->head});
    } else if (!m_selectedEdit.isEmpty()) {
        if (m_selectedEdit.headClip)
            edges.append({m_selectedEdit.headClip, true});
        else
            edges.append({m_selectedEdit.tailClip, false});
    } else {
        for (quint64 id : selected) {
            edges.append({id, true});
            edges.append({id, false});
        }
    }
    QVector<std::pair<quint64, bool>> todo;
    for (auto [clipId, head] : std::as_const(edges)) {
        if (!head) {
            if (const quint64 next = ops::cutNeighbour(d, clipId, false)) {
                clipId = next;
                head = true;
            }
        }
        const auto loc = ops::findClip(d, clipId);
        if (!loc || loc->track.type != m_transitionBoard->trackType || d.track(loc->track)->locked
            || todo.contains({clipId, head}))
            continue;
        todo.append({clipId, head});
    }
    if (todo.isEmpty())
        return false;
    const TransitionData board = m_transitionBoard->transition;
    bool anyMissing = false;
    for (const auto& [clipId, head] : std::as_const(todo))
        anyMissing |= ops::transitionNeedsTrim(d, clipId, head, board);
    const HandleChoice choice = transitiontrim::choose(anyMissing);
    if (choice == HandleChoice::Cancel)
        return false;
    QVector<TransitionRef> placed;
    const bool changed = runEdit(project(), tr("Paste Transition"), [&](TimelineData& data) {
        for (const auto& [clipId, head] : std::as_const(todo)) {
            const bool trim = choice == HandleChoice::TrimClips
                && ops::transitionNeedsTrim(data, clipId, head, board);
            if (ops::placeTransitionOverlap(data, clipId, head, board, ops::kOverlapLinked)) {
                if (trim)
                    ops::trimForTransition(data, clipId, head, m_linked);
                placed.append({clipId, head});
            }
        }
        return !placed.isEmpty();
    });
    if (changed && placed.size() == 1)
        selectTransition(placed.front());
    return changed;
}

bool TimelineController::setTransitionAlignment(
    quint64 clipId, bool head, TransitionAlignment alignment)
{
    return runEdit(project(), tr("Transition Alignment"), [&](TimelineData& data) {
        return ops::setTransitionAlignment(data, clipId, head, alignment);
    });
}

bool TimelineController::setTransitionDuration(quint64 clipId, bool head, int64_t frames)
{
    return runEdit(project(), tr("Change Transition Length"), [&](TimelineData& data) {
        const ClipData* clip = ops::clipById(data, clipId);
        const auto& slot = clip ? (head ? clip->transitionIn : clip->transitionOut)
                                : std::optional<TransitionData> {};
        const int64_t before = slot ? slot->duration : 0;
        return before > 0
            && ops::setTransitionDurationOverlap(data, clipId, head, frames, ops::kOverlapLinked) != before;
    });
}

bool TimelineController::setTransitionOverlap(quint64 clipId, bool head, bool on)
{
    return runEdit(project(), tr("Overlap Clips"), [&](TimelineData& data) {
        return ops::setTransitionOverlap(data, clipId, head, on, ops::kOverlapLinked);
    });
}

void TimelineController::selectTransition(const TransitionRef& ref)
{
    const bool hadEdit = !m_selectedEdit.isEmpty() || m_selectedGap;
    m_selectedEdit = {};
    m_moreEdits.clear();
    m_selectedGap.reset();
    m_ctx.selection->selectTransition(ref);
    if (hadEdit)
        emit stateChanged();
}

bool TimelineController::deleteTransition(const TransitionRef& ref)
{
    const bool changed = runEdit(project(), tr("Delete Transition"), [&](TimelineData& data) {
        const auto loc = ops::findClip(data, ref.clipId);
        const TrackData* track = loc ? data.track(loc->track) : nullptr;
        ClipData* clip = ops::clipById(data, ref.clipId);
        if (!clip || !track || track->locked)
            return false;
        if (!(ref.head ? clip->transitionIn : clip->transitionOut))
            return false;
        return ops::removeTransitionOverlap(data, ref.clipId, ref.head, ops::kOverlapLinked);
    });
    if (changed && m_ctx.selection->transition() == ref)
        m_ctx.selection->clear();
    return changed;
}

} // namespace kk
