// SPDX-License-Identifier: GPL-3.0-or-later
// TimelineWidget: construction, painting, zoom, scrolling, playhead follow, context menus.
// The mouse state machine lives in TimelineInput.cpp, drag and drop in TimelineDrop.cpp.
#include "ui/timeline/TimelineWidget.h"

#include "core/EditBehaviour.h"
#include "core/Multicam.h"
#include "core/Project.h"
#include "core/SelectionModel.h"
#include "core/Timeline.h"
#include "core/CompOps.h"
#include "core/EditOps.h"
#include "core/TransitionPresets.h"
#include "export/RenderCacheManager.h"
#include "playback/PlaybackEngine.h"
#include "ui/audio/VoiceOverController.h"
#include "ui/audio/VoiceOverMenu.h"
#include "ui/common/ActionRegistry.h"
#include "ui/common/AppContext.h"
#include "ui/common/MediaManagement.h"
#include "ui/common/MenuLayouts.h"
#include "ui/common/SchemeColors.h"
#include "ui/common/UiAnimation.h"
#include "ui/comp/CompAdapter.h"
#include "ui/dialogs/NormalizeMixDialog.h"
#include "ui/timeline/ClipColorMenu.h"
#include "ui/timeline/AutomationLanes.h"
#include "ui/timeline/KeyframeLanes.h"
#include "ui/timeline/NestedPreview.h"
#include "ui/timeline/TimelineController.h"
#include "ui/timeline/TimelineDialogs.h"

#include <QContextMenuEvent>
#include <QHideEvent>
#include <QPaintEvent>
#include <QInputDialog>
#include <QKeyEvent>
#include <QLineEdit>
#include <QMessageBox>
#include <QMenu>
#include <QPainter>
#include <QScrollBar>
#include <QUndoStack>
#include <QWheelEvent>

#include <cmath>

namespace kk {

using namespace timelinemetrics;

namespace {
constexpr double kZoomStep = 1.5; ///< Ctrl+= / Ctrl+- factor
constexpr double kWheelZoomPerDegree = 1.0013; ///< wheel time zoom: factor per 1/8 degree (about 17 % a notch)
constexpr double kWheelHeightPerDegree = 1.000794; ///< wheel track height: about 10 % a notch
constexpr double kWheelMaxDelta = 360; ///< one event never moves more than 3 notches
constexpr double kExtraScrollFraction = 0.5; ///< scrollable room after the last clip (views)
constexpr double kFollowMargin = 0.1; ///< page-scroll keeps this fraction left of the playhead
constexpr int64_t kEmptyTimelineFrames = 250; ///< zoom-to-fit range of an empty timeline
} // namespace

TimelineWidget::TimelineWidget(AppContext& ctx, TimelineController* controller, QWidget* parent)
    : QAbstractScrollArea(parent)
    , m_ctx(ctx)
    , m_controller(controller)
    , m_anim([this] { repaintAll(); })
{
    if (ctx.project)
        m_timelineLookup = ctx.project->timelineLookup();
    setFrameShape(QFrame::NoFrame);
    setFocusPolicy(Qt::StrongFocus);
    setProperty("kkVimContext",
        "timeline"); // the vim key layer (ui/common/VimInput.h) works here, with these keys
    setAcceptDrops(true);
    viewport()->setAcceptDrops(true);
    viewport()->setMouseTracking(true);
    viewport()->setAttribute(Qt::WA_OpaquePaintEvent);
    m_scene.setView(viewport());
    if (ctx.media) {
        RenderCacheManager* cache = ctx.media->renderCache();
        auto syncCache = [this, cache] {
            m_cacheBar.clear();
            for (const RenderCacheManager::Range& r : cache->ranges())
                m_cacheBar.append(
                    {r.start, r.end, r.state == RenderCacheManager::RangeState::Cached});
            viewport()->update(0, 0, viewport()->width(), timelinemetrics::rulerHeight());
        };
        connect(cache, &RenderCacheManager::rangesChanged, this, syncCache);
        syncCache();
    }
    if (VoiceOverController* vo = ctx.voiceOver) {
        // The arm buttons and the input level of the armed track's header.
        auto repaint
            = [this] { viewport()->update(0, 0, m_layout.headerWidth(), height()); };
        connect(vo, &VoiceOverController::armedChanged, this, repaint);
        connect(vo, &VoiceOverController::levelChanged, this, repaint);
        connect(vo, &VoiceOverController::stateChanged, this, repaint);
    }
    setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOn);
    setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    setMinimumHeight(rulerHeight() + 2 * defaultAudioHeight());

    m_painter.setStyle(palette(), font());
    // Clip, track and state colours come from SchemeColors, which has the new scheme's roles
    // only after kk::theme is done (a PaletteChange can arrive first).
    connect(SchemeColorsNotifier::instance(), &SchemeColorsNotifier::changed, this, [this] {
        m_painter.setStyle(palette(), font());
        repaintAll();
    });
    // Compound clips / nested timelines: previews rendered from the nested timeline.
    m_nestedPreview = new NestedPreview(ctx.project, this);
    connect(m_nestedPreview, &NestedPreview::ready, this, &TimelineWidget::refreshMedia);
    m_painter.setThumbnailProvider(m_nestedPreview->wrap(mediaCacheThumbnails()));
    m_painter.setWaveformProvider(m_nestedPreview->wrap(mediaCacheWaveforms()));
    m_painter.setWaveBandsProvider(mediaCacheWaveBands());
    m_painter.setColorStripProvider(mediaCacheColorStrips());
    connectMediaCache(this, [this] { refreshMedia(); });

    Timeline* timeline = ctx.project->timeline();
    connect(timeline, &Timeline::changed, this, &TimelineWidget::onTimelineChanged);
    // Offline media are drawn red (the set changes on activation, relink, undo).
    connect(ctx.project->mediaPool(), &MediaPool::offlineChanged, viewport(),
        qOverload<>(&QWidget::update));
    connect(timeline, &Timeline::playheadChanged, this, &TimelineWidget::onPlayheadChanged);
    connect(ctx.selection, &SelectionModel::changed, this, &TimelineWidget::onSelectionChanged);
    connect(ctx.project, &Project::projectReset, this, [this] {
        m_anim.clear(); // a loaded project is not an edit
        m_painter.clearCaches();
        m_scene.release();
        onTimelineChanged();
        if (m_options.keepsViewState)
            restoreViewState(m_ctx.project->activeTimelineUid());
        else if (m_options.centredPlayhead)
            centreOnPlayhead();
    });
    // Timeline tabs: each timeline keeps its own zoom and scroll (Project::viewState()); the
    // selection and the keyframe lanes refer to clip ids of the old timeline.
    connect(ctx.project, &Project::activeTimelineAboutToChange, this, [this](quint64 uid) {
        if (m_drag.mode != DragMode::None)
            cancelDrag();
        if (m_options.keepsViewState)
            saveViewState(uid);
        m_ctx.selection->clear();
        m_keyframeLanes->reset();
        m_automationLanes->reset();
        m_controller->clearRetimeControls();
    });
    connect(ctx.project, &Project::activeTimelineChanged, this, [this](quint64 uid) {
        onTimelineChanged();
        if (m_options.keepsViewState)
            restoreViewState(uid);
        else if (m_options.centredPlayhead)
            centreOnPlayhead();
    });
    connect(m_controller, &TimelineController::retimeControlsChanged, viewport(),
        [this] { repaintAll(); });
    connect(m_controller, &TimelineController::retimeCurveRequested, this,
        &TimelineWidget::showRetimeCurve);
    connect(m_controller, &TimelineController::revealPlayheadRequested, this, [this] {
        if (m_options.centredPlayhead)
            centreOnPlayhead();
        else
            ensurePlayheadVisible();
    });
    connect(m_controller, &TimelineController::stateChanged, this, [this] {
        updateHover(viewport()->mapFromGlobal(QCursor::pos()));
        repaintAll();
    });

    // Keyframe / curve editors below clips (additive layer: own widgets, own input).
    m_automationLanes = new AutomationLanes(ctx, m_layout, viewport(), this);
    connect(m_automationLanes, &AutomationLanes::layoutChanged, this,
        &TimelineWidget::onTimelineChanged);
    m_keyframeLanes = new KeyframeLanes(ctx, m_layout, m_controller, viewport(), this);
    connect(
        m_keyframeLanes, &KeyframeLanes::layoutChanged, this, &TimelineWidget::onTimelineChanged);

    m_autoScroll.setInterval(30);
    connect(&m_autoScroll, &QTimer::timeout, this, &TimelineWidget::autoScrollTick);

    // Animations (v2.2): the undo stack index moves when a gesture's edit is pushed (its live
    // changes were not animated) and on undo / redo.
    connect(
        ctx.project->undoStack(), &QUndoStack::indexChanged, this, &TimelineWidget::syncAnimations);
    connect(uianim::Notifier::instance(), &uianim::Notifier::changed, this,
        &TimelineWidget::onAnimationSettingsChanged);

    m_layout.rebuild(timeline->data());
    m_rowsTimelineUid = ctx.project->activeTimelineUid();
    m_lastPlayhead = timeline->playhead();
    onSelectionChanged();
    syncAnimations(); // the first edit animates from the state at construction
}

void TimelineWidget::saveViewState(quint64 uid)
{
    if (!m_options.keepsViewState)
        return;
    if (uid == 0)
        uid = m_ctx.project->activeTimelineUid();
    if (uid == 0 || !m_ctx.project->hasTimeline(uid))
        return;
    TimelineViewState v = m_ctx.project->viewState(uid);
    v.pixelsPerFrame = m_layout.pixelsPerFrame();
    v.scrollX = int(std::lround(m_layout.scrollX()));
    v.scrollY = m_layout.scrollY();
    v.dividerShift = m_layout.dividerShift();
    v.audioHidden = m_layout.audioHidden();
    m_ctx.project->setViewState(uid, v);
}

void TimelineWidget::setAudioTracksHidden(bool hidden)
{
    if (m_layout.audioHidden() == hidden)
        return;
    m_layout.setAudioHidden(hidden);
    m_layout.rebuild(m_ctx.project->timeline()->data());
    updateScrollBars();
    repaintAll();
    saveViewState();
}

void TimelineWidget::restoreViewState(quint64 uid)
{
    m_beforeFit = {}; // another timeline: Shift+Z fits it first
    m_placeOnFirstShow.reset();
    const TimelineViewState v = m_ctx.project->viewState(uid);
    m_layout.setAudioHidden(v.audioHidden);
    m_layout.rebuild(m_ctx.project->timeline()->data());
    m_layout.setDividerShift(v.dividerShift);
    if (v.pixelsPerFrame <= 0.0) {
        // Never shown: fit, now or on the first show with a real width.
        m_fitOnFirstShow = true;
        zoomToFit();
        return;
    }
    m_fitOnFirstShow = false;
    m_layout.setPixelsPerFrame(v.pixelsPerFrame, m_layout.headerWidth());
    m_layout.setScrollX(v.scrollX);
    m_layout.setScrollY(v.scrollY);
    updateScrollBars();
    repaintAll();
}

TimelineWidget::Place TimelineWidget::place() const
{
    if (m_placeOnFirstShow)
        return *m_placeOnFirstShow; // not shown since it was set
    const double ppf = m_layout.pixelsPerFrame();
    return {ppf, ppf > 0.0 ? m_layout.scrollX() / ppf : 0.0, m_layout.heightScale(),
        m_layout.scrollAnchor(), m_layout.dividerShift(), m_layout.audioHidden(), m_fitOnFirstShow};
}

void TimelineWidget::setPlace(const Place& place)
{
    if (place.fitPending || place.pixelsPerFrame <= 0.0)
        return;
    m_fitOnFirstShow = false;
    m_placeOnFirstShow = place;
    applyPlace(place);
    if (isVisible())
        applyWaitingPlace();
}

void TimelineWidget::applyPlace(const Place& place)
{
    m_layout.setViewSize(viewport()->size());
    m_layout.setAudioHidden(place.audioHidden);
    m_layout.setHeightScale(place.heightScale);
    m_layout.rebuild(m_ctx.project->timeline()->data());
    m_layout.setDividerShift(place.dividerShift);
    m_layout.setPixelsPerFrame(place.pixelsPerFrame, m_layout.headerWidth());
    m_layout.setScrollX(place.firstFrame * m_layout.pixelsPerFrame());
    if (place.top)
        m_layout.restoreScrollAnchor(*place.top);
    else
        m_layout.setScrollY(0);
    if (m_options.centredPlayhead)
        centreOnPlayhead();
    updateScrollBars();
    repaintAll();
}

void TimelineWidget::applyWaitingPlace()
{
    if (!m_placeOnFirstShow)
        return;
    applyPlace(*m_placeOnFirstShow);
    // The panels around it may still move: once more when their layout is done.
    QTimer::singleShot(0, this, [this] {
        if (!m_placeOnFirstShow || !isVisible())
            return;
        const Place place = *m_placeOnFirstShow;
        m_placeOnFirstShow.reset();
        applyPlace(place);
    });
}

TimelineWidget::~TimelineWidget()
{
    // Never leave an edit open (e.g. the widget is destroyed mid-drag).
    if (m_drag.editOpen)
        m_ctx.project->cancelEdit();
}

void TimelineWidget::setThumbnailProvider(ThumbnailProvider provider)
{
    m_painter.setThumbnailProvider(m_nestedPreview->wrap(std::move(provider)));
    repaintAll();
}

void TimelineWidget::setWaveformProvider(WaveformProvider provider)
{
    m_painter.setWaveformProvider(m_nestedPreview->wrap(std::move(provider)));
    repaintAll();
}

void TimelineWidget::repaintAll()
{
    // Also when a scroll follows before the next paint: that one must not use the old picture.
    m_scene.invalidate();
    viewport()->update();
}

void TimelineWidget::refreshMedia()
{
    repaintAll();
}

void TimelineWidget::showEvent(QShowEvent* event)
{
    QAbstractScrollArea::showEvent(event);
    applyWaitingPlace();
}

void TimelineWidget::hideEvent(QHideEvent* event)
{
    m_scene.release();
    QAbstractScrollArea::hideEvent(event);
}

// ---- Model notifications ----

void TimelineWidget::onTimelineChanged()
{
    // A frame rate change (Timeline / Project Settings convert the content, spec 25.13) keeps
    // the zoom per second: a frame is now shorter or longer, so pixels per frame scale with it.
    {
        const quint64 shown = m_ctx.project->activeTimelineUid();
        const Rational fps = m_ctx.project->timeline()->data().fps;
        if (shown == m_seenFpsUid && fps.isValid() && m_seenFps.isValid() && fps != m_seenFps) {
            const double scroll = m_layout.scrollX();
            m_layout.setPixelsPerFrame(m_layout.pixelsPerFrame() * double(m_seenFps.num) * fps.den
                    / (double(m_seenFps.den) * fps.num),
                m_layout.headerWidth());
            m_layout.setScrollX(scroll);
            m_anim.clear();
        }
        m_seenFpsUid = shown;
        m_seenFps = fps;
    }
    // Animations: compare the committed state with the previous one while the old layout is
    // still in place (the old rows give the old clip positions). Live changes of an open edit
    // (drags, here or in another view of the same timeline) are drawn 1:1 instead.
    if (uianim::enabled()) {
        const Timeline* timeline = m_ctx.project->timeline();
        if (m_ctx.project->isEditing())
            m_anim.markStale();
        else if (m_anim.stale() || timeline->revision() != m_anim.revision()) {
            m_anim.modelChanged(timeline->plainSnapshot(), m_ctx.project->activeTimelineUid(),
                timeline->revision(), m_layout);
            // Keyboard trims of the selected edit point: its highlight pulses once.
            const auto& edit = m_controller->selectedEdit();
            if ((edit.tailClip && m_anim.isAnimating(edit.tailClip))
                || (edit.headClip && m_anim.isAnimating(edit.headClip)))
                m_anim.pulseEditPoint();
        }
    }
    // The tracks the user looks at stay where they are when tracks above them are added,
    // removed or resized (video tracks stack upwards, so a new top track would push every
    // row down; spec 48.3).
    const quint64 uid = m_ctx.project->activeTimelineUid();
    const std::optional<ScrollAnchor> anchor
        = uid == m_rowsTimelineUid ? m_layout.scrollAnchor() : std::nullopt;
    m_rowsTimelineUid = uid;
    m_layout.setLaneHeights(m_keyframeLanes->laneHeights(m_ctx.project->timeline()->data()));
    m_layout.setAutomationLaneHeights(
        m_automationLanes->laneHeights(m_ctx.project->timeline()->data()));
    m_layout.rebuild(m_ctx.project->timeline()->data());
    if (anchor)
        m_layout.restoreScrollAnchor(*anchor);
    updateScrollBars();
    repaintAll();
}

void TimelineWidget::onSelectionChanged()
{
    const QVector<quint64>& ids = m_ctx.selection->clips();
    const QSet<quint64> selected(ids.cbegin(), ids.cend());
    const QSet<quint64> changed = (selected - m_selected) + (m_selected - selected);
    m_selected = selected;
    m_scene.invalidate();
    // Marker outlines are on the ruler.
    const QVector<Marker>& markers = m_ctx.selection->markers();
    const bool markersChanged = markers != m_seenMarkers;
    m_seenMarkers = markers;
    // A few clips gaining or losing their outline: only they are painted again. Anything else
    // the selection holds (keys, a transition) may have changed too: then all of it.
    const auto transition = m_ctx.selection->transition();
    const QVector<KeyframeRef>& keys = m_ctx.selection->keyframes();
    const bool clipsOnly = (!changed.isEmpty() || markersChanged) && changed.size() <= 32
        && transition == m_seenTransition
        && keys == m_seenKeys
        && viewport()->devicePixelRatioF() == std::floor(viewport()->devicePixelRatioF());
    m_seenTransition = transition;
    m_seenKeys = keys;
    if (!clipsOnly) {
        repaintAll();
        return;
    }
    const TimelineData& data = m_ctx.project->timeline()->data();
    if (markersChanged)
        viewport()->update(0, 0, viewport()->width(), rulerHeight());
    for (const quint64 id : changed) {
        const auto loc = editops::findClip(data, id);
        const int row = loc ? m_layout.rowOf(loc->track) : -1;
        if (row < 0) {
            repaintAll();
            return;
        }
        const ClipData& clip = data.track(loc->track)->clips[size_t(loc->clipIndex)];
        const QRect tracks(m_layout.headerWidth(), rulerHeight(),
            viewport()->width() - m_layout.headerWidth(), viewport()->height() - rulerHeight());
        viewport()->update(
            m_layout.clipRect(row, clip).toAlignedRect().adjusted(-4, -4, 4, 4) & tracks);
    }
}

void TimelineWidget::syncAnimations()
{
    if (!uianim::enabled() || !m_anim.stale() || m_ctx.project->isEditing())
        return;
    const Timeline* timeline = m_ctx.project->timeline();
    m_anim.resync(
        timeline->plainSnapshot(), m_ctx.project->activeTimelineUid(), timeline->revision());
}

void TimelineWidget::onAnimationSettingsChanged()
{
    m_anim.clear();
    syncAnimations();
    repaintAll();
}

void TimelineWidget::onPlayheadChanged(int64_t frame)
{
    // Animations: an isolated jump (edit point navigation, Home / End, a click on the Cut
    // page overview) glides the drawn line; playback, scrubbing and centred views do not.
    if (uianim::enabled()) {
        const bool playing = m_ctx.playback && m_ctx.playback->isPlaying();
        m_anim.playheadMoved(m_lastPlayhead, frame,
            !playing && !m_options.centredPlayhead && m_drag.mode != DragMode::Scrub,
            m_layout.pixelsPerFrame());
    }
    m_lastPlayhead = frame;
    const double scrollBefore = m_layout.scrollX();
    // While the user scrubs, the view must not jump under the mouse.
    if (m_drag.mode != DragMode::Scrub && m_options.centredPlayhead)
        centreOnPlayhead();
    else if (m_drag.mode != DragMode::Scrub && m_followPlayhead)
        ensurePlayheadVisible();
    // At fractional display scales a part painted alone can round differently: paint all.
    const double ratio = viewport()->devicePixelRatioF();
    if (m_layout.scrollX() != scrollBefore || m_drag.mode != DragMode::None
        || ratio != std::floor(ratio)) {
        viewport()->update();
        return;
    }
    // Only the line moved: its old and new strip and the timecode in the corner.
    const int reach = int(kPlayheadHeadHalfWidthPx) + 5;
    const int x = int(std::round(m_layout.frameToX(double(frame))));
    for (const int at : {m_playheadX, x}) {
        viewport()->update(at - reach, 0, 2 * reach, rulerHeight()); // the head
        viewport()->update(at - 2, rulerHeight(), 5, viewport()->height()); // the line
    }
    viewport()->update(0, 0, m_layout.headerWidth(), rulerHeight());
}

void TimelineWidget::setViewOptions(const TimelineViewOptions& options)
{
    m_options = options;
    m_layout.setAudioHeightScale(options.audioHeightScale);
    m_layout.setVideoHeightScale(options.videoHeightScale);
    m_layout.setRowsFromTop(options.rowsFromTop);
    m_layout.setAudioPageHeaders(options.audioPageHeaders);
    m_layout.setHeaderWidth(options.headerWidth);
    m_layout.rebuild(m_ctx.project->timeline()->data());
    setHorizontalScrollBarPolicy(
        options.centredPlayhead ? Qt::ScrollBarAlwaysOff : Qt::ScrollBarAlwaysOn);
    if (options.centredPlayhead) {
        m_fitOnFirstShow = false; // the page chooses the zoom
        centreOnPlayhead();
    }
    updateScrollBars();
    repaintAll();
}

void TimelineWidget::centreOnPlayhead()
{
    const double frame = double(m_ctx.project->timeline()->playhead());
    m_layout.setViewSize(viewport()->size());
    m_layout.setScrollX(
        std::max(0.0, frame * m_layout.pixelsPerFrame() - m_layout.trackAreaWidth() / 2.0));
    updateScrollBars();
    viewport()->update();
}

void TimelineWidget::ensurePlayheadVisible()
{
    const double x = m_layout.frameToX(double(m_ctx.project->timeline()->playhead()));
    const int width = viewport()->width();
    if (x >= m_layout.headerWidth() && x <= width - 2)
        return;
    // Page scroll: the playhead lands near the left edge, so playback keeps running into the
    // view for almost a whole page before the next jump.
    const double frame = double(m_ctx.project->timeline()->playhead());
    scrollToFrame(frame - kFollowMargin * m_layout.trackAreaWidth() / m_layout.pixelsPerFrame());
}

// ---- Painting ----

void TimelineWidget::paintEvent(QPaintEvent* event)
{
    QPainter p(viewport());
    TimelinePaintInput in;
    in.data = &m_ctx.project->timeline()->data();
    in.layout = &m_layout;
    in.selected = &m_selected;
    in.overlay = &m_overlay;
    in.mediaPool = m_ctx.project->mediaPool();
    in.timelines = &m_timelineLookup;
    in.playhead = m_ctx.project->timeline()->playhead();
    in.cornerTimecode = m_options.cornerTimecode;
    in.targetVideo = m_controller->targetVideoTrack();
    in.targetAudio = m_controller->targetAudioTrack();
    in.editTailClip = m_controller->selectedEdit().tailClip;
    in.editHeadClip = m_controller->selectedEdit().headClip;
    for (const EditPointSelection& e : m_controller->selectedEdits().mid(1))
        in.moreEdits.append({e.tailClip, e.headClip});
    if (const auto& gap = m_controller->selectedGap()) {
        in.gapRow = m_layout.rowOf(gap->track);
        in.gapStart = gap->start;
        in.gapEnd = gap->end;
    }
    in.transition = m_ctx.selection->transition().value_or(TransitionRef {0, true});
    in.hasFocus = hasFocus();
    in.cache = &m_cacheBar;
    in.retimeShown = &m_controller->retimeControls();
    in.elasticShown = &m_controller->elasticClips();
    in.remixModes = &m_controller->remixModes();
    if (!m_controller->elasticClips().isEmpty()) {
        if (!m_transientSource)
            m_transientSource = [this](const ClipData& c) { return warpTransients(c); };
        in.transients = &m_transientSource;
    }
    in.hoverClip = m_hoverClip;
    in.automationOpen = &m_automationLanes->openTracks();
    in.selectedKeys = &m_ctx.selection->keyframes();
    if (m_options.headerMeter)
        in.headerMeter = &m_options.headerMeter;
    if (const VoiceOverController* vo = m_ctx.voiceOver) {
        in.voiceOver.present = true;
        in.voiceOver.available = vo->problemForDisplay().isEmpty();
        in.voiceOver.armedTracks = vo->armedTracks();
        in.voiceOver.recording = vo->state() != VoiceOverController::State::Idle;
        in.voiceOver.peak = vo->peak();
        in.voiceOver.clipped = vo->clipped();
    }
    {
        const TimelineController::VimOverlay& vim = m_controller->vimOverlay();
        in.vim = {vim.cursor, vim.cursorTrack, vim.visual, vim.frameFrom, vim.frameTo,
            vim.trackFrom, vim.trackTo};
    }
    if (!m_options.readOnly) {
        for (const Marker& m : m_ctx.selection->markers())
            in.selectedMarkers.append(m.frame);
    }
    in.thumbnails = m_thumbMode;
    in.waveforms = m_showWaveforms;
    in.colorStrip = m_showColorStrip;
    in.pitchColors = m_pitchColors;
    in.sourceTimecode = m_showSourceTimecode;
    if (!m_silence.isEmpty()) {
        in.silence = &m_silence;
        in.silenceAnchors = &m_silenceAnchors;
    }
    if (uianim::enabled()) {
        m_anim.observeSnap(m_overlay.snapFrame);
        m_anim.observeEditPoint(in.editTailClip, in.editHeadClip);
        if (m_anim.tick())
            in.anim = &m_anim;
    }
    // A plain scroll goes through the kept picture; anything that moves with the mouse or in
    // time is drawn directly.
    const double ratio = viewport()->devicePixelRatioF();
    const bool scrolled = m_scrolled && !in.anim && m_drag.mode == DragMode::None
        && m_overlay.rubberBand.isEmpty() && m_overlay.ghosts.empty() && !m_overlay.snapFrame
        && !m_overlay.bladeFrame && !m_overlay.dropClip && m_overlay.dropTransitionRow < 0
        && ratio == std::floor(ratio);
    m_scrolled = false;
    if (scrolled) {
        m_scene.paint(p, m_painter, in, m_layout.scrollX(), m_layout.scrollY(), ratio);
    } else {
        // A repaint of everything means something changed: the kept picture is out of date.
        if (event->region().boundingRect() == viewport()->rect() && event->region().rectCount() == 1)
            m_scene.invalidate();
        else
            in.dirty = event->region();
        m_painter.paint(p, in);
    }
    const double head = in.anim ? in.anim->playheadFrame(in.playhead) : double(in.playhead);
    m_playheadX = int(std::round(m_layout.frameToX(head)));
    m_keyframeLanes->paintClipButtons(p);
}

void TimelineWidget::setClipThumbnails(ClipThumbnails mode)
{
    if (m_thumbMode == mode)
        return;
    m_thumbMode = mode;
    repaintAll();
}

void TimelineWidget::setShowWaveforms(bool on)
{
    if (m_showWaveforms == on)
        return;
    m_showWaveforms = on;
    repaintAll();
}

void TimelineWidget::setShowColorStrip(bool on)
{
    if (m_showColorStrip == on)
        return;
    m_showColorStrip = on;
    repaintAll();
}

void TimelineWidget::setPitchColors(bool on)
{
    if (m_pitchColors == on)
        return;
    m_pitchColors = on;
    repaintAll();
}

void TimelineWidget::setWaveBandsProvider(WaveBandsProvider provider)
{
    m_painter.setWaveBandsProvider(std::move(provider));
    repaintAll();
}

void TimelineWidget::setColorStripProvider(ColorStripProvider provider)
{
    m_painter.setColorStripProvider(std::move(provider));
    repaintAll();
}

void TimelineWidget::setShowSourceTimecode(bool on)
{
    if (m_showSourceTimecode == on)
        return;
    m_showSourceTimecode = on;
    repaintAll();
}

void TimelineWidget::setSilenceHighlight(const SilenceHighlight& highlight)
{
    SilenceAnchors anchors;
    const TimelineData& data = m_ctx.project->timeline()->data();
    for (auto it = highlight.constBegin(); it != highlight.constEnd(); ++it) {
        if (const ClipData* c = editops::clipById(data, it.key()))
            anchors.insert(it.key(), {c->start, c->sourceInUs});
    }
    if (m_silence == highlight && m_silenceAnchors == anchors)
        return;
    m_silence = highlight;
    m_silenceAnchors = anchors;
    repaintAll();
}

std::vector<std::pair<int64_t, int64_t>> TimelineWidget::shownSilence(quint64 clipId) const
{
    auto out = m_silence.value(clipId);
    const TimelineData& data = m_ctx.project->timeline()->data();
    const ClipData* c = editops::clipById(data, clipId);
    const auto anchor = m_silenceAnchors.constFind(clipId);
    if (c && anchor != m_silenceAnchors.constEnd()) {
        const int64_t shift = silenceShift(*c, anchor.value(), data.fps);
        for (auto& [from, to] : out) {
            from += shift;
            to += shift;
        }
    }
    return out;
}

void TimelineWidget::changeEvent(QEvent* event)
{
    if (event->type() == QEvent::PaletteChange || event->type() == QEvent::FontChange)
        m_painter.setStyle(palette(), font());
    m_scene.invalidate();
    QAbstractScrollArea::changeEvent(event);
}

void TimelineWidget::resizeEvent(QResizeEvent* event)
{
    QAbstractScrollArea::resizeEvent(event);
    m_layout.setViewSize(viewport()->size());
    if (m_fitOnFirstShow && viewport()->width() > m_layout.headerWidth() + 50) {
        m_fitOnFirstShow = false;
        zoomToFit();
    }
    if (m_placeOnFirstShow && isVisible())
        applyWaitingPlace();
    if (m_options.centredPlayhead)
        centreOnPlayhead();
    updateScrollBars();
}

// ---- Scrolling ----

void TimelineWidget::updateScrollBars()
{
    m_layout.setViewSize(viewport()->size());
    m_syncingScrollBars = true;
    const TimelineData& data = m_ctx.project->timeline()->data();
    const int trackWidth = m_layout.trackAreaWidth();
    const double contentWidth
        = data.duration() * m_layout.pixelsPerFrame() + trackWidth * kExtraScrollFraction;
    const int maxX = std::max(int(std::ceil(contentWidth)) - trackWidth,
        int(std::lround(m_layout.scrollX()))); // never clamp away the current position
    QScrollBar* h = horizontalScrollBar();
    h->setRange(0, std::max(0, maxX));
    h->setPageStep(std::max(1, trackWidth));
    h->setSingleStep(24);
    h->setValue(int(std::lround(m_layout.scrollX())));

    QScrollBar* v = verticalScrollBar();
    v->setRange(0, m_layout.maxScrollY());
    v->setPageStep(std::max(1, m_layout.rowAreaHeight()));
    v->setSingleStep(16);
    v->setValue(m_layout.scrollY());
    m_layout.setScrollY(v->value());
    m_syncingScrollBars = false;
    m_keyframeLanes->syncGeometry();
    m_automationLanes->syncGeometry();
    emit viewChanged();
}

std::pair<double, double> TimelineWidget::visibleFrameRange() const
{
    return {m_layout.xToFrame(m_layout.headerWidth()), m_layout.xToFrame(viewport()->width())};
}

void TimelineWidget::scrollContentsBy(int, int)
{
    if (m_syncingScrollBars)
        return;
    m_layout.setScrollX(horizontalScrollBar()->value());
    m_layout.setScrollY(verticalScrollBar()->value());
    // Centred playhead: scrolling by hand (wheel) moves the playhead under the centre.
    if (m_options.centredPlayhead && m_drag.mode == DragMode::None) {
        const double centre = m_layout.headerWidth() + m_layout.trackAreaWidth() / 2.0;
        m_ctx.project->timeline()->setPlayhead(
            std::max<int64_t>(0, int64_t(std::floor(m_layout.xToFrame(centre)))));
    }
    // A drag in progress follows the content (e.g. edge auto-scroll).
    if (m_drag.mode != DragMode::None && m_drag.mode != DragMode::Pending
        && m_drag.mode != DragMode::Pan)
        updateDrag(m_drag.lastPos);
    m_keyframeLanes->syncGeometry();
    m_automationLanes->syncGeometry();
    m_scrolled = true;
    viewport()->update();
    emit viewChanged();
}

void TimelineWidget::scrollToFrame(double frame)
{
    m_layout.setScrollX(std::max(0.0, frame) * m_layout.pixelsPerFrame());
    updateScrollBars();
    viewport()->update();
}

void TimelineWidget::wheelEvent(QWheelEvent* event)
{
    // The modifier convention and the zoom anchor are preferences (EditBehaviour, spec
    // 19.3 / 19.6 / 19.7); a few QSettings lookups per wheel event are cheap.
    const EditBehaviour behaviour = EditBehaviour::fromSettings();
    const QPoint angle = event->angleDelta();
    // Qt turns Alt+wheel into a horizontal delta on some platforms: use whichever is set.
    const int anyDelta = angle.y() != 0 ? angle.y() : angle.x();
    const Qt::KeyboardModifiers mods = event->modifiers();
    const bool resolve = behaviour.wheelScheme == WheelScheme::Resolve;
    const double pointerX = event->position().x();
    auto wheelZoom = [&] {
        const double anchor = behaviour.zoomAnchor == ZoomAnchor::Cursor && pointerX >= m_layout.headerWidth()
            ? pointerX
            : zoomAnchorX();
        wheelZoomAt(anyDelta, anchor);
    };
    QScrollBar* h = horizontalScrollBar();
    QScrollBar* v = verticalScrollBar();
    // One wheel notch (120 = 15 degrees) scrolls a tenth of the visible time at any width
    // (the integer step used to truncate: 120 px per notch on any view under 2400 px).
    const double timeStep = m_layout.trackAreaWidth() / 1200.0; // px per 1/8 degree
    if (resolve) {
        if (mods & Qt::AltModifier) {
            wheelZoom();
        } else if (mods & Qt::ShiftModifier) {
            setTrackHeightScaleAt(
                m_layout.heightScale()
                    * std::pow(kWheelHeightPerDegree, std::clamp<double>(anyDelta, -kWheelMaxDelta, kWheelMaxDelta)),
                event->position().y());
        } else if ((mods & Qt::ControlModifier) || angle.x() != 0) {
            // Ctrl+wheel and horizontal touchpad swipes scroll time.
            h->setValue(
                h->value() - int(std::lround((angle.x() != 0 ? angle.x() : angle.y()) * timeStep)));
        } else {
            v->setValue(v->value() - angle.y() / 2);
        }
        event->accept();
        return;
    }
    if (behaviour.wheelScheme == WheelScheme::Zoom) {
        // The plain wheel zooms time; Alt scrolls the tracks (Qt may turn it into a horizontal
        // delta: use whichever is set), Ctrl scrolls time.
        if (mods & Qt::AltModifier) {
            v->setValue(v->value() - anyDelta / 2);
        } else if (mods & Qt::ShiftModifier) {
            setTrackHeightScaleAt(
                m_layout.heightScale()
                    * std::pow(kWheelHeightPerDegree, std::clamp<double>(anyDelta, -kWheelMaxDelta, kWheelMaxDelta)),
                event->position().y());
        } else if (mods & Qt::ControlModifier) {
            h->setValue(h->value() - int(std::lround(anyDelta * timeStep)));
        } else {
            wheelZoom();
        }
        event->accept();
        return;
    }
    if (mods & Qt::ControlModifier) {
        wheelZoom();
        event->accept();
        return;
    }
    // Classic: Shift+wheel (some platforms already turn it into a horizontal delta) and
    // horizontal touchpad swipes scroll time; the plain wheel scrolls tracks when they
    // overflow, otherwise time.
    const bool shift = mods & Qt::ShiftModifier;
    const int dx = angle.x() != 0 ? angle.x() : (shift ? angle.y() : 0);
    if (dx != 0) {
        h->setValue(h->value() - dx * m_layout.trackAreaWidth() / 1200);
    } else if (m_layout.maxScrollY() > 0) {
        v->setValue(v->value() - angle.y() / 2);
    } else {
        h->setValue(h->value() - angle.y() * m_layout.trackAreaWidth() / 1200);
    }
    event->accept();
}

void TimelineWidget::setTrackHeightScale(double scale)
{
    setTrackHeightScaleAt(scale, -1);
}

void TimelineWidget::setTrackHeightScaleAt(double scale, double anchorY)
{
    const TimelineData& data = m_ctx.project->timeline()->data();
    m_layout.setViewSize(viewport()->size());
    const double current = m_layout.heightScale();
    // Growing stops where a row would fill half of the track area (a row already taller, e.g.
    // after the window shrank, is never shrunk by a zoom in).
    if (scale > current)
        scale = std::min(scale, std::max(m_layout.maxHeightScaleFor(data), current));
    scale = std::clamp(scale, TimelineLayout::kMinHeightScale, TimelineLayout::kMaxHeightScale);
    // The content point under the anchor, as (row, fraction of the row).
    const double ruler = timelinemetrics::rulerHeight();
    const double ay = anchorY < ruler ? ruler : anchorY;
    const double contentY = ay - ruler - m_layout.verticalOffset() + m_layout.scrollY();
    const auto& oldRows = m_layout.rows();
    quint64 anchorTrack = 0;
    double fraction = 0;
    for (const TimelineRow& row : oldRows) {
        anchorTrack = row.trackId;
        fraction = (contentY - row.top) / std::max(1, row.height);
        if (contentY < row.top + row.height)
            break; // else: past the last row (or in a gap): extrapolate from the nearest above
    }
    const int oldOffset = m_layout.verticalOffset();
    m_layout.setHeightScale(scale);
    m_layout.rebuild(data);
    for (const TimelineRow& row : m_layout.rows()) {
        if (row.trackId == anchorTrack) {
            const double newContentY = row.top + fraction * row.height;
            m_layout.setScrollY(int(std::lround(newContentY - (ay - ruler - oldOffset))));
            break;
        }
    }
    updateScrollBars();
    repaintAll();
}

// ---- Zoom ----

double TimelineWidget::zoomAnchorX() const
{
    // Zoom around the playhead when it is visible, otherwise around the view centre.
    const double x = m_layout.frameToX(double(m_ctx.project->timeline()->playhead()));
    if (x >= m_layout.headerWidth() && x <= viewport()->width())
        return x;
    return m_layout.headerWidth() + m_layout.trackAreaWidth() / 2.0;
}

void TimelineWidget::zoomBy(double factor, double anchorX)
{
    setPixelsPerFrame(m_layout.pixelsPerFrame() * factor, anchorX);
}

void TimelineWidget::wheelZoomAt(double delta, double anchorX)
{
    const int64_t duration = m_ctx.project->timeline()->data().duration();
    const double current = m_layout.pixelsPerFrame();
    double target = current * std::pow(kWheelZoomPerDegree, std::clamp(delta, -kWheelMaxDelta, kWheelMaxDelta));
    if (target < current) {
        // Zooming out stops at fit (it already has a margin at the right).
        const double fit = m_layout.fitPixelsPerFrame(duration > 0 ? duration : kEmptyTimelineFrames);
        target = std::max(target, std::min(current, fit));
    }
    m_layout.setViewSize(viewport()->size());
    m_layout.setPixelsPerFrame(target, anchorX);
    if (m_options.centredPlayhead) {
        centreOnPlayhead();
        return;
    }
    // Never look at empty time far past the end (the same room updateScrollBars() allows).
    const int trackWidth = m_layout.trackAreaWidth();
    const double maxX = std::max(
        0.0, duration * m_layout.pixelsPerFrame() + trackWidth * kExtraScrollFraction - trackWidth);
    if (m_layout.scrollX() > maxX)
        m_layout.setScrollX(maxX);
    updateScrollBars();
    repaintAll();
}

void TimelineWidget::setPixelsPerFrame(double pixelsPerFrame, double anchorX)
{
    m_layout.setPixelsPerFrame(pixelsPerFrame, anchorX);
    if (m_options.centredPlayhead) {
        centreOnPlayhead();
        return;
    }
    updateScrollBars();
    repaintAll();
}

void TimelineWidget::zoomIn()
{
    zoomBy(kZoomStep, zoomAnchorX());
}

void TimelineWidget::zoomOut()
{
    zoomBy(1.0 / kZoomStep, zoomAnchorX());
}

void TimelineWidget::zoomToFit()
{
    m_layout.setViewSize(viewport()->size());
    const int64_t duration = m_ctx.project->timeline()->data().duration();
    m_layout.setPixelsPerFrame(
        m_layout.fitPixelsPerFrame(duration > 0 ? duration : kEmptyTimelineFrames), m_layout.headerWidth());
    m_layout.setScrollX(0);
    updateScrollBars();
    repaintAll();
}

namespace {

/// The inline track name editor: Enter commits, Esc cancels, losing the focus commits. The
/// keys are its own, not the window's shortcuts.
class TrackNameEditor : public QLineEdit
{
public:
    using QLineEdit::QLineEdit;
    /// Called once: @p commit false for Esc; @p keyboard true for Enter / Esc (the focus then
    /// goes back to the timeline), false when the focus moved elsewhere (it stays there).
    std::function<void(bool commit, bool keyboard)> done;

protected:
    bool event(QEvent* event) override
    {
        if (event->type() == QEvent::ShortcutOverride) {
            const int key = static_cast<QKeyEvent*>(event)->key();
            if (key == Qt::Key_Escape || key == Qt::Key_Return || key == Qt::Key_Enter) {
                event->accept();
                return true;
            }
        }
        return QLineEdit::event(event);
    }
    void keyPressEvent(QKeyEvent* event) override
    {
        if (event->key() == Qt::Key_Escape) {
            finish(false, true);
            return;
        }
        if (event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter) {
            finish(true, true);
            return;
        }
        QLineEdit::keyPressEvent(event);
    }
    void focusOutEvent(QFocusEvent* event) override
    {
        QLineEdit::focusOutEvent(event);
        finish(true, false);
    }

private:
    void finish(bool commit, bool keyboard)
    {
        if (auto d = std::exchange(done, nullptr))
            d(commit, keyboard);
    }
};

/// The name a track header shows: its own, else "Video 1" / "Audio 1" / "Subtitle 1".
QString shownTrackName(const TrackData& track, TrackRef ref)
{
    if (!track.name.isEmpty())
        return track.name;
    const QString pattern = ref.type == TrackType::Video ? TimelineWidget::tr("Video %1")
        : ref.type == TrackType::Subtitle                ? TimelineWidget::tr("Subtitle %1")
                                                         : TimelineWidget::tr("Audio %1");
    return pattern.arg(ref.index + 1);
}

} // namespace

bool TimelineWidget::beginTrackRename(QPointF pos)
{
    const TimelineData& data = m_ctx.project->timeline()->data();
    const TimelineHit hit = m_layout.hitTest(data, pos);
    if (hit.area != TimelineHit::Area::Header || hit.button != HeaderButton::None)
        return false;
    const QRect rect = m_layout.headerNameRect(hit.row);
    const TrackData* track = data.track(hit.track);
    if (!track || rect.isEmpty() || !rect.adjusted(0, -4, 0, 4).contains(pos.toPoint()))
        return false;
    if (m_trackNameEditor)
        m_trackNameEditor->clearFocus(); // commits the open one
    const TrackRef ref = hit.track;
    const QString shown = shownTrackName(*track, ref);
    auto* editor = new TrackNameEditor(shown, viewport());
    editor->setObjectName(QStringLiteral("TrackNameEditor"));
    editor->setGeometry(rect.adjusted(-3, -1, 3, 1));
    editor->selectAll();
    editor->done = [this, editor, ref, shown](bool commit, bool keyboard) {
        const QString name = editor->text().trimmed();
        editor->hide();
        editor->deleteLater();
        if (m_trackNameEditor == editor)
            m_trackNameEditor = nullptr;
        if (commit && name != shown && m_ctx.project->timeline()->data().track(ref))
            m_controller->renameTrack(ref, name);
        if (keyboard)
            setFocus(Qt::OtherFocusReason);
    };
    m_trackNameEditor = editor;
    editor->show();
    editor->setFocus(Qt::MouseFocusReason);
    return true;
}

void TimelineWidget::toggleZoomToFit()
{
    if (m_beforeFit.fitted > 0.0 && m_layout.pixelsPerFrame() == m_beforeFit.fitted) {
        m_layout.setPixelsPerFrame(m_beforeFit.pixelsPerFrame, m_layout.headerWidth());
        m_layout.setScrollX(m_beforeFit.scrollX);
        m_beforeFit = {};
        if (m_options.centredPlayhead)
            centreOnPlayhead();
        updateScrollBars();
        repaintAll();
        return;
    }
    const double ppf = m_layout.pixelsPerFrame();
    const double scrollX = m_layout.scrollX();
    zoomToFit();
    m_beforeFit = {ppf, scrollX, m_layout.pixelsPerFrame()};
}

// ---- Context menus ----

void TimelineWidget::transitionMenu(QMenu& menu, const TransitionRef& ref)
{
    const TimelineData& data = m_ctx.project->timeline()->data();
    const ClipData* clip = editops::clipById(data, ref.clipId);
    const auto& slot = clip ? (ref.head ? clip->transitionIn : clip->transitionOut)
                            : std::optional<TransitionData> {};
    if (!slot)
        return;
    const auto loc = editops::findClip(data, ref.clipId);
    const TrackData* track = loc ? data.track(loc->track) : nullptr;
    const bool editable = track && !track->locked;
    menu.addAction(tr("Open in Inspector"), this,
        [this, ref] { emit inspectRequested(ref.clipId, InspectTarget::Transition); });
    QAction* compose = menu.addAction(tr("Open in Compositing Page"), this,
        [this, ref] { emit openTransitionInCompositingRequested(ref.clipId, ref.head); });
    compose->setEnabled(slot->type == kCompositionTransition);
    compose->setToolTip(slot->type == kCompositionTransition
            ? tr("Builds the transition as a node graph from the outgoing and the incoming clip")
            : tr("Only a Fusion Composition transition can be built on the page: drag it from the Effects Library, Fusion Transitions"));
    // Resolve: right-click a Fusion transition > Create Transition Preset (Effects Library, User).
    QAction* preset = menu.addAction(tr("Create Transition Preset…"), this, [this, ref] {
        const ClipData* c = editops::clipById(m_ctx.project->timeline()->data(), ref.clipId);
        const auto& t = c ? (ref.head ? c->transitionIn : c->transitionOut)
                          : std::optional<TransitionData> {};
        if (!t || t->type != kCompositionTransition)
            return;
        bool ok = false;
        const QString name = QInputDialog::getText(this, tr("Create Transition Preset"),
            tr("Name of the preset:"), QLineEdit::Normal, tr("My Transition"), &ok).trimmed();
        if (!ok || name.isEmpty())
            return;
        transitionpresets::Preset p;
        p.name = name;
        p.duration = std::max<int64_t>(1, t->duration);
        p.composition = t->composition ? *t->composition : compops::defaultTransitionComposition(t->duration);
        QString error;
        if (transitionpresets::save(p, &error).isEmpty())
            QMessageBox::warning(this, tr("Create Transition Preset"), tr("Cannot save the preset: %1").arg(error));
    });
    preset->setObjectName(QStringLiteral("CreateTransitionPreset"));
    preset->setEnabled(slot->type == kCompositionTransition);
    preset->setToolTip(slot->type == kCompositionTransition
            ? tr("Saves this transition's node graph in the Effects Library, Video Transitions, User Presets")
            : tr("Only a Fusion Composition transition can be saved as a preset"));
    menu.addSeparator();
    QAction* duration = menu.addAction(tr("Change Transition Duration…"), this, [this, ref] {
        const ClipData* c = editops::clipById(m_ctx.project->timeline()->data(), ref.clipId);
        const auto& t = c ? (ref.head ? c->transitionIn : c->transitionOut)
                          : std::optional<TransitionData> {};
        if (!t)
            return;
        const int64_t limit = editops::maxTransitionDuration(
            m_ctx.project->timeline()->data(), ref.clipId, ref.head, t->alignment, false);
        bool ok = false;
        const int frames
            = QInputDialog::getInt(this, tr("Change Transition Duration"), tr("Duration (frames):"),
                int(t->duration), 1, int(std::max<int64_t>(1, limit)), 1, &ok);
        if (ok)
            m_controller->setTransitionDuration(ref.clipId, ref.head, frames);
    });
    duration->setEnabled(editable);
    if (editops::cutNeighbour(data, ref.clipId, ref.head)) {
        QAction* overlap = menu.addAction(tr("Overlap Clips"), this, [this, ref](bool on) {
            m_controller->setTransitionOverlap(ref.clipId, ref.head, on);
        });
        overlap->setObjectName(QStringLiteral("TransitionOverlapClips"));
        overlap->setCheckable(true);
        overlap->setChecked(editops::transitionOverlapped(*slot));
        overlap->setEnabled(editable);
        QMenu* sub = menu.addMenu(tr("Transition Alignment"));
        sub->setEnabled(editable);
        const std::pair<TransitionAlignment, QString> choices[] = {
            {TransitionAlignment::EndOnCut, tr("End on Edit")},
            {TransitionAlignment::Centre, tr("Centre on Edit")},
            {TransitionAlignment::StartOnCut, tr("Start on Edit")},
        };
        for (const auto& [alignment, text] : choices) {
            QAction* a = sub->addAction(text, this, [this, ref, alignment = alignment] {
                m_controller->setTransitionAlignment(ref.clipId, ref.head, alignment);
            });
            a->setCheckable(true);
            a->setChecked(slot->alignment == alignment);
        }
    }
    menu.addSeparator();
    QAction* del = menu.addAction(
        tr("Delete Transition"), this, [this, ref] { m_controller->deleteTransition(ref); });
    del->setEnabled(editable);
}

void TimelineWidget::addTrackHeightMenu(QMenu& menu, TrackRef ref, bool allTracks)
{
    using Preset = TimelineController::TrackHeightPreset;
    QMenu* sub = menu.addMenu(allTracks ? tr("Track Height (All Tracks)") : tr("Track Height"));
    sub->setObjectName(QStringLiteral("TrackHeightMenu"));
    const TrackData* track = m_ctx.project->timeline()->data().track(ref);
    const std::optional<Preset> current
        = track && !allTracks ? TimelineController::heightPresetOf(*track) : std::nullopt;
    const std::pair<Preset, QString> presets[] = {
        {Preset::Small, tr("Small")},
        {Preset::Medium, tr("Medium")},
        {Preset::Large, tr("Large")},
    };
    for (const auto& [preset, text] : presets) {
        QAction* a = sub->addAction(text, this, [this, ref, p = preset, allTracks] {
            m_controller->setTrackHeightPreset(ref, p, allTracks);
        });
        a->setCheckable(!allTracks);
        a->setChecked(current == preset);
    }
}

void TimelineWidget::addMulticamAngleMenu(QMenu& menu, quint64 id)
{
    const TimelineData& data = m_ctx.project->timeline()->data();
    const auto lookup = m_ctx.project->timelineLookup();
    const ClipData* clip = editops::clipById(data, id);
    if (!clip || !multicam::isMulticamClip(*clip, lookup))
        return;
    // Multicam clips: angle switch per side, edit the angles, flatten.
    const TimelineData* mc = lookup(clip->nestedUid);
    QMenu* angles = menu.addMenu(tr("Switch Multicam Clip Angle"));
    angles->setObjectName(QStringLiteral("SwitchAngleMenu"));
    const multicam::MulticamParts parts = multicam::parts(data, id);
    const std::pair<multicam::AngleTarget, QString> sides[] = {
        {multicam::AngleTarget::Both, tr("Video and Audio")},
        {multicam::AngleTarget::Video, tr("Video")},
        {multicam::AngleTarget::Audio, tr("Audio")},
    };
    for (const auto& [target, text] : sides) {
        const multicam::AngleTarget side = target;
        if ((side == multicam::AngleTarget::Video && parts.video.isEmpty())
            || (side == multicam::AngleTarget::Audio && parts.audio.isEmpty()))
            continue;
        QMenu* sub = angles->addMenu(text);
        const quint64 shownBy = side == multicam::AngleTarget::Audio && !parts.audio.isEmpty()
            ? parts.audio.first()
            : (!parts.video.isEmpty() ? parts.video.first() : id);
        const int current = editops::clipById(data, shownBy)->multicamAngle;
        for (int a = 0; a < multicam::angleCount(*mc); ++a) {
            QAction* act = sub->addAction(
                QStringLiteral("%1  %2").arg(a + 1).arg(multicam::angleName(*mc, a)), this,
                [this, id, a, side] { m_controller->switchMulticamAngle(id, a, side); });
            act->setCheckable(true);
            act->setChecked(side != multicam::AngleTarget::Both && a == current);
        }
    }
}

void TimelineWidget::addRemoveTransitionsEntry(QMenu& menu, quint64 id, TrackRef track)
{
    const TimelineData& data = m_ctx.project->timeline()->data();
    const ClipData* clip = editops::clipById(data, id);
    const TrackData* clipTrack = data.track(track);
    const bool editable = clipTrack && !clipTrack->locked;
    if (editable && clip && (clip->transitionIn || clip->transitionOut)) {
        menu.addAction(tr("Remove Transitions"), this, [this, id] {
            m_ctx.project->beginEdit(tr("Remove Transitions"));
            if (ClipData* c = editops::clipById(m_ctx.project->timeline()->mutableData(), id)) {
                c->transitionIn.reset();
                c->transitionOut.reset();
            }
            m_ctx.project->endEdit();
        });
    }
}

void TimelineWidget::addTransitionAlignmentMenus(QMenu& menu, quint64 id, TrackRef track)
{
    const TimelineData& data = m_ctx.project->timeline()->data();
    const ClipData* clip = editops::clipById(data, id);
    const TrackData* clipTrack = data.track(track);
    const bool editable = clipTrack && !clipTrack->locked;
    // Alignment of the transitions at a cut (spec 13.5).
    if (editable && clip) {
        for (const bool head : {true, false}) {
            const auto& slot = head ? clip->transitionIn : clip->transitionOut;
            if (!slot || !editops::cutNeighbour(data, id, head))
                continue;
            QMenu* sub = menu.addMenu(
                head ? tr("Transition Alignment (Start)") : tr("Transition Alignment (End)"));
            const std::pair<TransitionAlignment, QString> choices[] = {
                {TransitionAlignment::EndOnCut, tr("End on Edit")},
                {TransitionAlignment::Centre, tr("Centre on Edit")},
                {TransitionAlignment::StartOnCut, tr("Start on Edit")},
            };
            for (const auto& [alignment, text] : choices) {
                QAction* a = sub->addAction(text, this, [this, id, head, alignment] {
                    m_controller->setTransitionAlignment(id, head, alignment);
                });
                a->setCheckable(true);
                a->setChecked(slot->alignment == alignment);
            }
        }
    }
}

void TimelineWidget::addRemoveEffectsEntry(QMenu& menu, quint64 id, TrackRef track)
{
    const TimelineData& data = m_ctx.project->timeline()->data();
    const ClipData* clip = editops::clipById(data, id);
    const TrackData* clipTrack = data.track(track);
    const bool editable = clipTrack && !clipTrack->locked;
    if (editable && clip && !clip->effects.isEmpty()) {
        menu.addAction(tr("Remove Effects"), this, [this, id] {
            m_ctx.project->beginEdit(tr("Remove Effects"));
            if (ClipData* c = editops::clipById(m_ctx.project->timeline()->mutableData(), id))
                c->effects.clear();
            m_ctx.project->endEdit();
        });
    }
}

void TimelineWidget::streamlinedClipMenu(QMenu& menu, const TimelineHit& hit)
{
    ActionRegistry* reg = m_ctx.actions;
    if (!reg)
        return;
    const TimelineData& data = m_ctx.project->timeline()->data();
    const quint64 id = hit.clipId;
    const ClipData* clip = editops::clipById(data, id);
    const TrackData* track = data.track(hit.track);
    const bool editable = track && !track->locked;
    const bool multi = m_selected.size() > 1;
    const auto lookup = m_ctx.project->timelineLookup();
    const bool isMulticam = clip && multicam::isMulticamClip(*clip, lookup);
    const bool clipboardFull = !m_controller->clipboard().isEmpty();
    auto add = [&](QMenu& into, const char* actionId, const QString& label = {}) {
        return menulayout::addCommand(&into, *reg, QLatin1String(actionId), label);
    };

    // A short menu plus one "More" submenu (owner feedback). Submenus are kept for real lists
    // only (speed and duration tools, clip colours, flags, multicam angles); groups that once
    // were submenus inside More (Compound, Composition, Remove) are plain entries there, and
    // New Compound Clip, used all the time, sits in the menu itself.
    // Clipboard.
    add(menu, "edit.cut");
    add(menu, "edit.copy");
    if (clipboardFull)
        add(menu, "edit.paste");
    menu.addSeparator();
    // Edit.
    add(menu, "edit.split", tr("Split at Playhead"));
    add(menu, "clip.toggle_enabled",
        clip && !clip->enabled ? tr("Enable Clip") : tr("Disable Clip"));
    if (editable)
        add(menu, "timeline.add_transition", tr("Add Transition"));
    add(menu, "clip.new_compound", tr("New Compound Clip…"));
    add(menu, "clip.new_fusion", tr("New Fusion Clip…"));
    menu.addSeparator();
    // Clip properties.
    QMenu* speed = menu.addMenu(tr("Speed and Duration"));
    speed->setObjectName(QStringLiteral("SpeedAndDurationMenu"));
    add(*speed, "clip.change_speed", tr("Change Speed…"));
    add(*speed, "clip.change_duration", tr("Change Duration…"));
    speed->addSeparator();
    add(*speed, "clip.retime_controls", tr("Retime Controls"));
    add(*speed, "clip.retime_curve", tr("Retime Curve"));
    if (hit.track.type == TrackType::Audio)
        add(*speed, "clip.elastic_wave", tr("Elastic Wave"));
    if (hit.track.type == TrackType::Audio)
        addRemixMenu(menu, hit.clipId);
    add(*speed, "clip.freeze_frame", tr("Freeze Frame"));
    if (clip && clip->linkGroup != 0)
        add(menu, "clip.unlink", tr("Unlink"));
    else if (multi)
        add(menu, "clip.link", tr("Link"));
    if (clip && clip->kind == ClipKind::Media)
        add(menu, "clip.attributes", tr("Attributes…"));
    if (editable) {
        menu.addSeparator();
        add(menu, "edit.delete", tr("Delete"));
        add(menu, "edit.ripple_delete", tr("Ripple Delete"));
        if (clip && (clip->kind == ClipKind::Media || clip->kind == ClipKind::Nested))
            add(menu, "edit.ripple_delete_silence", tr("Ripple Delete Silence…"));
    }

    // The rest, in one submenu so the menu stays short; no submenu inside it holds a single
    // entry or a group that could be plain entries.
    QMenu* more = menu.addMenu(tr("More"));
    more->setObjectName(QStringLiteral("MoreClipMenu"));
    addClipColorMenus(*more, m_ctx, m_ctx.selection->clips(), this);
    if (hit.track.type == TrackType::Audio || (clip && clip->linkGroup != 0))
        add(*more, "clip.normalize_audio", tr("Normalize Audio…"));
        add(*more, "clip.separate_stems", tr("Separate Stems (AI)…"));
    if (clipboardFull)
        add(*more, "edit.paste_attributes", tr("Paste Attributes…"));
    if (clip && clip->kind == ClipKind::Media)
        add(*more, "timeline.find_in_media_pool", tr("Find in Media Pool"));
    if (multi) {
        QMenu* align = more->addMenu(tr("Auto Align Clips"));
        align->setObjectName(QStringLiteral("AutoAlignMenu"));
        add(*align, "clip.auto_align_waveform", tr("Based on Waveform"));
        add(*align, "clip.auto_align_timecode", tr("Based on Timecode"));
    }
    if (clip && clip->kind == ClipKind::Nested) {
        more->addSeparator();
        add(*more, "clip.open_in_timeline", tr("Open in Timeline"));
        if (!isMulticam)
            add(*more, "clip.decompose", tr("Decompose in Place"));
    }
    if (isMulticam) {
        more->addSeparator();
        QMenu* multicamMenu = more->addMenu(tr("Multicam Angle"));
        multicamMenu->setObjectName(QStringLiteral("MulticamMenu"));
        addMulticamAngleMenu(*multicamMenu, id);
        add(*more, "multicam.flatten", tr("Flatten Multicam Clip"));
    }
    if (clip && hit.track.type == TrackType::Video) {
        more->addSeparator();
        add(*more, "clip.open_in_compositing", tr("Open in Compositing Page"));
        add(*more, "clip.reset_composition", tr("Reset Composition"));
    }
    // Remove: only what the clip has, as plain entries.
    QMenu remove;
    addRemoveTransitionsEntry(remove, id, hit.track);
    addRemoveEffectsEntry(remove, id, hit.track);
    const QList<QAction*> removals = remove.actions();
    if (!removals.isEmpty()) {
        more->addSeparator();
        for (QAction* a : removals) {
            a->setParent(more);
            more->addAction(a);
        }
        addTransitionAlignmentMenus(*more, id, hit.track);
    }
}

void TimelineWidget::contextMenuEvent(QContextMenuEvent* event)
{
    if (m_drag.mode != DragMode::None || m_options.readOnly)
        return;
    // Retime controls: the speed point menu on a point, the speed menu on a segment.
    quint64 retimeClip = 0;
    const retimebar::Hit rh = retimeHitAt(event->pos(), &retimeClip);
    if (rh.kind == retimebar::Hit::Kind::PointTop || rh.kind == retimebar::Hit::Kind::PointBottom) {
        showSpeedPointMenu(retimeClip, rh.localFrame, event->pos());
        return;
    }
    if (rh.kind == retimebar::Hit::Kind::Segment) {
        showSpeedMenu(retimeClip, rh.segment, event->pos());
        return;
    }
    if (warpMenu(event->pos(), event->globalPos()))
        return; // a warp point (Elastic Wave, spec 386)
    if (levelKeyMenu(event->pos(), event->globalPos()))
        return; // a volume key on a level line (spec 31.2)
    const TimelineData& data = m_ctx.project->timeline()->data();
    TimelineHit hit = m_layout.hitTest(data, event->pos());
    // A clip on a locked track is not selectable (spec 12.16): the right-click acts on the empty
    // track area there, so the selection stays and only the track menu shows (spec 12.17).
    if (hit.area == TimelineHit::Area::Clip) {
        const TrackData* t = data.track(hit.track);
        if (t && t->locked) {
            hit.area = TimelineHit::Area::Track;
            hit.clipId = 0;
        }
    }
    ActionRegistry* reg = m_ctx.actions;
    auto action = [reg](const char* id) { return reg ? reg->action(QLatin1String(id)) : nullptr; };
    QMenu menu(this);
    auto addAction = [&](const char* id) {
        if (QAction* a = action(id))
            menu.addAction(a);
    };

    // A transition wins over the clip under it (spec 13.10).
    if (const auto t = transitionAt(event->pos())) {
        m_controller->selectTransition(*t);
        transitionMenu(menu, *t);
        menu.exec(event->globalPos());
        return;
    }

    switch (hit.area) {
    case TimelineHit::Area::Header:
    case TimelineHit::Area::HeaderResize: {
        const TrackRef ref = hit.track;
        const TrackData* track = data.track(ref);
        if (hit.button == HeaderButton::Arm && track && ref.type == TrackType::Audio) {
            fillVoiceOverInputMenu(menu, m_ctx.voiceOver, track->id); // right-click on R
            menu.exec(event->globalPos());
            return;
        }
        menu.addAction(tr("Rename Track…"), this, [this, ref, track] {
            bool ok = false;
            const QString name = QInputDialog::getText(
                this, tr("Rename Track"), tr("Name:"), QLineEdit::Normal, track->name, &ok);
            if (ok)
                m_controller->renameTrack(ref, name.trimmed());
        });
        menu.addAction(track->locked ? tr("Unlock Track") : tr("Lock Track"), this,
            [this, ref] { m_controller->toggleTrackFlag(ref, TimelineController::FlagLocked); });
        // The header buttons as menu entries (Resolve offers them in the header menu too).
        if (ref.type == TrackType::Video)
            menu.addAction(
                track->enabled ? tr("Disable Track") : tr("Enable Track"), this, [this, ref] {
                    m_controller->toggleTrackFlag(ref, TimelineController::FlagEnabled);
                });
        if (ref.type == TrackType::Audio) {
            const quint64 trackId = track->id;
            menu.addAction(m_automationLanes->isOpen(trackId) ? tr("Hide Automation Lane")
                                                              : tr("Show Automation Lane"),
                this, [this, trackId] { m_automationLanes->toggle(trackId); });
            menu.addAction(track->muted ? tr("Unmute Track") : tr("Mute Track"), this,
                [this, ref] { m_controller->toggleTrackFlag(ref, TimelineController::FlagMuted); });
            menu.addAction(track->solo ? tr("Unsolo Track") : tr("Solo Track"), this,
                [this, ref] { m_controller->toggleTrackFlag(ref, TimelineController::FlagSolo); });
            const quint64 mixTrack = track->id;
            menu.addAction(tr("Normalize Audio Levels…"), this, [this, mixTrack] {
                normalizeMix(m_ctx.project, MixTarget::track(mixTrack), this);
            });
            if (m_ctx.voiceOver) {
                const quint64 id = track->id;
                VoiceOverController* vo = m_ctx.voiceOver;
                menu.addAction(vo->isArmed(id) ? tr("Disarm Voice-Over") : tr("Arm for Voice-Over"),
                    this, [vo, id] { vo->toggleArm(id); });
                fillVoiceOverInputMenu(*menu.addMenu(tr("Voice-Over Input")), vo, id);
            }
        }
        menu.addSeparator();
        // Move Track Up / Down (spec 12.9): on screen, so the outermost track cannot move out.
        const int count = int(data.tracks(ref.type).size());
        const bool screenTop
            = ref.type == TrackType::Audio ? ref.index == 0 : ref.index == count - 1;
        const bool screenBottom
            = ref.type == TrackType::Audio ? ref.index == count - 1 : ref.index == 0;
        menu.addAction(tr("Move Track Up"), this, [this, ref] { m_controller->moveTrack(ref, 1); })
            ->setEnabled(!screenTop);
        menu.addAction(
                tr("Move Track Down"), this, [this, ref] { m_controller->moveTrack(ref, -1); })
            ->setEnabled(!screenBottom);
        addTrackHeightMenu(menu, ref, false);
        menu.addSeparator();
        menu.addAction(tr("Add Track Above"), this,
            [this, ref] { m_controller->addTrack(ref.type, ref.index + 1); });
        menu.addAction(tr("Add Track Below"), this,
            [this, ref] { m_controller->addTrack(ref.type, ref.index); });
        addAction("timeline.add_video_track");
        addAction("timeline.add_audio_track");
        addAction("timeline.add_subtitle_track");
        if (ref.type == TrackType::Subtitle) {
            menu.addSeparator();
            // On this track (spec 28.16), with the menu command's text.
            const QAction* command = action("timeline.add_subtitle");
            menu.addAction(command ? command->text() : tr("Add Subtitle"), this,
                [this, ref] { m_controller->addSubtitleAtPlayhead(ref.index); });
        }
        menu.addSeparator();
        QAction* del = menu.addAction(
            tr("Delete Track"), this, [this, ref] { m_controller->removeTrack(ref); });
        del->setEnabled(!track->locked);
        addAction("timeline.delete_empty_tracks");
        break;
    }
    case TimelineHit::Area::Clip: {
        if (!m_selected.contains(hit.clipId))
            m_ctx.selection->setClips(clickedWithLinks(hit.clipId));
        if (menulayout::streamlined()) {
            streamlinedClipMenu(menu, hit);
            break;
        }
        addAction("edit.cut");
        addAction("edit.copy");
        addAction("edit.paste");
        addAction("edit.paste_attributes"); // Resolve's clip menu offers it (spec 16.7)
        menu.addSeparator();
        addAction("edit.split");
        addAction("clip.toggle_enabled");
        addAction("timeline.add_transition");
        menu.addSeparator();
        addAction("clip.change_speed");
        addAction("clip.change_duration");
        // Retime tools in one submenu, as the menu would be taller than a screen otherwise.
        if (QMenu* retime = menu.addMenu(tr("Retime"))) {
            retime->setObjectName(QStringLiteral("RetimeMenu"));
            for (const char* id : {"clip.retime_controls", "clip.retime_curve",
                     "clip.freeze_frame", "clip.speed_increase", "clip.speed_decrease"}) {
                if (QAction* a = action(id))
                    retime->addAction(a);
            }
        }
        menu.addSeparator();
        addAction("clip.normalize_audio");
        addAction("clip.separate_stems");
        addAction("clip.smart_reframe");
        menu.addSeparator();
        addAction("clip.link");
        addAction("clip.unlink");
        // Auto Align Clips (issue 16): line the selected clips up by sound or timecode.
        if (QMenu* align = menu.addMenu(tr("Auto Align Clips"))) {
            align->setObjectName(QStringLiteral("AutoAlignMenu"));
            for (const char* id : {"clip.auto_align_waveform", "clip.auto_align_timecode"}) {
                if (QAction* a = action(id))
                    align->addAction(a);
            }
        }
        menu.addSeparator();
        // Organisation (bins branch): clip colour, flags of the source, find its source.
        addClipColorMenus(menu, m_ctx, m_ctx.selection->clips(), this);
        addAction("timeline.find_in_media_pool");
        menu.addSeparator();
        const quint64 id = hit.clipId;
        const ClipData* clip = editops::clipById(data, id);
        // Compound clips (spec 26): create from the selection; open / decompose an instance.
        addAction("clip.new_compound");
        addAction("clip.new_fusion");
        const auto lookup = m_ctx.project->timelineLookup();
        if (clip && multicam::isMulticamClip(*clip, lookup)) {
            addMulticamAngleMenu(menu, id);
            addAction("clip.open_in_timeline");
            addAction("multicam.flatten");
        } else if (clip && clip->kind == ClipKind::Nested) {
            addAction("clip.open_in_timeline");
            addAction("clip.decompose");
        }
        // Clip Attributes: the audio routing is per clip, the rest the media pool item's (31.6, 31.16).
        if (clip && clip->kind == ClipKind::Media)
            addAction("clip.attributes");
        // Compositions (spec 42b): the clip's node graph on the Compositing page.
        if (clip && hit.track.type == TrackType::Video) {
            menu.addSeparator();
            addAction("clip.open_in_compositing");
            // Only a clip that has a composition can be reset (hidden, not greyed).
            if (compadapter::hasComposition(*m_ctx.project, id))
                addAction("clip.reset_composition");
        }
        menu.addSeparator();
        addRemoveTransitionsEntry(menu, id, hit.track);
        addTransitionAlignmentMenus(menu, id, hit.track);
        addRemoveEffectsEntry(menu, id, hit.track);
        menu.addSeparator();
        addAction("edit.delete");
        addAction("edit.ripple_delete");
        if (const ClipData* c = editops::clipById(data, id);
            c && (c->kind == ClipKind::Media || c->kind == ClipKind::Nested))
            addAction("edit.ripple_delete_silence");
        break;
    }
    case TimelineHit::Area::Track: {
        const TrackRef ref = hit.track;
        const int64_t frame = m_layout.frameAtX(event->pos().x());
        if (editops::gapAt(data, ref, frame)) {
            // Shown on gaps between clips only; greyed out when it cannot close (locked track
            // or other tracks in the way), so it never silently does nothing.
            QAction* close = menu.addAction(tr("Close Gap"), this,
                [this, ref, frame] { m_controller->closeGapAt(ref, frame); });
            close->setEnabled(m_controller->canCloseGapAt(ref, frame));
            menu.addSeparator();
        }
        addAction("edit.paste");
        addAction("edit.select_all");
        menu.addSeparator();
        if (ref.type == TrackType::Subtitle) {
            // Resolve: right-click in a subtitle track adds a caption there (at the playhead).
            menu.addAction(tr("Add Subtitle"), this, [this, frame, ref] {
                m_ctx.project->timeline()->setPlayhead(frame);
                m_controller->addSubtitleAtPlayhead(ref.index);
            });
            menu.addSeparator();
        }
        addAction("timeline.add_video_track");
        addAction("timeline.add_audio_track");
        addAction("timeline.add_subtitle_track");
        break;
    }
    case TimelineHit::Area::Ruler: {
        const int64_t frame = m_layout.frameAtX(event->pos().x());
        menu.addAction(tr("Add Marker Here"), this, [this, frame] {
            m_ctx.project->timeline()->setPlayhead(frame);
            m_controller->addMarker();
        });
        // A marker within a few pixels can be changed; a right click selects it, as for clips.
        if (const int64_t markerFrame = markerFlagNear(event->pos()); markerFrame >= 0) {
            if (!m_ctx.selection->isMarkerSelected(markerFrame))
                selectOnlyMarker(markerFrame);
            if (m_ctx.selection->markers().size() > 1) {
                menu.addAction(tr("Delete Markers"), m_controller,
                    &TimelineController::deleteSelectedMarkers);
                QMenu* colors = menu.addMenu(tr("Marker Color"));
                colors->setObjectName(QStringLiteral("SelectedMarkerColorMenu"));
                for (const auto& [name, color] : timelinedialogs::markerColors()) {
                    QPixmap swatch(12, 12);
                    swatch.fill(color); // user data: the marker's colour
                    colors->addAction(QIcon(swatch), name, m_controller,
                        [this, color = color] { m_controller->setSelectedMarkersColor(color); });
                }
            } else {
                // Name, colour and note (the marker editor, as a double-click on it).
                menu.addAction(tr("Modify Marker…"), this,
                    [this, markerFrame] { m_controller->editTimelineMarker(markerFrame); });
                menu.addAction(tr("Delete Marker"), this, [this, markerFrame] {
                    m_ctx.project->beginEdit(tr("Delete Marker"));
                    m_ctx.project->timeline()->mutableData().markers.removeIf(
                        [markerFrame](const Marker& m) { return m.frame == markerFrame; });
                    m_ctx.project->endEdit();
                });
            }
        }
        menu.addSeparator();
        addAction("mark.in");
        addAction("mark.out");
        addAction("mark.clear_both");
        break;
    }
    case TimelineHit::Area::Divider:
    case TimelineHit::Area::None:
        return;
    }
    if (!menu.isEmpty())
        menu.exec(event->globalPos());
}

} // namespace kk
