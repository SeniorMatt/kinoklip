// SPDX-License-Identifier: GPL-3.0-or-later
// TimelineWidget input state machine: press -> (threshold) -> drag mode -> release / Esc.
//
// Every editing drag follows the same pattern:
//   startDrag():  copy the timeline into Drag::origin, Project::beginEdit()
//   updateDrag(): restore origin, re-apply the operation with the total delta, notifyChanged()
//   finishDrag(): Project::endEdit()  (one undo step)   |   cancelDrag(): Project::cancelEdit()
// Re-applying from the origin keeps overwrite semantics exact (moving a clip back and forth
// over another one does not chew it up) at the cost of one TimelineData copy per mouse move,
// which is cheap compared with a repaint (a few hundred microseconds for 2,000 clips).
#include "core/EditBehaviour.h"
#include "core/EditOps.h"
#include "core/KeyframeOps.h"
#include "core/Project.h"
#include "core/SelectionModel.h"
#include "core/Timeline.h"
#include "core/TransitionTrim.h"
#include "ui/audio/VoiceOverController.h"
#include "ui/audio/VoiceOverMenu.h"
#include "ui/common/AppContext.h"
#include "ui/common/UiAnimation.h"
#include "ui/keyframes/KeyframeItemModel.h"
#include "ui/timeline/AutomationLanes.h"
#include "ui/timeline/KeyframeLanes.h"
#include "ui/timeline/TimelineController.h"
#include "ui/timeline/TimelineWidget.h"

#include <QApplication>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QScrollBar>
#include <QToolTip>

#include <algorithm>
#include <climits>
#include <cmath>
#include <limits>

namespace kk {

using namespace timelinemetrics;
namespace ops = editops;

namespace {
constexpr int kTrimThresholdPx = 2; ///< trims start almost immediately (frame accuracy)
constexpr int kAutoScrollZonePx = 24; ///< near the left/right edge a drag scrolls the view
constexpr int kAutoScrollMaxPx = 40; ///< per timer tick at the very edge
constexpr int kDragOutMarginPx = 12; ///< a move dragged this far out of the view leaves it
} // namespace

// ---- Helpers ----

int64_t TimelineWidget::snapToleranceFrames() const
{
    return int64_t(ops::kSnapDistancePx / m_layout.pixelsPerFrame());
}

std::optional<int64_t> TimelineWidget::snapFrame(int64_t frame) const
{
    if (!m_controller->snappingNow(m_drag.live))
        return std::nullopt;
    return ops::snapToNearest(m_drag.snaps, frame, snapToleranceFrames());
}

std::vector<int64_t> TimelineWidget::scrubSnapCandidates() const
{
    // Edges, marks and markers (not the playhead itself), plus the keys the user can see in an
    // editor: those of the selected items (as the Keyframes panel shows them) and of the clips
    // with an open lane. Every animated clip's keys would make the ruler sticky (spec 11.9).
    const TimelineData& data = m_ctx.project->timeline()->data();
    QVector<quint64> clips = keyframeitems::build(data, m_ctx.selection->clips(), false).allClips();
    clips += m_keyframeLanes->openClips();
    return keyframeops::withKeySnapTargets(ops::snapCandidates(data, -1), data, clips);
}

void TimelineWidget::openEdit(const QString& label)
{
    m_drag.origin = m_ctx.project->timeline()->data();
    m_ctx.project->beginEdit(label);
    m_drag.editOpen = true;
}

void TimelineWidget::restoreOrigin()
{
    m_ctx.project->timeline()->mutableData() = m_drag.origin;
}

// ---- Mouse events ----

void TimelineWidget::mousePressEvent(QMouseEvent* event)
{
    setFocus(Qt::MouseFocusReason);
    if (m_drag.mode != DragMode::None)
        return;
    const QPointF pos = event->position();
    if (m_options.readOnly) {
        // The ruler scrubs and the middle button pans; everything else is out of reach.
        const TimelineData& view = m_ctx.project->timeline()->data();
        m_drag = Drag {};
        m_drag.pressPos = pos;
        m_drag.lastPos = pos;
        m_drag.modifiers = event->modifiers();
        m_drag.hit = m_layout.hitTest(view, pos);
        m_drag.scrollXAtPress = horizontalScrollBar()->value();
        m_drag.scrollYAtPress = verticalScrollBar()->value();
        if (event->button() == Qt::MiddleButton) {
            m_drag.mode = DragMode::Pan;
            viewport()->setCursor(Qt::ClosedHandCursor);
        } else if (event->button() == Qt::LeftButton
            && m_drag.hit.area == TimelineHit::Area::Ruler) {
            pressRuler(pos);
        }
        return;
    }
    // Keyframe / curve editor toggle buttons on animated clips (KeyframeLanes).
    if (event->button() == Qt::LeftButton && m_keyframeLanes->clickClipButton(pos))
        return;
    // Retime controls (Ctrl+R) win over the clip body under them.
    if (event->button() == Qt::LeftButton && pressRetime(pos))
        return;
    if (event->button() == Qt::LeftButton && pressWarp(pos))
        return;
    if (event->button() == Qt::LeftButton && pressRemixEnd(pos))
        return;
    const TimelineData& data = m_ctx.project->timeline()->data();
    m_drag = Drag {};
    m_drag.pressPos = pos;
    m_drag.lastPos = pos;
    m_drag.modifiers = event->modifiers();
    m_drag.live = event->modifiers();
    m_drag.hit = m_layout.hitTest(data, pos);
    m_drag.scrollXAtPress = horizontalScrollBar()->value();
    m_drag.scrollYAtPress = verticalScrollBar()->value();
    const TimelineHit& hit = m_drag.hit;

    if (event->button() == Qt::MiddleButton) {
        m_drag.mode = DragMode::Pan;
        viewport()->setCursor(Qt::ClosedHandCursor);
        return;
    }
    if (event->button() != Qt::LeftButton)
        return;

    switch (hit.area) {
    case TimelineHit::Area::Ruler:
        if (pressRulerMarker(pos, event->modifiers()))
            return;
        // A click elsewhere on the ruler deselects the markers (the clips stay).
        if (!(event->modifiers() & (Qt::ShiftModifier | Qt::ControlModifier)))
            m_ctx.selection->clearMarkers();
        pressRuler(pos);
        return;
    case TimelineHit::Area::Header:
        headerClick(hit);
        return;
    case TimelineHit::Area::HeaderResize:
        startDrag(DragMode::ResizeTrack);
        return;
    case TimelineHit::Area::Divider:
        startDrag(DragMode::ResizeDivider);
        return;
    case TimelineHit::Area::None:
        // The empty space above and below the tracks: a click deselects, a drag draws the
        // rubber band like on an empty part of a track (spec 7.5).
        if (pos.x() >= m_layout.headerWidth() && pos.y() >= rulerHeight()
            && m_controller->tool() != TimelineTool::Blade) {
            if (!(m_drag.modifiers & (Qt::ShiftModifier | Qt::ControlModifier))) {
                m_ctx.selection->clear();
                m_controller->setSelectedEdit({});
            }
            m_drag.baseSelection = m_ctx.selection->clips();
            m_drag.baseMarkers = m_ctx.selection->markers();
            m_drag.pending = DragMode::RubberBand;
            m_drag.mode = DragMode::Pending;
        }
        return;
    case TimelineHit::Area::Track:
    case TimelineHit::Area::Clip:
        break;
    }

    const TimelineTool tool = m_controller->tool();
    // Clips on a locked track cannot be selected, trimmed or moved (Resolve): a press there
    // acts like one on the empty track area (spec 12.16).
    const TrackData* pressedTrack = data.track(hit.track);
    const bool onClip
        = hit.area == TimelineHit::Area::Clip && !(pressedTrack && pressedTrack->locked);
    if (tool == TimelineTool::Blade) {
        if (onClip)
            bladeAt(hit);
        return;
    }
    // Outer edges of a transition change its length (spec 13.9); they win over the clip body.
    if (const auto edge = transitionEdgeAt(pos)) {
        m_drag.transition = *edge;
        m_drag.pending = DragMode::TransitionEdge;
        m_drag.mode = DragMode::Pending;
        return;
    }
    // A click on a transition block selects it (spec 13.10); the cut under it is reached
    // from the clip edges outside the block or with the transition's outer edges.
    if (const auto t = transitionAt(pos)) {
        m_controller->selectTransition(*t);
        // Alt+drag copies it onto another edit point (owner request 0.4.0). Alt may be held at
        // the press or pressed once the drag has begun (a window manager that grabs Alt+drag
        // never delivers the press, so the user presses Alt after the click, as in Resolve).
        if (tool == TimelineTool::Select) {
            m_drag.copySource = *t;
            m_drag.pending = DragMode::TransitionCopy;
            m_drag.mode = DragMode::Pending;
        }
        return;
    }
    // The fx badge selects the clip and opens its effects in the Inspector.
    if (const quint64 fx = fxBadgeAt(pos); fx && !(m_drag.modifiers & Qt::ControlModifier)) {
        m_ctx.selection->setClips(clickedWithLinks(fx));
        emit inspectRequested(fx, InspectTarget::Effects);
        return;
    }
    // Fade handles, volume keys and the level line (selection tool, spec 31).
    if (onClip && tool == TimelineTool::Select && pressLevels(pos, hit))
        return;
    const EditBehaviour behaviour = EditBehaviour::fromSettings();
    if (!onClip) {
        // Empty track area: a plain click clears the selection and selects the gap under the
        // pointer, if any (spec 10.5); dragging draws a rubber band.
        const bool additive = m_drag.modifiers & (Qt::ShiftModifier | Qt::ControlModifier);
        if (!additive) {
            m_ctx.selection->clear();
            m_controller->setSelectedEdit({});
            m_controller->selectGapAt(hit.track, int64_t(std::floor(hit.frame)));
        }
        m_drag.baseSelection = m_ctx.selection->clips();
        m_drag.baseMarkers = m_ctx.selection->markers();
        m_drag.pending = DragMode::RubberBand;
        m_drag.mode = DragMode::Pending;
        return;
    }

    const bool edge = hit.part == ClipPart::Head || hit.part == ClipPart::Tail;
    if (edge) {
        // An edge press selects the edit point (spec 7.6) and, when dragged, trims it.
        // At a cut between two touching clips the narrow centre zone rolls (both tools; the
        // selection tool only if EditBehaviour allows it), either side trims that side.
        bool roll = false;
        if (hit.cutLeft && hit.cutRight) {
            const ClipData* left = ops::clipById(data, hit.cutLeft);
            const double cutX = left ? m_layout.frameToX(double(left->end())) : -1e9;
            const bool centre = std::abs(pos.x() - cutX) <= kRollZonePx;
            roll = centre && (tool == TimelineTool::Trim || behaviour.selectToolRollsAtCut);
        }
        const bool head = hit.part == ClipPart::Head;
        const EditPointSelection sel = roll ? EditPointSelection {hit.cutLeft, hit.cutRight}
            : head                          ? EditPointSelection {0, hit.clipId}
                                            : EditPointSelection {hit.clipId, 0};
        // Ctrl+click adds the edit point to the selection (or takes it out, spec 104.1); a
        // press on one that is selected already keeps the selection, so that dragging trims
        // them all (a click without drag then selects just that one).
        if (m_drag.modifiers & Qt::ControlModifier) {
            m_controller->toggleSelectedEdit(sel);
            if (!m_controller->isEditSelected(sel))
                return;
        } else if (m_controller->isEditSelected(sel) && m_controller->selectedEdits().size() > 1) {
            m_drag.editOnRelease = std::pair {sel.tailClip, sel.headClip};
        } else {
            m_controller->setSelectedEdit(sel);
        }
        m_drag.multiLead = {sel.tailClip, sel.headClip};
        // The Cut page's timeline ripples with the selection tool too.
        m_drag.ripple = tool == TimelineTool::Trim || m_options.rippleEdgeTrims;
        if (m_controller->selectedEdits().size() > 1) {
            m_drag.pending = DragMode::TrimMulti;
        } else if (roll) {
            m_drag.pending = DragMode::Roll;
        } else {
            m_drag.pending = head ? DragMode::TrimHead : DragMode::TrimTail;
        }
        m_drag.mode = DragMode::Pending;
        return;
    }

    // Ctrl+Shift drag on a clip body (selection tool): swap / shuffle insert (spec 21.6).
    // Select the clip without the Ctrl/Shift toggle.
    if (tool == TimelineTool::Select
        && (m_drag.modifiers & (Qt::ControlModifier | Qt::ShiftModifier))
            == (Qt::ControlModifier | Qt::ShiftModifier)) {
        m_ctx.selection->setClips(clickedWithLinks(hit.clipId));
        m_drag.pending = DragMode::Shuffle;
        m_drag.mode = DragMode::Pending;
        return;
    }
    clickSelect(hit, m_drag.modifiers);
    if (!m_ctx.selection->isSelected(hit.clipId))
        return; // Ctrl/Shift-click deselected it: nothing to drag
    if (tool == TimelineTool::Trim) {
        // Trim tool on a clip body: the name band slides, the rest slips (spec 8.6); Alt
        // swaps the two.
        bool slide = false;
        if (behaviour.trimToolSlideInNameBar) {
            if (const ClipData* c = ops::clipById(data, hit.clipId)) {
                const QRectF r = m_layout.clipRect(hit.row, *c);
                slide = pos.y() >= r.bottom() - clipNameBandPx();
            }
        }
        if (m_drag.modifiers & Qt::AltModifier)
            slide = !slide;
        m_drag.pending = slide ? DragMode::Slide : DragMode::Slip;
        m_controller->setSlideClip(slide ? hit.clipId : 0); // , / . and dynamic trim (8.20)
    } else {
        m_drag.pending = DragMode::Move;
    }
    m_drag.mode = DragMode::Pending;
}

void TimelineWidget::mouseMoveEvent(QMouseEvent* event)
{
    const QPointF pos = event->position();
    if (m_drag.mode == DragMode::None) {
        updateHover(pos);
        return;
    }
    m_drag.lastPos = pos;
    m_drag.live = event->modifiers();
    if (m_drag.mode == DragMode::Pending) {
        const bool trim = m_drag.pending == DragMode::TrimHead
            || m_drag.pending == DragMode::TrimTail || m_drag.pending == DragMode::TrimMulti || m_drag.pending == DragMode::Roll
            || m_drag.pending == DragMode::TransitionEdge || m_drag.pending == DragMode::RetimePoint
            || m_drag.pending == DragMode::WarpPoint || m_drag.pending == DragMode::RemixEnd
            || m_drag.pending == DragMode::Fade || m_drag.pending == DragMode::FadeCurve
            || m_drag.pending == DragMode::LevelLine || m_drag.pending == DragMode::LevelKey;
        const int threshold = trim ? kTrimThresholdPx : QApplication::startDragDistance();
        if ((pos - m_drag.pressPos).manhattanLength() < threshold)
            return;
        if (m_drag.pending == DragMode::TransitionCopy
            && !((m_drag.modifiers | event->modifiers()) & Qt::AltModifier))
            return; // a plain drag of a transition block does nothing; it waits for Alt
        startDrag(m_drag.pending);
        if (m_drag.mode == DragMode::None)
            return; // a gesture that ends once dragged (a ruler click, spec 48.1)
    }
    // Stacked timelines: a clip move dragged out of the view above or below becomes a copy
    // drag towards the other timeline (spec 31.9).
    if (m_drag.mode == DragMode::Move && m_clipDragOut && !m_drag.duplicate
        && (pos.y() < -kDragOutMarginPx || pos.y() > viewport()->height() + kDragOutMarginPx)) {
        const QVector<quint64> clips = m_drag.clips;
        const int64_t grab
            = int64_t(std::floor(m_layout.xToFrame(m_drag.pressPos.x()))) - m_drag.minStart;
        cancelDrag();
        m_clipDragOut(clips, std::max<int64_t>(0, grab));
        return;
    }
    updateDrag(pos);
    // Auto-scroll while dragging near the left/right edge.
    const bool scrolls = m_drag.mode != DragMode::Pan && m_drag.mode != DragMode::ResizeTrack
        && m_drag.mode != DragMode::ResizeDivider;
    const bool nearEdge = pos.x() > viewport()->width() - kAutoScrollZonePx
        || (pos.x() < m_layout.headerWidth() + kAutoScrollZonePx && pos.x() > 0);
    if (scrolls && nearEdge) {
        if (!m_autoScroll.isActive())
            m_autoScroll.start();
    } else {
        m_autoScroll.stop();
    }
}

void TimelineWidget::mouseReleaseEvent(QMouseEvent* event)
{
    if (m_drag.mode == DragMode::None)
        return;
    if (m_drag.mode == DragMode::Pan && event->button() != Qt::MiddleButton)
        return;
    if (m_drag.mode != DragMode::Pan && event->button() != Qt::LeftButton)
        return;
    if (m_drag.mode == DragMode::Pending) {
        // A click on a ruler marker (no drag) moves the playhead to it, like a scrub click.
        if (m_drag.pending == DragMode::MarkerMove && !m_drag.markerToggled) {
            if (m_drag.markerSelectOnRelease)
                selectOnlyMarker(m_drag.markerFrame);
            m_ctx.project->timeline()->setPlayhead(m_drag.markerFrame);
        }
        // A ruler click with "jump at once" off (spec 48.1).
        if (m_drag.rulerClick) {
            m_drag.snaps = scrubSnapCandidates();
            scrubTo(m_drag.pressPos);
            m_overlay.snapFrame.reset();
            repaintAll();
        }
        // A click without drag on an already selected clip selects just that clip.
        if (m_drag.altOneSideOnRelease)
            m_ctx.selection->setClips({m_drag.hit.clipId});
        else if (m_drag.selectOnRelease)
            m_ctx.selection->setClips(clickedWithLinks(m_drag.hit.clipId));
        else if (m_drag.editOnRelease)
            m_controller->setSelectedEdit(
                {m_drag.editOnRelease->first, m_drag.editOnRelease->second});
        m_drag = Drag {};
        return;
    }
    finishDrag();
    updateHover(event->position());
}

void TimelineWidget::mouseDoubleClickEvent(QMouseEvent* event)
{
    if (m_options.readOnly) {
        mousePressEvent(event);
        return;
    }
    // A double-click on a track name in a header renames the track in place (spec 12.15).
    if (event->button() == Qt::LeftButton && m_drag.mode == DragMode::None
        && beginTrackRename(event->position()))
        return;
    // A double-click on a fade curve dot resets the curve to linear (spec 59.4).
    if (event->button() == Qt::LeftButton && m_drag.mode == DragMode::None
        && resetFadeCurveAt(event->position()))
        return;
    // A double-click on a ruler marker opens the marker editor (spec 18.5); anywhere else it
    // behaves like a press.
    if (event->button() == Qt::LeftButton && m_drag.mode == DragMode::None
        && editMarkerNear(event->position()))
        return;
    // A double-click on a clip marker's diamond opens its editor (spec 18.15).
    if (event->button() == Qt::LeftButton && m_drag.mode == DragMode::None) {
        if (const auto cm = clipMarkerNear(event->position())) {
            m_controller->editClipMarker(cm->first, cm->second);
            return;
        }
    }
    // Elastic Wave (spec 386): a double-click on the sound adds a warp point there.
    if (event->button() == Qt::LeftButton && m_drag.mode == DragMode::None
        && m_controller->tool() != TimelineTool::Blade && addWarpAt(event->position()))
        return;
    // A double-click on a transition opens it in the Inspector (spec 13.10).
    if (event->button() == Qt::LeftButton && m_drag.mode == DragMode::None
        && m_controller->tool() != TimelineTool::Blade) {
        if (const auto t = transitionAt(event->position())) {
            m_controller->selectTransition(*t);
            emit inspectRequested(t->clipId, InspectTarget::Transition);
            return;
        }
        // A double-click on the body of a compound clip / nested timeline opens it in a tab,
        // with its playhead at the moment under the pointer (spec 26.14).
        if (openNestedAt(event->position()))
            return;
        // On a media clip it opens the clip's source in the source viewer (spec 24.17); the
        // first click of the double-click already selected the clip.
        const TimelineHit hit
            = m_layout.hitTest(m_ctx.project->timeline()->data(), event->position());
        if (m_options.doubleClickOpensSource && hit.area == TimelineHit::Area::Clip
            && hit.part == ClipPart::Body
            && m_controller->openClipInSourceViewer(
                hit.clipId, m_layout.frameAtX(event->position().x())))
            return;
    }
    mousePressEvent(event);
}

bool TimelineWidget::openNestedAt(QPointF pos)
{
    Project* project = m_ctx.project;
    const TimelineData& data = project->timeline()->data();
    const TimelineHit hit = m_layout.hitTest(data, pos);
    if (hit.area != TimelineHit::Area::Clip || hit.part != ClipPart::Body || hit.clipId == 0)
        return false;
    const ClipData* clip = ops::clipById(data, hit.clipId);
    if (!clip || clip->kind != ClipKind::Nested)
        return false;
    if (!project->hasTimeline(clip->nestedUid))
        return false; // offline: the menu command reports it
    m_ctx.selection->setClips({hit.clipId});
    return m_controller->openNestedClip(hit.clipId, m_layout.frameAtX(pos.x()));
}

void TimelineWidget::keyPressEvent(QKeyEvent* event)
{
    if (event->key() == Qt::Key_Escape && m_drag.mode != DragMode::None) {
        cancelDrag();
        event->accept();
        return;
    }
    if (event->key() == Qt::Key_Shift && redoDragForShift(event->modifiers()))
        return;
    QAbstractScrollArea::keyPressEvent(event);
}

void TimelineWidget::keyReleaseEvent(QKeyEvent* event)
{
    if (event->key() == Qt::Key_Shift && redoDragForShift(event->modifiers()))
        return;
    QAbstractScrollArea::keyReleaseEvent(event);
}

bool TimelineWidget::redoDragForShift(Qt::KeyboardModifiers mods)
{
    // Shift inverts snapping while held: pressing or releasing it during a drag snaps (or
    // unsnaps) at once, without waiting for the mouse to move.
    if (m_drag.mode == DragMode::None || m_drag.mode == DragMode::Pending)
        return false;
    QMouseEvent move(QEvent::MouseMove, m_drag.lastPos, mapToGlobal(m_drag.lastPos.toPoint()),
        Qt::NoButton, Qt::LeftButton, mods);
    mouseMoveEvent(&move);
    return true;
}

void TimelineWidget::leaveEvent(QEvent* event)
{
    if (m_hoverClip) {
        m_hoverClip = 0;
        repaintAll();
    }
    if (m_overlay.bladeFrame) {
        m_overlay.bladeFrame.reset();
        repaintAll();
    }
    QAbstractScrollArea::leaveEvent(event);
}

// ---- Drag lifecycle ----

void TimelineWidget::startDrag(DragMode mode)
{
    const TimelineData& data = m_ctx.project->timeline()->data();
    const TimelineHit& hit = m_drag.hit;
    m_drag.mode = mode;
    m_drag.selectOnRelease = false;
    const int64_t playhead = m_ctx.project->timeline()->playhead();

    switch (mode) {
    case DragMode::Scrub:
        m_drag.snaps = scrubSnapCandidates();
        scrubTo(m_drag.pressPos);
        return;
    case DragMode::RubberBand:
    case DragMode::Pan:
    case DragMode::None:
    case DragMode::Pending:
        return;
    case DragMode::ResizeDivider:
        m_drag.originHeight = m_layout.dividerShift();
        viewport()->setCursor(Qt::SizeVerCursor);
        return;
    case DragMode::ResizeTrack:
        m_drag.originHeight = TimelineLayout::trackHeight(*data.track(hit.track));
        openEdit(tr("Resize Track"));
        return;
    case DragMode::TransitionEdge:
        openEdit(tr("Change Transition Length"));
        return;
    case DragMode::RetimePoint:
        openEdit(m_drag.retime.kind == retimebar::Hit::Kind::PointTop ? tr("Move Speed Point")
                                                                      : tr("Change Speed"));
        return;
    case DragMode::RemixEnd:
        openEdit(tr("Change Remix Length"));
        return;
    case DragMode::WarpPoint:
        m_drag.snaps = ops::snapCandidates(data, playhead);
        openEdit(tr("Move Warp Point"));
        return;
    case DragMode::Fade:
        openEdit(m_drag.fadeHead ? tr("Fade In") : tr("Fade Out"));
        return;
    case DragMode::FadeCurve:
        openEdit(m_drag.fadeHead ? tr("Fade In Curve") : tr("Fade Out Curve"));
        return;
    case DragMode::LevelLine:
        openEdit(tr("Change Volume"));
        return;
    case DragMode::LevelKey:
        openEdit(tr("Move Keyframe"));
        return;
    case DragMode::MarkerDuration:
        m_drag.snaps = ops::snapCandidates(data, playhead);
        viewport()->setCursor(Qt::SizeHorCursor);
        openEdit(tr("Change Marker Duration"));
        return;
    case DragMode::MarkerMove: {
        m_drag.markers = m_ctx.selection->markers();
        // The moving markers are not snap targets.
        TimelineData others = data;
        others.markers.removeIf(
            [&](const Marker& m) { return m_ctx.selection->isMarkerSelected(m.frame); });
        m_drag.snaps = ops::snapCandidates(others, playhead);
        viewport()->setCursor(Qt::SizeHorCursor);
        openEdit(m_drag.markers.size() > 1 ? tr("Move Markers") : tr("Move Marker"));
        return;
    }
    case DragMode::TransitionCopy:
        viewport()->setCursor(Qt::DragCopyCursor);
        openEdit(tr("Copy Transition"));
        return;
    case DragMode::Shuffle:
        m_drag.primary = hit.clipId;
        m_drag.clips = m_controller->withLinks({hit.clipId});
        openEdit(tr("Swap Edit"));
        break;
    case DragMode::Move: {
        // Alt-drag duplicates the selection the press made: the clicked clip with its linked
        // partners, or the group it belongs to (spec 7.3).
        m_drag.clips = (m_drag.modifiers & Qt::AltModifier) ? m_ctx.selection->clips()
                                                            : m_controller->effectiveSelection();
        if (!m_drag.clips.contains(hit.clipId))
            m_drag.clips.prepend(hit.clipId);
        m_drag.primary = hit.clipId;
        m_drag.duplicate = m_drag.modifiers & Qt::AltModifier;
        openEdit(m_drag.duplicate ? tr("Duplicate Clips") : tr("Move Clips"));
        if (m_drag.duplicate)
            m_drag.board = ops::copyClips(m_drag.origin, m_drag.clips);
        m_drag.minStart = std::numeric_limits<int64_t>::max();
        for (quint64 id : m_drag.clips) {
            if (const ClipData* c = ops::clipById(m_drag.origin, id))
                m_drag.minStart = std::min(m_drag.minStart, c->start);
        }
        break;
    }
    case DragMode::TrimHead:
    case DragMode::TrimTail: {
        m_drag.primary = hit.clipId;
        m_drag.clips = {hit.clipId};
        const ClipData* clip = ops::clipById(data, hit.clipId);
        // Linked clips whose same edge sits on the same frame trim along.
        if (m_controller->linkedSelection() && clip) {
            const int64_t edge = mode == DragMode::TrimHead ? clip->start : clip->end();
            for (quint64 id : ops::linkedClips(data, hit.clipId)) {
                const ClipData* other = ops::clipById(data, id);
                if (id != hit.clipId && other
                    && (mode == DragMode::TrimHead ? other->start : other->end()) == edge)
                    m_drag.clips.append(id);
            }
        }
        openEdit(m_drag.ripple ? tr("Ripple Trim") : tr("Trim Clip"));
        break;
    }
    case DragMode::Roll: {
        m_drag.primary = hit.cutLeft;
        m_drag.rolls = {{hit.cutLeft, hit.cutRight}};
        const ClipData* left = ops::clipById(data, hit.cutLeft);
        // Linked pairs cut at the same frame on other tracks roll along.
        if (m_controller->linkedSelection() && left) {
            const int64_t cut = left->end();
            const QVector<quint64> lefts = ops::linkedClips(data, hit.cutLeft);
            const QVector<quint64> rights = ops::linkedClips(data, hit.cutRight);
            for (quint64 l : lefts) {
                if (l == hit.cutLeft)
                    continue;
                const auto loc = ops::findClip(data, l);
                const auto& clips = data.track(loc->track)->clips;
                const size_t next = size_t(loc->clipIndex) + 1;
                if (next < clips.size() && clips[next].start == cut
                    && clips[size_t(loc->clipIndex)].end() == cut
                    && rights.contains(clips[next].id))
                    m_drag.rolls.append({l, clips[next].id});
            }
        }
        openEdit(tr("Roll Edit"));
        break;
    }
    case DragMode::TrimMulti: {
        const EditPointSelection lead {m_drag.multiLead.first, m_drag.multiLead.second};
        m_drag.multi = m_controller->trimPlan(data, lead);
        m_drag.multiApplied = 0;
        m_drag.primary = lead.tailClip ? lead.tailClip : lead.headClip;
        m_drag.clips.clear();
        for (const auto& g : std::as_const(m_drag.multi.trims)) {
            for (const auto& e : g.edges)
                m_drag.clips.append(e.clipId);
        }
        for (const auto& g : std::as_const(m_drag.multi.rolls)) {
            for (const auto& [l, r] : g.pairs) {
                m_drag.rolls.append({l, r});
            }
        }
        openEdit(m_drag.multi.rolls.isEmpty()
                ? (m_drag.ripple ? tr("Ripple Trim Edits") : tr("Trim Edits"))
                : tr("Roll Edits"));
        break;
    }
    case DragMode::Slip:
    case DragMode::Slide:
        m_drag.primary = hit.clipId;
        m_drag.clips = m_controller->withLinks({hit.clipId});
        openEdit(mode == DragMode::Slip ? tr("Slip Clip") : tr("Slide Clip"));
        break;
    }

    if (const auto loc = ops::findClip(m_drag.origin, m_drag.primary)) {
        const ClipData& c = m_drag.origin.track(loc->track)->clips[size_t(loc->clipIndex)];
        m_drag.primaryTrack = loc->track;
        m_drag.primaryStart = c.start;
        m_drag.primaryEnd = c.end();
    }
    // Snap to everything except the clips that move with the gesture.
    QVector<quint64> exclude = m_drag.clips;
    for (const auto& [l, r] : m_drag.rolls) {
        exclude.append(l);
        exclude.append(r);
    }
    m_drag.snaps = ops::snapCandidates(data, playhead, exclude);
}

void TimelineWidget::updateDrag(QPointF pos)
{
    const QRect bandBefore = m_overlay.rubberBand;
    m_drag.lastPos = pos;
    switch (m_drag.mode) {
    case DragMode::Scrub:
        scrubTo(pos);
        break;
    case DragMode::RubberBand:
        updateRubberBand(pos);
        break;
    case DragMode::Move:
        updateMove(pos);
        break;
    case DragMode::TrimHead:
    case DragMode::TrimTail:
        updateTrim(pos);
        break;
    case DragMode::Roll:
        updateRoll(pos);
        break;
    case DragMode::TrimMulti:
        updateTrimMulti(pos);
        break;
    case DragMode::Slip:
    case DragMode::Slide:
        updateSlipSlide(pos);
        break;
    case DragMode::ResizeTrack: {
        // The stored height is unscaled; the drag distance is in scaled view pixels.
        // Video tracks grow upwards from the divider: their free edge is the top one, so
        // dragging it up makes the track taller.
        const double dy = pos.y() - m_drag.pressPos.y();
        const bool video = m_drag.hit.track.type == TrackType::Video;
        const int h = std::clamp(m_drag.originHeight
                + int(std::lround((video ? -dy : dy) / m_layout.heightScale())),
            kMinTrackHeight, kMaxTrackHeight);
        const int dividerBefore = m_layout.dividerY();
        if (TrackData* t = m_ctx.project->timeline()->mutableData().track(m_drag.hit.track))
            t->height = h;
        m_ctx.project->timeline()->notifyChanged();
        // Rows that overflow the view: keep the divider where it was, so the tracks below the
        // dragged edge do not run away from the pointer.
        if (video && m_layout.maxScrollY() > 0)
            verticalScrollBar()->setValue(
                verticalScrollBar()->value() + m_layout.dividerY() - dividerBefore);
        break;
    }
    case DragMode::ResizeDivider:
        m_layout.dragDivider(int(pos.y() - m_drag.pressPos.y()), m_drag.originHeight, m_drag.scrollYAtPress);
        updateScrollBars();
        break;
    case DragMode::TransitionEdge:
        updateTransitionEdge(pos);
        break;
    case DragMode::RetimePoint:
        updateRetimeDrag(pos);
        break;
    case DragMode::WarpPoint:
        updateWarpDrag(pos);
        break;
    case DragMode::RemixEnd:
        updateRemixDrag(pos);
        break;
    case DragMode::Shuffle:
        updateShuffle(pos);
        break;
    case DragMode::Fade:
    case DragMode::FadeCurve:
    case DragMode::LevelLine:
    case DragMode::LevelKey:
        updateLevelDrag(pos);
        break;
    case DragMode::MarkerDuration:
        updateMarkerDuration(pos);
        break;
    case DragMode::MarkerMove:
        updateMarkerMove(pos);
        break;
    case DragMode::TransitionCopy:
        updateTransitionCopy(pos);
        break;
    case DragMode::Pan:
        horizontalScrollBar()->setValue(m_drag.scrollXAtPress - int(pos.x() - m_drag.pressPos.x()));
        verticalScrollBar()->setValue(m_drag.scrollYAtPress - int(pos.y() - m_drag.pressPos.y()));
        break;
    case DragMode::None:
    case DragMode::Pending:
        break;
    }
    refreshDragInfo();
    // Box selection: the band itself; the clips it gains or loses repaint themselves.
    if (m_drag.mode == DragMode::RubberBand && !bandBefore.isEmpty())
        viewport()->update(QRegion(bandBefore.adjusted(-1, -1, 1, 1))
            + m_overlay.rubberBand.adjusted(-1, -1, 1, 1));
    else
        repaintAll();
}

void TimelineWidget::finishDrag()
{
    m_autoScroll.stop();
    if (m_drag.mode == DragMode::FadeCurve)
        QToolTip::hideText();
    const DragMode mode = m_drag.mode;
    const bool edited = m_drag.editOpen;
    if (m_drag.editOpen && mode == DragMode::TransitionCopy && m_drag.copyTarget) {
        // The copy was placed at full length while dragging; with too little media beyond the
        // cut the user is asked now (Trim Clips / Cancel, #45).
        TimelineData& data = m_ctx.project->timeline()->mutableData();
        const ClipData* placed = ops::clipById(data, m_drag.copyTarget->clipId);
        if (placed && placed->transitionIn
            && ops::transitionNeedsTrim(
                m_drag.origin, m_drag.copyTarget->clipId, true, *placed->transitionIn)) {
            const HandleChoice choice = transitiontrim::choose(true);
            if (choice == HandleChoice::Cancel) {
                m_drag.editOpen = false;
                m_drag.copyTarget.reset();
                m_ctx.project->cancelEdit();
            } else if (choice == HandleChoice::TrimClips) {
                ops::trimForTransition(
                    data, m_drag.copyTarget->clipId, true, m_controller->linkedSelection());
            }
        }
    }
    if (m_drag.editOpen) {
        m_drag.editOpen = false;
        m_ctx.project->endEdit();
    }
    // Animations: the trimmed / rolled edges flash once on release (the drag itself was 1:1).
    if (edited && uianim::enabled()
        && (mode == DragMode::TrimHead || mode == DragMode::TrimTail || mode == DragMode::Roll)) {
        const TimelineData& data = m_ctx.project->timeline()->data();
        auto flash = [&](quint64 id, bool head) {
            if (const auto loc = editops::findClip(data, id)) {
                const ClipData& c = data.track(loc->track)->clips[size_t(loc->clipIndex)];
                m_anim.flashEdge(loc->track, head ? c.start : c.end());
            }
        };
        if (mode == DragMode::Roll) {
            for (const auto& [left, right] : m_drag.rolls)
                flash(left, false);
        } else {
            for (const quint64 id : m_drag.clips)
                flash(id, mode == DragMode::TrimHead);
        }
    }
    if (mode == DragMode::Move && m_drag.duplicate && !m_drag.resultIds.isEmpty())
        m_ctx.selection->setClips(m_drag.resultIds);
    if (mode == DragMode::TransitionCopy && m_drag.copyTarget)
        m_controller->selectTransition(*m_drag.copyTarget);
    if (mode == DragMode::ResizeDivider) {
        saveViewState(); // the divider position belongs to the timeline view
        viewport()->unsetCursor();
    }
    if (mode == DragMode::Pan || mode == DragMode::MarkerDuration || mode == DragMode::MarkerMove
        || mode == DragMode::TransitionCopy)
        viewport()->unsetCursor();
    m_drag = Drag {};
    clearDragInfo();
    m_overlay.snapFrame.reset();
    m_overlay.rubberBand = QRect();
    if (mode == DragMode::Scrub && m_options.centredPlayhead)
        centreOnPlayhead(); // the view stayed put under the mouse while scrubbing
    syncAnimations();
    repaintAll();
}

void TimelineWidget::cancelDrag()
{
    m_autoScroll.stop();
    if (m_drag.mode == DragMode::FadeCurve)
        QToolTip::hideText();
    if (m_drag.editOpen) {
        m_drag.editOpen = false;
        m_ctx.project->cancelEdit();
    }
    if (m_drag.mode == DragMode::RubberBand)
        m_ctx.selection->setClipsAndMarkers(m_drag.baseSelection, m_drag.baseMarkers);
    else if (m_drag.mode == DragMode::MarkerMove)
        m_ctx.selection->setMarkers(m_drag.markers);
    m_drag = Drag {};
    clearDragInfo();
    m_overlay.snapFrame.reset();
    m_overlay.rubberBand = QRect();
    syncAnimations();
    viewport()->unsetCursor();
    repaintAll();
}

void TimelineWidget::autoScrollTick()
{
    if (m_drag.mode == DragMode::None || m_drag.mode == DragMode::Pending) {
        m_autoScroll.stop();
        return;
    }
    const double x = m_drag.lastPos.x();
    int step = 0;
    if (x > viewport()->width() - kAutoScrollZonePx)
        step = int(kAutoScrollMaxPx
                   * std::min(
                       1.0, (x - (viewport()->width() - kAutoScrollZonePx)) / kAutoScrollZonePx))
            + 1;
    else if (x < m_layout.headerWidth() + kAutoScrollZonePx)
        step = -(int(kAutoScrollMaxPx
                     * std::min(1.0, (m_layout.headerWidth() + kAutoScrollZonePx - x) / kAutoScrollZonePx))
            + 1);
    if (step == 0) {
        m_autoScroll.stop();
        return;
    }
    QScrollBar* h = horizontalScrollBar();
    if (step > 0 && h->value() + step > h->maximum())
        h->setMaximum(h->value() + step); // dragging past the end extends the timeline
    h->setValue(h->value() + step); // scrollContentsBy() re-runs updateDrag()
}

// ---- Individual gestures ----

void TimelineWidget::pressRuler(QPointF pos)
{
    // A press on the playhead's head grabs it where it is: dragging moves it by the pointer's
    // motion, and a press on the half of the head left of the frame's start does not step it
    // back a frame (Bog's "the playhead teleports to the mouse", spec 48.1).
    const double frameX = m_layout.frameToX(double(m_ctx.project->timeline()->playhead()));
    const double headX = std::round(frameX) + 0.5; // as TimelinePainter::paintPlayhead()
    if (std::abs(pos.x() - headX) <= kPlayheadHeadHalfWidthPx) {
        m_drag.scrubGrabbed = true;
        m_drag.scrubGrabPx = pos.x() - frameX;
        m_drag.mode = DragMode::Scrub;
        m_drag.snaps = scrubSnapCandidates();
        return;
    }
    if (EditBehaviour::fromSettings().rulerPressJumpsPlayhead) {
        startDrag(DragMode::Scrub); // Resolve: the playhead jumps to the press and follows
        return;
    }
    // Preference: a plain click jumps on release; a drag away from the head does nothing.
    m_drag.rulerClick = true;
    m_drag.pending = DragMode::None;
    m_drag.mode = DragMode::Pending;
}

void TimelineWidget::scrubTo(QPointF pos)
{
    // A grabbed head keeps its distance to the pointer and moves to the nearest frame line.
    int64_t frame = m_drag.scrubGrabbed
        ? std::max<int64_t>(0,
              m_layout.nearestFrameAtX(
                  std::max<double>(pos.x() - m_drag.scrubGrabPx, m_layout.headerWidth())))
        : m_layout.frameAtX(std::max<double>(pos.x(), m_layout.headerWidth()));
    m_overlay.snapFrame.reset();
    if (const auto s = snapFrame(frame)) {
        frame = *s;
        m_overlay.snapFrame = *s;
    }
    m_ctx.project->timeline()->setPlayhead(frame);
}

void TimelineWidget::updateTransitionCopy(QPointF pos)
{
    // The copy goes to the clip edge under the pointer (the nearer end of the clip) on a track
    // of the source's type; at a cut that is the cut, stored on the right-hand clip.
    restoreOrigin();
    m_drag.copyTarget.reset();
    const TimelineData& origin = m_drag.origin;
    const ClipData* source = ops::clipById(origin, m_drag.copySource.clipId);
    const auto sourceLoc = ops::findClip(origin, m_drag.copySource.clipId);
    const TimelineHit hit = m_layout.hitTest(origin, pos);
    std::optional<TransitionData> slot;
    if (source)
        slot = m_drag.copySource.head ? source->transitionIn : source->transitionOut;
    if (slot && hit.area == TimelineHit::Area::Clip && hit.track.type == sourceLoc->track.type) {
        const ClipData* target = ops::clipById(origin, hit.clipId);
        bool head = hit.frame < (target->start + target->end()) / 2.0;
        quint64 id = target->id;
        if (!head) {
            if (const quint64 next = ops::cutNeighbour(origin, id, false)) {
                id = next;
                head = true;
            }
        }
        TimelineData& data = m_ctx.project->timeline()->mutableData();
        if (ops::placeTransitionOverlap(data, id, head, *slot, ops::kOverlapLinked))
            m_drag.copyTarget = TransitionRef {id, head};
    }
    m_ctx.project->timeline()->notifyChanged();
}

void TimelineWidget::updateMove(QPointF pos)
{
    const TimelineData& origin = m_drag.origin;
    int64_t dx = std::llround(m_layout.xToFrame(pos.x()) - m_layout.xToFrame(m_drag.pressPos.x()));
    // Snap whichever edge of the grabbed clip is closer to a candidate.
    m_overlay.snapFrame.reset();
    if (m_controller->snappingNow(m_drag.live)) {
        const auto s1 = snapFrame(m_drag.primaryStart + dx);
        const auto s2 = snapFrame(m_drag.primaryEnd + dx);
        const int64_t d1 = s1 ? std::abs(*s1 - (m_drag.primaryStart + dx)) : INT64_MAX;
        const int64_t d2 = s2 ? std::abs(*s2 - (m_drag.primaryEnd + dx)) : INT64_MAX;
        if (s1 && d1 <= d2) {
            dx = *s1 - m_drag.primaryStart;
            m_overlay.snapFrame = *s1;
        } else if (s2) {
            dx = *s2 - m_drag.primaryEnd;
            m_overlay.snapFrame = *s2;
        }
    }
    dx = std::max(dx, -m_drag.minStart);

    // Vertical: only over a row of the grabbed clip's type; elsewhere keep the last value.
    // Past the outermost track of that type (above the top video track, below the bottom
    // audio track) a new track is created for the clips, like Resolve (spec 21.8).
    const TrackType type = m_drag.primaryTrack.type;
    const int row = m_layout.rowAtY(pos.y());
    if (row >= 0 && m_layout.rows()[size_t(row)].ref.type == type)
        m_drag.lastDy = m_layout.rows()[size_t(row)].ref.index - m_drag.primaryTrack.index;
    else if (beyondOutermostTrack(type, pos.y()))
        m_drag.lastDy = INT_MAX / 2; // capped to one new track below
    int dy = m_drag.lastDy;

    // Highest track index of the dragged clips per type, in the origin.
    int maxSame = -1;
    int maxOther = -1;
    for (quint64 id : m_drag.clips)
        if (const auto loc = ops::findClip(origin, id))
            (loc->track.type == type ? maxSame : maxOther)
                = std::max(loc->track.type == type ? maxSame : maxOther, loc->track.index);
    const auto trackCount = [&](TrackType t) {
        return int(t == TrackType::Video ? origin.videoTracks.size()
                : t == TrackType::Audio  ? origin.audioTracks.size()
                                         : origin.subtitleTracks.size());
    };
    const TrackType otherType = type == TrackType::Video ? TrackType::Audio : TrackType::Video;
    if (type != TrackType::Subtitle && maxSame >= 0)
        dy = std::min(dy, trackCount(type) - maxSame); // at most one new track at a time

    restoreOrigin();
    TimelineData& data = m_ctx.project->timeline()->mutableData();
    if (type != TrackType::Subtitle && maxSame >= 0 && maxSame + dy >= trackCount(type)) {
        for (int n = trackCount(type); n <= maxSame + dy; ++n)
            ops::addTrack(data, type);
        // Linked clips of the other type get a new track too when they need one, so the new
        // V3 pairs with A3 as for drops into the new-track area.
        if (maxOther >= 0)
            for (int n = trackCount(otherType); n <= maxOther + dy; ++n)
                ops::addTrack(data, otherType);
    }
    if (m_drag.duplicate) {
        // Linked halves move by the same track offset (V1->V2 takes A1->A2), like Resolve.
        // A type the copy has no clips of (a video clip without audio) has no base to move:
        // it must not veto the drop, e.g. a base of 0 + dy < 0 when moving down.
        bool hasType[2] = {false, false};
        for (const auto& entry : m_drag.board.clips)
            if (entry.type != TrackType::Subtitle)
                hasType[entry.type == TrackType::Video ? 0 : 1] = true;
        const int vBase = hasType[0] ? m_drag.board.baseVideoTrack + dy : 0;
        const int aBase = hasType[1] ? m_drag.board.baseAudioTrack + dy : 0;
        m_drag.resultIds = vBase >= 0 && aBase >= 0
            ? ops::pasteClips(data, m_drag.board, m_drag.minStart + dx, vBase, aBase)
            : QVector<quint64> {};
    } else {
        // Like Resolve, linked clips of the other type move by the same track offset: dragging
        // a video clip from V1 to V2 takes its audio from A1 to A2 (away from the V/A divider).
        // Each type is clamped to its own existing tracks by moveClips.
        QVector<quint64> same;
        QVector<quint64> other;
        for (quint64 id : m_drag.clips) {
            const auto loc = ops::findClip(origin, id);
            if (loc)
                (loc->track.type == m_drag.primaryTrack.type ? same : other).append(id);
        }
        const bool movedSame = ops::moveClips(data, same, dx, dy);
        // If the other type can't follow vertically (no such track, or it is locked), it keeps
        // its tracks and only follows in time; a false result means "unchanged".
        const bool movedOther = other.isEmpty() || ops::moveClips(data, other, dx, dy)
            || ops::moveClips(data, other, dx, 0) || dx == 0;
        if (!movedOther && movedSame)
            restoreOrigin(); // one half was blocked (locked track): keep V/A in sync
    }
    m_ctx.project->timeline()->notifyChanged();
}

bool TimelineWidget::beyondOutermostTrack(TrackType type, double y) const
{
    if (type == TrackType::Subtitle)
        return false;
    // The outermost row of the type: the top video track (highest index, drawn highest) or
    // the bottom audio track (highest index, drawn lowest).
    const auto& rows = m_layout.rows();
    int outer = -1;
    for (size_t i = 0; i < rows.size(); ++i)
        if (rows[i].ref.type == type
            && (outer < 0 || rows[i].ref.index > rows[size_t(outer)].ref.index))
            outer = int(i);
    if (outer < 0)
        return false;
    const QRect r = m_layout.rowRect(outer);
    return type == TrackType::Video ? y < r.top() : y > r.bottom();
}

void TimelineWidget::updateTrim(QPointF pos)
{
    const bool head = m_drag.mode == DragMode::TrimHead;
    const int64_t edge0 = head ? m_drag.primaryStart : m_drag.primaryEnd;
    if (!m_drag.trimGrab)
        m_drag.trimGrab = m_layout.xToFrame(m_drag.pressPos.x()) - double(edge0);
    int64_t target = int64_t(std::llround(m_layout.xToFrame(pos.x()) - *m_drag.trimGrab));
    m_overlay.snapFrame.reset();
    if (const auto s = snapFrame(target)) {
        target = *s;
        m_overlay.snapFrame = *s;
    }
    int64_t delta = target - edge0;
    // Apply to every clip; if one of them is limited more than the primary, redo all with the
    // smaller delta so linked edges stay together.
    for (int attempt = 0; attempt < 3; ++attempt) {
        restoreOrigin();
        TimelineData& data = m_ctx.project->timeline()->mutableData();
        const auto trim = [&](quint64 id, int64_t d) {
            return head ? ops::trimHead(data, id, d, m_drag.ripple)
                        : ops::trimTail(data, id, d, m_drag.ripple);
        };
        // Ripple: the other sync-locked tracks follow (spec 8.18, 97).
        const int64_t applied = trim(m_drag.primary, delta);
        const int64_t point = !head ? m_drag.primaryEnd
            : applied > 0       ? m_drag.primaryStart + applied
                                : m_drag.primaryStart;
        bool consistent = true;
        for (int i = 1; i < m_drag.clips.size(); ++i) {
            const int64_t b = trim(m_drag.clips[i], applied);
            if (b != applied) {
                delta = b;
                consistent = false;
                break;
            }
        }
        if (applied != delta && consistent)
            m_overlay.snapFrame.reset(); // clamped: the indicator would lie
        if (consistent) {
            if (m_drag.ripple)
                ops::rippleSyncApply(data, m_drag.clips, point, head ? -applied : applied);
            break;
        }
    }
    m_ctx.project->timeline()->notifyChanged();
}

void TimelineWidget::updateTrimMulti(QPointF pos)
{
    // The pressed edit point follows the pointer; the others move with it (the same frames, or
    // the opposite way for the other kind of edge, spec 104.2) and the whole set stops at the
    // first limit. Ripple: a total handed out one frame at a time, left to right, unless Ctrl
    // is held, then every edit trims by the same amount (spec 104.4).
    const bool head = m_drag.multiLead.first == 0;
    const bool roll = m_drag.multiLead.first && m_drag.multiLead.second;
    const int64_t edge0 = head ? m_drag.primaryStart : m_drag.primaryEnd;
    if (!m_drag.trimGrab)
        m_drag.trimGrab = m_layout.xToFrame(m_drag.pressPos.x()) - double(edge0);
    int64_t target = roll ? m_layout.nearestFrameAtX(pos.x())
                          : int64_t(std::llround(m_layout.xToFrame(pos.x()) - *m_drag.trimGrab));
    m_overlay.snapFrame.reset();
    if (const auto s = snapFrame(target)) {
        target = *s;
        m_overlay.snapFrame = *s;
    }
    const int64_t delta = target - edge0;
    restoreOrigin();
    TimelineData& data = m_ctx.project->timeline()->mutableData();
    const bool sameAmount = (m_drag.live & Qt::ControlModifier) || !m_drag.ripple;
    m_drag.multiApplied = ops::multiTrimTogether(data, m_drag.multi, delta, m_drag.ripple,
        sameAmount ? ops::TrimShare::SameAmount : ops::TrimShare::RoundRobin);
    if (m_drag.multiApplied != delta)
        m_overlay.snapFrame.reset(); // clamped: the indicator would lie
    m_ctx.project->timeline()->notifyChanged();
}

void TimelineWidget::updateRoll(QPointF pos)
{
    const int64_t cut0 = m_drag.primaryEnd;
    int64_t target = m_layout.nearestFrameAtX(pos.x());
    m_overlay.snapFrame.reset();
    if (const auto s = snapFrame(target)) {
        target = *s;
        m_overlay.snapFrame = *s;
    }
    int64_t delta = target - cut0;
    for (int attempt = 0; attempt < 3; ++attempt) {
        restoreOrigin();
        TimelineData& data = m_ctx.project->timeline()->mutableData();
        const int64_t applied
            = ops::rollEdit(data, m_drag.rolls[0].first, m_drag.rolls[0].second, delta);
        bool consistent = true;
        for (int i = 1; i < m_drag.rolls.size(); ++i) {
            const int64_t b
                = ops::rollEdit(data, m_drag.rolls[i].first, m_drag.rolls[i].second, applied);
            if (b != applied) {
                delta = b;
                consistent = false;
                break;
            }
        }
        if (consistent)
            break;
    }
    m_ctx.project->timeline()->notifyChanged();
}

void TimelineWidget::updateSlipSlide(QPointF pos)
{
    const int64_t d
        = std::llround(m_layout.xToFrame(pos.x()) - m_layout.xToFrame(m_drag.pressPos.x()));
    restoreOrigin();
    TimelineData& data = m_ctx.project->timeline()->mutableData();
    if (m_drag.mode == DragMode::Slip) {
        // Dragging right reveals earlier material (the media moves with the mouse under a
        // fixed window), hence the negative delta.
        const int64_t applied = ops::slipClip(data, m_drag.primary, -d);
        for (int i = 1; i < m_drag.clips.size(); ++i)
            ops::slipClip(data, m_drag.clips[i], applied);
    } else {
        const int64_t applied = ops::slideClip(data, m_drag.primary, d);
        for (int i = 1; i < m_drag.clips.size(); ++i)
            ops::slideClip(data, m_drag.clips[i], applied);
    }
    m_ctx.project->timeline()->notifyChanged();
}

void TimelineWidget::updateRubberBand(QPointF pos)
{
    const QRect band = QRectF(m_drag.pressPos, pos).normalized().toRect();
    m_overlay.rubberBand = band.intersected(QRect(m_layout.headerWidth(), 0,
        viewport()->width() - m_layout.headerWidth(), viewport()->height()));
    const TimelineData& data = m_ctx.project->timeline()->data();
    const double f0 = m_layout.xToFrame(band.left());
    const double f1 = m_layout.xToFrame(band.right());
    QVector<quint64> ids = m_drag.baseSelection;
    for (int row = 0; row < int(m_layout.rows().size()); ++row) {
        const QRect r = m_layout.rowRect(row);
        // Rows scrolled under the ruler are not reached through it.
        if (r.bottom() < std::max(band.top(), rulerHeight()) || r.top() > band.bottom())
            continue;
        const TrackData* track = data.track(m_layout.rows()[size_t(row)].ref);
        if (track->locked)
            continue; // locked clips are not selectable (spec 12.16)
        const auto [first, last] = TimelineLayout::clipRange(*track, f0, f1);
        for (size_t i = first; i < last; ++i) {
            if (!ids.contains(track->clips[i].id))
                ids.append(track->clips[i].id);
        }
    }
    // Reaching into the ruler takes the markers it covers: the flag, or a ranged one's band.
    QVector<Marker> markers = m_drag.baseMarkers;
    if (band.top() < rulerHeight() - 1) {
        for (const Marker& m : data.markers) {
            const double x = m_layout.frameToX(double(m.frame));
            const double end
                = m.duration > 1 ? std::max(x + 5, m_layout.frameToX(double(m.end()))) : x + 5;
            if (end >= band.left() && x - 5 <= band.right() && !markers.contains(m))
                markers.append(m);
        }
    }
    m_ctx.selection->setClipsAndMarkers(m_controller->withLinks(ids), markers);
}

void TimelineWidget::bladeAt(const TimelineHit& hit)
{
    int64_t frame = m_layout.nearestFrameAtX(m_layout.frameToX(hit.frame));
    // With snapping on, the blade snaps to the playhead and other edit points nearby.
    if (m_controller->snappingNow(m_drag.live)) {
        const auto snaps = ops::snapCandidates(
            m_ctx.project->timeline()->data(), m_ctx.project->timeline()->playhead());
        if (const auto s = ops::snapToNearest(snaps, frame, snapToleranceFrames())) {
            // Snapping to the clicked clip's own first or last frame would cut nothing: a click
            // just inside the clip's start or end cuts where it was made instead.
            const ClipData* clicked = ops::clipById(m_ctx.project->timeline()->data(), hit.clipId);
            if (!clicked || (*s > clicked->start && *s < clicked->end()))
                frame = *s;
        }
    }
    const QVector<quint64> ids = m_controller->withLinks({hit.clipId});
    m_ctx.project->beginEdit(tr("Blade"));
    const QVector<quint64> right
        = ops::splitClips(m_ctx.project->timeline()->mutableData(), ids, frame);
    if (right.isEmpty())
        m_ctx.project->cancelEdit();
    else
        m_ctx.project->endEdit();
    m_drag = Drag {};
}

QVector<quint64> TimelineWidget::clickedWithLinks(quint64 clipId) const
{
    QVector<quint64> ids = m_controller->withLinks({clipId});
    ids.removeAll(clipId);
    ids.append(clipId); // the clicked clip is the current one (the Inspector follows it)
    return ids;
}

void TimelineWidget::clickSelect(const TimelineHit& hit, Qt::KeyboardModifiers modifiers)
{
    // Alt-click picks just the clicked clip, not its linked partners (spec 7.3); an Alt-drag
    // duplicates the clip together with its linked partners (owner request on 0.4.0), so the
    // press keeps or selects the linked group and only a release without a drag reduces the
    // selection to the clicked side.
    const QVector<quint64> ids = clickedWithLinks(hit.clipId);
    if ((modifiers & Qt::AltModifier) && !(modifiers & (Qt::ShiftModifier | Qt::ControlModifier))) {
        if (!m_ctx.selection->isSelected(hit.clipId))
            m_ctx.selection->setClips(ids);
        m_drag.altOneSideOnRelease = true;
        return;
    }
    if (modifiers & (Qt::ShiftModifier | Qt::ControlModifier)) {
        if (m_ctx.selection->isSelected(hit.clipId))
            m_ctx.selection->removeClips(ids);
        else
            m_ctx.selection->addClips(ids);
    } else if (m_ctx.selection->isSelected(hit.clipId)) {
        m_drag.selectOnRelease = true; // keep the group for dragging; reduce on plain click
    } else {
        m_ctx.selection->setClips(ids);
    }
}

void TimelineWidget::headerClick(const TimelineHit& hit)
{
    switch (hit.button) {
    case HeaderButton::Target:
        m_controller->toggleTarget(hit.track);
        break;
    case HeaderButton::Lock:
        m_controller->toggleTrackFlag(hit.track, TimelineController::FlagLocked);
        break;
    case HeaderButton::Visible:
        m_controller->toggleTrackFlag(hit.track, TimelineController::FlagEnabled);
        break;
    case HeaderButton::Mute:
        m_controller->toggleTrackFlag(hit.track, TimelineController::FlagMuted);
        break;
    case HeaderButton::Solo:
        m_controller->toggleTrackFlag(hit.track, TimelineController::FlagSolo);
        break;
    case HeaderButton::AutoSelect:
        if (m_drag.modifiers & Qt::AltModifier)
            m_controller->soloAutoSelect(hit.track); // spec 6.6
        else
            m_controller->toggleTrackFlag(hit.track, TimelineController::FlagAutoSelect);
        break;
    case HeaderButton::SyncLock:
        m_controller->toggleTrackFlag(hit.track, TimelineController::FlagSyncLock);
        break;
    case HeaderButton::Arm:
        // Voice-over (spec 75): arm / disarm; a refusal reaches the user through the
        // controller's message() signal.
        if (m_ctx.voiceOver) {
            if (const TrackData* t = m_ctx.project->timeline()->data().track(hit.track);
                t && hit.track.type == TrackType::Audio) {
                // Shift+click arms this track together with the armed ones (spec 377).
                if ((QApplication::keyboardModifiers() & Qt::ShiftModifier)
                    && !m_ctx.voiceOver->isArmed(t->id))
                    m_ctx.voiceOver->armAlso(t->id);
                else
                    m_ctx.voiceOver->toggleArm(t->id);
            }
        }
        break;
    case HeaderButton::Automation:
        // Automation lane below the track (spec 139).
        if (const TrackData* t = m_ctx.project->timeline()->data().track(hit.track);
            t && hit.track.type == TrackType::Audio)
            m_automationLanes->toggle(t->id);
        break;
    case HeaderButton::None:
        break;
    }
    m_drag = Drag {};
}

void TimelineWidget::updateHover(QPointF pos)
{
    const TimelineHit hit = m_layout.hitTest(m_ctx.project->timeline()->data(), pos);
    const TimelineTool tool = m_controller->tool();
    Qt::CursorShape shape = Qt::ArrowCursor;
    if (hit.area == TimelineHit::Area::Header && hit.button == HeaderButton::Arm
        && m_ctx.voiceOver) {
        const TrackData* t = m_ctx.project->timeline()->data().track(hit.track);
        QToolTip::showText(viewport()->mapToGlobal(pos.toPoint()) + QPoint(14, 14),
            voiceOverArmTooltip(m_ctx.voiceOver, t ? t->id : 0), viewport());
    }
    if (hit.area == TimelineHit::Area::Header && hit.button == HeaderButton::Automation)
        QToolTip::showText(viewport()->mapToGlobal(pos.toPoint()) + QPoint(14, 14),
            tr("Automation lane: show the volume, pan, mute, send and effect curves of this "
               "track below it"),
            viewport());
    std::optional<int64_t> blade;
    int bladeRow = -1;
    quint64 retimeClip = 0;
    const retimebar::Hit::Kind retimeKind = retimeHitAt(pos, &retimeClip).kind;
    quint64 warpClip = 0;
    const bool onWarp = warpPointAt(pos, &warpClip).has_value();
    if (hit.area == TimelineHit::Area::HeaderResize || hit.area == TimelineHit::Area::Divider) {
        shape = Qt::SizeVerCursor;
    } else if (retimeKind == retimebar::Hit::Kind::PointTop
        || retimeKind == retimebar::Hit::Kind::PointBottom
        || retimeKind == retimebar::Hit::Kind::EndHandle) {
        shape = Qt::SizeHorCursor; // speed point / retime handle (spec 29.4)
    } else if (onWarp) {
        shape = Qt::SizeHorCursor; // a warp point (spec 386)
    } else if (tool != TimelineTool::Blade && transitionEdgeAt(pos)) {
        shape = Qt::SizeHorCursor; // transition length (spec 13.9)
    } else if (tool != TimelineTool::Blade && transitionAt(pos)) {
        shape = Qt::ArrowCursor; // a click selects the transition, not the cut under it (48.4)
    } else if (const auto level
        = hit.area == TimelineHit::Area::Clip && tool == TimelineTool::Select
            ? levelCursor(pos, hit)
            : std::nullopt) {
        shape = *level; // fade handle / level line / volume key (spec 31)
    } else if (hit.area == TimelineHit::Area::Clip) {
        const bool edge = hit.part == ClipPart::Head || hit.part == ClipPart::Tail;
        if (tool == TimelineTool::Blade) {
            shape = Qt::IBeamCursor;
            blade = m_layout.nearestFrameAtX(pos.x());
            bladeRow = hit.row;
        } else if (edge) {
            shape
                = tool == TimelineTool::Trim && hit.cutLeft ? Qt::SplitHCursor : Qt::SizeHorCursor;
        } else if (tool == TimelineTool::Trim) {
            shape = Qt::SizeAllCursor; // slip / slide
        }
    }
    viewport()->setCursor(shape);
    const quint64 hover = hit.area == TimelineHit::Area::Clip ? hit.clipId : 0;
    if (hover != m_hoverClip) {
        m_hoverClip = hover; // fade handles follow the mouse
        repaintAll();
    }
    if (blade != m_overlay.bladeFrame || bladeRow != m_overlay.bladeRow) {
        m_overlay.bladeFrame = blade;
        m_overlay.bladeRow = bladeRow;
        repaintAll();
    }
}

} // namespace kk
