// SPDX-License-Identifier: GPL-3.0-or-later
// EditPage layout and panel visibility handling.
#include "app/pages/EditPage.h"
#include "core/StartupTrace.h"

#include "app/AppInfo.h"
#include "core/EditOps.h"
#include "core/EffectRegistry.h"
#include "core/MediaUsage.h"
#include "core/Project.h"
#include "core/SelectionModel.h"
#include "core/Timeline.h"
#include "playback/PlaybackEngine.h"
#include "playback/SourcePlayer.h"
#include "ui/audio/MeterModel.h"
#include "ui/audio/MixerController.h"
#include "ui/audio/MixerPanel.h"
#include "ui/common/ActionRegistry.h"
#include "ui/common/AppContext.h"
#include "ui/common/Icons.h"
#include "ui/common/Metrics.h"
#include "ui/common/PanelFrame.h"
#include "ui/common/PanelSplitter.h"
#include "ui/common/PopOut.h"
#include "ui/common/StyleTokens.h"
#include "ui/editindex/EditIndexPanel.h"
#include "ui/transcript/TranscriptPanel.h"
#include "ui/effects/EffectActions.h"
#include "ui/effects/EffectsLibraryPanel.h"
#include "ui/effects/EffectsLivePreview.h"
#include "ui/inspector/InspectorPanel.h"
#include "ui/keyframes/KeyframesPanel.h"
#include "ui/mediapool/MediaPoolPanel.h"
#include "ui/online/OnlineResourcesPanel.h"
#include "ui/mediapool/MetadataPanel.h"
#include "ui/timeline/KeyframeLanes.h"
#include "ui/timeline/TimelineController.h"
#include "ui/timeline/TimelinePanel.h"
#include "ui/timeline/TimelineWidget.h"
#include "ui/viewer/ViewerPanel.h"

#include <QAction>
#include <QApplication>
#include <QCloseEvent>
#include <QCursor>
#include <QMenu>
#include <QGuiApplication>
#include <QMainWindow>
#include <QResizeEvent>
#include <QSettings>
#include <QSplitter>
#include <QStatusBar>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>
#include <QWindow>

#include <algorithm>
#include <cmath>
#include <functional>
#include <memory>

namespace kk {

namespace {

// Default sizes for a 1920x1080 window; applyDefaultWidths() and applyDefaultHeights() scale
// them to the real size, the widths whenever the page is resized until the user drags a column
// splitter (QSplitter alone would give the whole difference to the stretching viewers, leaving
// the side columns narrow when the window starts small and is then maximised).
constexpr int kLeftColumnWidth = 460; ///< media pool / effects / edit index column
constexpr int kViewerWidth = 490;
constexpr int kRightColumnWidth = 480; ///< inspector / metadata column
/// Version of the stored splitter layout. Layouts stored by older versions are ignored once:
/// version 1 could store side columns squeezed by the resize problem above, version 2 had the
/// Keyframes panel in the main splitter, version 3 (up to 1.1.4) stored squeezed side columns
/// after a start in single viewer mode (updateViewers() before the first layout).
constexpr int kLayoutVersion = 5; ///< 5: the Inspector starts closed (Resolve's default)
/// Version of the panel arrangement (title drop-downs, panel slots, full-height columns; spec 272).
/// A layout without it comes from before those existed: restoreLayout() migrates it.
constexpr int kPanelUiVersion = 2;
constexpr int kRowsLayoutVersion = 3; ///< oldest version whose row heights are still used
// Row heights at 1920x1080. With the Resolve look: R21's viewers and media pool (56 to 544) and
// timeline (545 to 1031); otherwise the older 474 / 506.
int topRowHeight() { return style::resolveLook() ? 486 : 474; }
int bottomRowHeight() { return style::resolveLook() ? 487 : 506; }
constexpr int kMixerWidth = 260;
// Expand View (spec 365): the viewer's title and transport rows, its narrowest default width
// (the transport buttons fit) and the most of the page it takes by default.
constexpr int kViewerChromeHeight = 90;
constexpr int kExpandedViewerMinWidth = 360;
constexpr int kExpandedViewerMaxPercent = 45;
constexpr int kKeyframesMinDockHeight = 160; ///< below this a shown docked panel is resized
/// Room kept for two viewers next to the default columns. A constant, not the viewers' size
/// hints: those change while a viewer is hidden, and the columns must match in both modes.
constexpr int kTwoViewersMinWidth = 1065; // with the splitter handles
constexpr int kLeftColumnMinDefault = 240; ///< narrowest left column a layout starts with
constexpr double kKeyframesDockShare = 0.55; ///< of the left column when it opens docked
constexpr int kMinColumnPanelHeight = 120; ///< other left-column panels keep at least this
constexpr int kKeyframesMinColumnWidth = 640; ///< left column width (of 1920) while it is docked
const QSize kKeyframesWindowSize(1400, 520); ///< first floating window size
constexpr int kTearOffGrabY = 12; ///< px below the window top where the pointer holds it
constexpr int kTearOffMoveRetryMs = 15; ///< wait for the torn-off window to be mapped ...
constexpr int kTearOffMoveAttempts = 40; ///< ... at most this often (600 ms)
constexpr int kReferenceWidth = kLeftColumnWidth + 2 * kViewerWidth + kRightColumnWidth;

QSplitter* makeSplitter(Qt::Orientation orientation)
{
    return new PanelSplitter(orientation); // hover-highlighted handles, no collapsing
}

} // namespace

EditPage::EditPage(AppContext& ctx, QWidget* parent)
    : Page(parent)
    , m_ctx(ctx)
{
    m_mediaPool = new MediaPoolPanel(ctx);
    startuptrace::mark("EditPage: m_mediaPool");
    m_effects = new EffectsLibraryPanel(ctx);
    m_fullHeightAction = m_effects->fullHeightAction();
    connect(m_fullHeightAction, &QAction::toggled, this,
        [this](bool on) { setLeftColumnFullHeight(on); });
    startuptrace::mark("EditPage: m_effects");
    m_editIndex = new EditIndexPanel(ctx);
    startuptrace::mark("EditPage: m_editIndex");
    m_transcript = new TranscriptPanel(ctx);
    startuptrace::mark("EditPage: m_transcript");
    m_sourceViewer = new ViewerPanel(ViewerPanel::Mode::Source, ctx);
    startuptrace::mark("EditPage: m_sourceViewer");
    m_timelineViewer = new ViewerPanel(ViewerPanel::Mode::Timeline, ctx);
    startuptrace::mark("EditPage: m_timelineViewer");
    m_inspector = new InspectorPanel(ctx);
    startuptrace::mark("EditPage: m_inspector");
    m_metadata = new MetadataPanel(ctx);
    startuptrace::mark("EditPage: m_metadata");
    m_timeline = new TimelinePanel(ctx);
    startuptrace::mark("EditPage: m_timeline");
    // A double-clicked transition goes onto the selected edit point, or with nothing selected
    // onto the edit nearest the playhead, like Ctrl+T (spec 13.18); selected clips keep the
    // library's own rule, except several selected clips of the transition's kind: it goes at
    // both ends of every one of them, like Ctrl+T (owner request 1.8.1).
    m_effects->setTransitionHandler([this](const QString& id) {
        TimelineController* c = m_timeline->controller();
        if (c->selectedEdit().isEmpty() && !m_ctx.selection->clips().isEmpty()) {
            const EffectDescriptor* desc = EffectRegistry::instance().find(id);
            const TimelineData& data = m_ctx.project->timeline()->data();
            int fitting = 0;
            for (quint64 clipId : c->effectiveSelection()) {
                const auto loc = editops::findClip(data, clipId);
                if (desc && loc
                    && effectactions::transitionFitsTrack(desc->category, loc->track.type))
                    ++fitting;
            }
            if (fitting < 2)
                return false;
        }
        return c->addTransition(id);
    });
    // Live Preview (spec 47): an entry under the pointer shows applied in the timeline viewer.
    auto* livePreview = new EffectsLivePreview(ctx, m_timelineViewer, this);
    startuptrace::mark("EditPage: live preview");
    connect(m_effects, &EffectsLibraryPanel::livePreviewRequested, livePreview,
        &EffectsLivePreview::hover);
    connect(
        m_effects, &EffectsLibraryPanel::livePreviewEnded, livePreview, &EffectsLivePreview::stop);
    // The Edit page's Mixer panel: the Audio page's mixer strips (own controller and meter
    // ballistics; automation Write passes run only from the Audio page).
    auto* mixerController = new MixerController(ctx, this);
    startuptrace::mark("EditPage: mixer controller");
    mixerController->setWritePassesEnabled(false);
    auto* meterModel = new MeterModel(this);
    meterModel->setEngine(ctx.playback);
    auto* mixerPanel = new MixerPanel(ctx, mixerController, meterModel);
    startuptrace::mark("EditPage: mixer panel");
    m_mixer = mixerPanel;
    // A clicked strip shows its track's effects in the Inspector (spec 133).
    connect(mixerPanel, &MixerPanel::stripSelected, this, [this](const MixTarget& target) {
        if (target.isTrack())
            m_inspector->showTrack(target.id);
    });
    connect(mixerPanel, &MixerPanel::effectOpenRequested, this,
        [this](const MixTarget& target, quint64 effectId) {
            setPanelVisible(PanelId::Inspector, true);
            m_inspector->inspectTrackEffect(target.id, effectId);
        });
    m_keyframes = new KeyframesPanel(ctx);
    startuptrace::mark("EditPage: keyframes panel");

    m_leftColumn = makeSplitter(Qt::Vertical);
    m_leftColumn->setObjectName(QStringLiteral("EditLeftColumn"));
    m_leftColumn->addWidget(m_mediaPool);
    m_leftColumn->addWidget(m_effects);
    m_leftColumn->addWidget(m_editIndex);
    m_leftColumn->addWidget(m_transcript);
    // Keyframes: its toggle sits on the left of the interface toolbar like Media Pool, Effects
    // and Edit Index, and it docks in their column (Resolve 20); it can also float.
    m_leftColumn->addWidget(m_keyframes);
    m_online = new OnlineResourcesPanel(ctx);
    m_leftColumn->addWidget(m_online);

    m_rightColumn = makeSplitter(Qt::Vertical);
    m_rightColumn->addWidget(m_inspector);
    m_rightColumn->addWidget(m_metadata);

    m_topRow = makeSplitter(Qt::Horizontal);
    m_topRow->addWidget(m_leftColumn);
    m_topRow->addWidget(m_sourceViewer);
    m_topRow->addWidget(m_timelineViewer);
    m_topRow->addWidget(m_rightColumn);
    m_topRow->setStretchFactor(1, 1);
    m_topRow->setStretchFactor(2, 1);
    m_topRow->setSizes({kLeftColumnWidth, kViewerWidth, kViewerWidth, kRightColumnWidth});
    // A drag by the user ends the automatic default widths (eventFilter()).
    connect(m_topRow, &QSplitter::splitterMoved, this, [this] { m_defaultWidths = false; });
    m_topRow->installEventFilter(this);

    m_bottomRow = makeSplitter(Qt::Horizontal);
    m_bottomRow->addWidget(m_timeline);
    m_bottomRow->addWidget(m_mixer);
    m_bottomRow->setStretchFactor(0, 1);
    m_bottomRow->setSizes({1920 - kMixerWidth, kMixerWidth});

    m_main = makeSplitter(Qt::Vertical);
    m_main->addWidget(m_topRow);
    m_main->addWidget(m_bottomRow);
    m_main->setStretchFactor(1, 1);
    m_main->setSizes({topRowHeight(), bottomRowHeight()});
    // The window often starts small and is maximised right after the first show: the extra
    // height went to the stretching timeline and left the viewers, the Effects library and the
    // Inspector short. Until the user drags the handle the rows keep the default proportions.
    connect(m_main, &QSplitter::splitterMoved, this, [this] { m_defaultHeights = false; });
    m_main->installEventFilter(this);
    startuptrace::mark("EditPage: splitters");

    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    // The page's outermost row: the main splitter alone, or with the Effects library at its left
    // for the full height of the page (updateColumns()).
    m_outer = makeSplitter(Qt::Horizontal);
    m_outer->addWidget(m_main);
    m_outer->setStretchFactor(0, 1);
    layout->addWidget(m_outer);
    m_viewerColumn = makeSplitter(Qt::Vertical);
    m_viewerColumn->setObjectName(QStringLiteral("EditViewerColumn"));
    m_viewerColumn->setParent(this);
    m_viewerColumn->hide();
    if (ctx.actions && ctx.actions->contains(QStringLiteral("view.expand_viewer")))
        m_timeline->addCornerAction(ctx.actions->action(QStringLiteral("view.expand_viewer")));

    m_panels = {
        {PanelId::MediaPool, m_mediaPool},
        {PanelId::Effects, m_effects},
        {PanelId::EditIndex, m_editIndex},
        {PanelId::Transcript, m_transcript},
        {PanelId::Mixer, m_mixer},
        {PanelId::Metadata, m_metadata},
        {PanelId::Inspector, m_inspector},
        {PanelId::Keyframes, m_keyframes},
        {PanelId::OnlineResources, m_online},
    };
    // Default visibility (first start): the media pool alone, like Resolve's Edit page; the
    // Inspector opens from the top bar or when a clip's effect / transition is clicked.
    for (PanelId id : {PanelId::Effects, PanelId::EditIndex, PanelId::Transcript, PanelId::Mixer,
             PanelId::Metadata, PanelId::Inspector, PanelId::Keyframes, PanelId::OnlineResources})
        m_panels.value(id)->hide();
    updateColumns();
    startuptrace::mark("EditPage: updateColumns");
    setupPopOuts();
    setupPanelSwitchers();

    m_transcript->setSourceViewer(m_sourceViewer);
    connect(m_transcript, &TranscriptPanel::showRequested, this,
        [this] { setPanelVisible(PanelId::Transcript, true); });
    // The metadata panel follows the media pool selection (one item or batch editing).
    m_metadata->attach(m_mediaPool);
    // Live Media Preview: the pointer over a thumbnail shows that clip in the source viewer.
    m_mediaPool->showLivePreviewIn(m_sourceViewer);
    // Double-click in the media pool: load the clip into the source viewer and make it the
    // target of the transport keys (Space, J/K/L, I/O act on it).
    connect(m_mediaPool, &MediaPoolPanel::openInSourceViewer, this, [this](const QString& id) {
        m_sourceViewer->setSourceMedia(id);
        showSourceInSingleViewer(true); // single mode: the viewer switches to the clip
        m_sourceViewer->activate();
        m_sourceViewer->setFocus();
    });
    // A timeline opened from the media pool shows in the timeline viewer (Resolve).
    connect(m_mediaPool, &MediaPoolPanel::timelineOpened, this, [this] {
        showSourceInSingleViewer(false);
        m_timelineViewer->activate();
    });
    // New timelines and compound clips go into the media pool's current bin (Resolve).
    m_timeline->controller()->setBinProvider([this] { return m_mediaPool->currentBin(); });
    m_timeline->controller()->setMediaSelectionProvider(
        [this] { return m_mediaPool->selectedMediaIds(); });
    // Multicam: angle clicks / number keys in the multicam viewer cut (or switch) the
    // multicam clip under the timeline playhead; Sync Based on In Points uses the source
    // viewer's marks.
    connect(m_sourceViewer, &ViewerPanel::multicamAngleChosen, m_timeline->controller(),
        &TimelineController::chooseMulticamAngle);
    m_mediaPool->setInPointProvider([this](const QString& mediaId) -> int64_t {
        const SourcePlayer* player = m_sourceViewer->sourcePlayer();
        return player ? player->markInUs(mediaId) : 0;
    });
    // F9 / F10 / F12 take the source viewer's clip and marked range.
    m_timeline->controller()->setSourceProvider([this]() -> std::optional<SourceSelection> {
        const std::optional<SourceRange> range = m_sourceViewer->sourceSelection();
        if (!range) {
            return std::nullopt;
        }
        SourceSelection selection {range->mediaId, range->inUs, range->outUs};
        // Unmarked source: Replace lines up the two playheads (spec 4.7).
        const SourcePlayer* player = m_sourceViewer->sourcePlayer();
        if (player && player->markIn() < 0 && player->engine())
            selection.playheadUs = player->media().startUs()
                + framesToUs(player->engine()->position(), player->fps());
        return selection;
    });
    // F (match frame): the source of the clip under the playhead, parked on the same frame,
    // with the part the timeline uses marked.
    m_timeline->controller()->setMatchFrameHandler(
        [this](const QString& mediaId, int64_t sourceUs, int64_t inUs, int64_t outUs) {
            m_sourceViewer->setSourceMedia(mediaId);
            showSourceInSingleViewer(true);
            if (SourcePlayer* player = m_sourceViewer->sourcePlayer()) {
                const Rational fps = player->fps();
                const int64_t first = player->media().startUs(); // a subclip
                player->setMarks(usToFrames(std::max<int64_t>(0, inUs - first), fps),
                    usToFrames(std::max<int64_t>(0, outUs - first), fps));
                player->engine()->seek(usToFrames(std::max<int64_t>(0, sourceUs - first), fps));
            }
            m_sourceViewer->activate();
        });
    // Q: switch the transport target between the source and the timeline viewer.
    if (m_ctx.actions && m_ctx.actions->contains(QStringLiteral("view.toggle_source_timeline"))) {
        connect(m_ctx.actions->action(QStringLiteral("view.toggle_source_timeline")),
            &QAction::triggered, this, [this] {
                if (!isVisible())
                    return;
                if (isSingleViewer()) {
                    // Single mode: Q swaps what the one viewer shows (spec 24.5).
                    showSourceInSingleViewer(!m_singleShowsSource);
                    ViewerPanel* shown = m_singleShowsSource && !m_sourceViewer->isHidden()
                        ? m_sourceViewer
                        : m_timelineViewer;
                    shown->activate();
                    shown->setFocus();
                    return;
                }
                ViewerPanel* next = ViewerPanel::activeViewer() == m_sourceViewer ? m_timelineViewer
                                                                                  : m_sourceViewer;
                next->activate();
                next->setFocus();
            });
    }
    // Alt+F (Find in Media Pool): reveals the source of the selected timeline clip (else the
    // top clip under the playhead) in the media pool, switching to its bin.
    if (m_ctx.actions && m_ctx.actions->contains(QStringLiteral("timeline.find_in_media_pool"))) {
        connect(m_ctx.actions->action(QStringLiteral("timeline.find_in_media_pool")),
            &QAction::triggered, this, [this] {
                if (isVisible())
                    findInMediaPool();
            });
    }
    // Double-click on a transition / click on an fx badge: show it in the Inspector.
    // A refused drop of an effect or transition says why in the status bar.
    connect(m_timeline->controller(), &TimelineController::editRefused, this,
        [this](const QString& reason) {
            if (auto* win = qobject_cast<QMainWindow*>(window()))
                win->statusBar()->showMessage(reason, 5000);
        });
    connect(m_timeline->timelineWidget(), &TimelineWidget::inspectRequested, this,
        [this](quint64 clipId, TimelineWidget::InspectTarget target) {
            setPanelVisible(PanelId::Inspector, true);
            m_inspector->inspect(clipId,
                target == TimelineWidget::InspectTarget::Transition ? InspectorPanel::TransitionTab
                                                                    : InspectorPanel::EffectsTab);
        });
    connect(m_timeline->timelineWidget(), &TimelineWidget::openTransitionInCompositingRequested,
        this, &EditPage::openTransitionInCompositingRequested);
    // Keyframes panel: float / dock, Follow Timeline, "Open in Keyframes Panel" from a lane.
    connect(m_keyframes, &KeyframesPanel::floatToggleRequested, this,
        [this] { setKeyframesFloating(!isKeyframesFloating()); });
    connect(m_keyframes, &KeyframesPanel::tearOffRequested, this, &EditPage::tearOffKeyframes);
    TimelineWidget* timelineWidget = m_timeline->timelineWidget();
    connect(timelineWidget, &TimelineWidget::viewChanged, m_keyframes, [this, timelineWidget] {
        const auto [first, last] = timelineWidget->visibleFrameRange();
        m_keyframes->setTimelineView(first, last);
    });
    connect(timelineWidget->keyframeLanes(), &KeyframeLanes::openInPanelRequested, this,
        [this](quint64 clipId, bool curves) {
            if (!m_ctx.selection->isSelected(clipId))
                m_ctx.selection->selectClip(clipId);
            m_keyframes->setView(
                curves ? KeyframesPanel::View::Curves : KeyframesPanel::View::Keyframes);
            setPanelVisible(PanelId::Keyframes, true);
        });
    connect(timelineWidget->keyframeLanes(), &KeyframeLanes::editorOpenedByUser, m_keyframes,
        [this](bool curves) {
            m_keyframes->setView(
                curves ? KeyframesPanel::View::Curves : KeyframesPanel::View::Keyframes);
        });
    // Spec 15.22: flips the view; a hidden panel just opens, in the view it had.
    if (m_ctx.actions) {
        if (QAction* a = m_ctx.actions->action(QStringLiteral("view.keyframes_panel_toggle_view")))
            connect(a, &QAction::triggered, this, [this] {
                if (isPanelVisible(PanelId::Keyframes))
                    m_keyframes->setView(m_keyframes->view() == KeyframesPanel::View::Curves
                            ? KeyframesPanel::View::Keyframes
                            : KeyframesPanel::View::Curves);
                else
                    setPanelVisible(PanelId::Keyframes, true);
            });
    }

    // Focus in the timeline makes the program viewer the transport target (ViewerTransport);
    // in single viewer mode the one viewer follows the active one, like Resolve.
    m_timeline->setProperty("kkProgramFocus", true);
    connect(m_timelineViewer, &ViewerPanel::activated, this,
        [this] { showSourceInSingleViewer(false); });
    // A click in the timeline (ruler, clip, track, timeline tab) or focus moving into it brings
    // the timeline to the one viewer, also when the timeline viewer is hidden (then the focus
    // tracking of ViewerTransport finds no visible timeline viewer to activate).
    qApp->installEventFilter(this);
    connect(qApp, &QApplication::focusChanged, this, [this](QWidget*, QWidget* now) {
        if (now && m_timeline->isAncestorOf(now))
            followTimelineInSingleViewer();
    });

    // Viewer mode button at the right end of both viewer headers (alpha.2 feedback #5).
    for (ViewerPanel* viewer : {m_sourceViewer, m_timelineViewer}) {
        auto* button = new QToolButton;
        button->setObjectName(QStringLiteral("ViewerModeButton"));
        button->setAutoRaise(true);
        button->setFocusPolicy(Qt::NoFocus);
        button->setIconSize(QSize(metrics::kToolIconSize, metrics::kToolIconSize));
        connect(button, &QToolButton::clicked, this, [this] {
            if (QAction* a = singleViewerAction())
                a->trigger(); // keeps the View menu entry in step
            else
                setSingleViewer(!isSingleViewer());
        });
        viewer->addTitleBarWidget(button);
        m_viewerModeButtons.append(button);
    }
    if (m_ctx.actions) {
        connect(m_ctx.actions, &ActionRegistry::shortcutsChanged, this, [this](const QString& id) {
            if (id == QLatin1String("view.single_viewer"))
                updateViewerModeButtons();
        });
    }
    updateViewerModeButtons();
    startuptrace::mark("EditPage: viewer mode buttons");
    setupEditingAids();
    startuptrace::mark("EditPage: editing aids");
}

QAction* EditPage::singleViewerAction() const
{
    return m_ctx.actions && m_ctx.actions->contains(QStringLiteral("view.single_viewer"))
        ? m_ctx.actions->action(QStringLiteral("view.single_viewer"))
        : nullptr;
}

void EditPage::updateViewerModeButtons()
{
    QString keys;
    if (const QAction* a = singleViewerAction(); a && !a->shortcut().isEmpty())
        keys = QStringLiteral(" (%1)").arg(a->shortcut().toString(QKeySequence::NativeText));
    for (QToolButton* button : std::as_const(m_viewerModeButtons)) {
        // The icon shows the layout a click switches to.
        button->setIcon(kk::icon(
            m_singleViewer ? QStringLiteral("dual_viewer") : QStringLiteral("single_viewer")));
        button->setToolTip(m_singleViewer ? tr("Dual Viewer Mode: source and timeline side by "
                                               "side%1")
                                                .arg(keys)
                                          : tr("Single Viewer Mode: one viewer, switch between "
                                               "source and timeline with Q%1")
                                                .arg(keys));
        button->setAccessibleName(
            m_singleViewer ? tr("Dual Viewer Mode") : tr("Single Viewer Mode"));
    }
}

void EditPage::showSourceInSingleViewer(bool source)
{
    m_singleShowsSource = source;
    updateViewers();
}

void EditPage::updateViewers()
{
    placeViewers(); // single mode: the source viewer joins the expanded column
    const bool hasClip = !m_sourceViewer->sourceMedia().isEmpty();
    const bool showSource = !m_singleViewer || (m_singleShowsSource && hasClip);
    const bool showTimeline = !m_singleViewer || !showSource;
    if (showSource == !m_sourceViewer->isHidden() && showTimeline == !m_timelineViewer->isHidden())
        return;
    if (m_viewerExpanded) {
        m_rowBeforeExpand.clear(); // made for other viewers
        m_sourceViewer->setVisible(showSource);
        m_timelineViewer->setVisible(showTimeline);
        updateColumns();
        if (m_defaultWidths && m_topRowLaidOut)
            applyDefaultWidths();
        if (showSource && !showTimeline && ViewerPanel::activeViewer() == m_timelineViewer)
            m_sourceViewer->activate();
        return;
    }
    // Before the first layout (a stored single viewer mode restored at start-up) the sizes are
    // not known yet: only the visibility changes, and the side columns get their stored or
    // default widths when the row is laid out.
    if (!m_topRowLaidOut || PopOut::floating(m_sourceViewer)
        || PopOut::floating(m_timelineViewer)) {
        m_sourceViewer->setVisible(showSource);
        m_timelineViewer->setVisible(showTimeline);
        return;
    }
    // Keep the width the viewers had together and the side columns: one viewer gets all of
    // it, two share it as they did before single mode.
    QList<int> sizes = m_topRow->sizes();
    const int source = m_topRow->indexOf(m_sourceViewer);
    const int program = m_topRow->indexOf(m_timelineViewer);
    const bool bothShown = !m_sourceViewer->isHidden() && !m_timelineViewer->isHidden();
    const int space = (m_sourceViewer->isHidden() ? 0 : sizes[source])
        + (m_timelineViewer->isHidden() ? 0 : sizes[program]);
    if (bothShown && space > 0)
        m_sourceViewerShare = double(sizes[source]) / space;
    m_sourceViewer->setVisible(showSource);
    m_timelineViewer->setVisible(showTimeline);
    if (space > 0) {
        sizes[source] = showSource
            ? (showTimeline ? int(std::lround(space * m_sourceViewerShare)) : space)
            : 0;
        sizes[program] = showTimeline ? space - sizes[source] : 0;
        PanelSplitter::setOpenSizes(m_topRow, sizes);
    }
    if (showSource && !showTimeline && ViewerPanel::activeViewer() == m_timelineViewer)
        m_sourceViewer->activate();
}

void EditPage::showEvent(QShowEvent* event)
{
    Page::showEvent(event);
    if (!m_proportionsApplied) {
        m_proportionsApplied = true;
        if (m_defaultWidths)
            applyDefaultWidths();
        if (!m_heightsRestored)
            applyDefaultHeights();
    }
    if (m_viewerNeedsWidth)
        applyViewerWidth();
}

void EditPage::applyDefaultWidths()
{
    const int width = m_topRow->width();
    if (width <= 0)
        return;
    static_cast<PanelSplitter*>(m_topRow)->fitPanels(); // the minimums still belong to the old width
    // With the viewer expanded the columns keep the widths they have on the whole page.
    const int page = m_viewerExpanded ? std::max(width, m_outer->width()) : width;
    const auto scaled
        = [page](int reference) { return int(qint64(reference) * page / kReferenceWidth); };
    // The left column is wider while the docked Keyframes panel is in it (curve editor room).
    const bool keyframesDocked = !PopOut::floating(m_keyframes) && m_keyframesShown;
    int left = scaled(keyframesDocked ? kKeyframesMinColumnWidth : kLeftColumnWidth);
    int right = scaled(kRightColumnWidth);
    // Room for two viewers at their minimum width, in single mode too: the side columns have
    // the same width in both viewer modes (spec 24.23).
    const bool leftInRow = m_topRow->indexOf(m_leftColumn) >= 0; // not when full height
    const bool rightInRow = m_topRow->indexOf(m_rightColumn) >= 0;
    if (!leftInRow)
        left = 0;
    if (!rightInRow)
        right = 0;
    const int sides
        = (m_leftColumn->isHidden() ? 0 : left) + (m_rightColumn->isHidden() ? 0 : right);
    const int excess
        = sides + (m_viewerExpanded ? kTwoViewersMinWidth / 2 : kTwoViewersMinWidth) - width;
    if (excess > 0 && sides > 0) {
        // In a small window the media pool must still show whole thumbnails; the viewers' tool rows
        // close up and drop items there (ViewerPanel::fitMarksLabel()).
        const int floor = m_leftColumn->isHidden() ? 0 : std::min(left, kLeftColumnMinDefault);
        left = std::max(floor, left - int(qint64(left) * excess / sides));
        right = std::max(0, right - int(qint64(right) * excess / sides));
    }
    // The viewers share the rest; a hidden viewer (single viewer mode) gets nothing.
    const int sourceIndex = m_topRow->indexOf(PopOut::slot(m_sourceViewer));
    const int programIndex = m_topRow->indexOf(PopOut::slot(m_timelineViewer));
    const bool source = sourceIndex >= 0 && !PopOut::gone(m_sourceViewer);
    const bool program = programIndex >= 0 && !PopOut::gone(m_timelineViewer);
    const int viewers = std::max(0, width - left - right);
    const int sourceWidth = source ? (program ? viewers / 2 : viewers) : 0;
    const int programWidth = program ? viewers - sourceWidth : 0;
    QList<int> sizes(m_topRow->count(), 0);
    if (leftInRow)
        sizes[m_topRow->indexOf(m_leftColumn)] = left;
    if (sourceIndex >= 0)
        sizes[sourceIndex] = sourceWidth;
    if (programIndex >= 0)
        sizes[programIndex] = programWidth;
    if (rightInRow)
        sizes[m_topRow->indexOf(m_rightColumn)] = right;
    m_topRow->setSizes(sizes);
}

void EditPage::applyDefaultHeights(bool mixerToo)
{
    const int height = m_main->height();
    if (height <= 0)
        return;
    const int top = int(qint64(topRowHeight()) * height / (topRowHeight() + bottomRowHeight()));
    m_main->setSizes({top, height - top});
    if (mixerToo && !mixerInRightColumn())
        m_bottomRow->setSizes({m_bottomRow->width() - kMixerWidth, kMixerWidth});
}

void EditPage::setPanelVisible(PanelId id, bool visible)
{
    if (id == PanelId::Keyframes) {
        if (visible == m_keyframesShown)
            return;
        showKeyframes(visible);
        emit panelVisibilityChanged(id, visible);
        return;
    }
    QWidget* panel = m_panels.value(id);
    if (!panel || panel->isHidden() == !visible)
        return;
    panel->setVisible(visible);
    if (m_viewerExpanded)
        m_rowBeforeExpand.clear(); // sized for other panels
    // With the right column at full height the Mixer opens inside it, like the Inspector (#69).
    if (id == PanelId::Mixer && visible && m_rightFullHeight && !mixerInRightColumn()) {
        placeMixer(true);
        m_mixerAutoPlaced = true;
    }
    // A Mixer that was switched into the right column goes back beside the timeline when it
    // closes, so the Mixer button of the interface bar opens it there again.
    if (id == PanelId::Mixer && !visible && mixerInRightColumn())
        placeMixer(false);
    updateColumns();
    // The search, the filters and a row of results need some height: below the Media Pool the panel
    // would open with little more than its search field.
    if (id == PanelId::OnlineResources && visible && !PopOut::floating(m_online)) {
        QList<int> sizes = m_leftColumn->sizes();
        const int index = m_leftColumn->indexOf(m_online);
        const auto largest = std::max_element(sizes.begin(), sizes.end());
        if (index >= 0 && largest != sizes.end() && sizes[index] > 0 && sizes[index] < 260
            && sizes[index] < *largest) {
            const int both = sizes[index] + *largest;
            *largest = both * 2 / 5;
            sizes[index] = both - *largest;
            PanelSplitter::setOpenSizes(m_leftColumn, sizes);
        }
    }
    if (id == PanelId::Mixer && visible && !mixerInRightColumn() && m_mixerNeedsWidth
        && m_bottomRow->width() > kMixerWidth) {
        m_mixerNeedsWidth = false; // it came back from the right column: the default width again
        m_bottomRow->setSizes({m_bottomRow->width() - kMixerWidth, kMixerWidth});
    }
    emit panelVisibilityChanged(id, visible);
}

bool EditPage::isPanelVisible(PanelId id) const
{
    if (id == PanelId::Keyframes)
        return m_keyframesShown;
    const QWidget* panel = m_panels.value(id);
    return panel && !panel->isHidden();
}

bool EditPage::findInMediaPool()
{
    const TimelineData& data = m_ctx.project->timeline()->data();
    const ClipData* clip = nullptr;
    for (const quint64 id : m_ctx.selection->clips()) {
        clip = editops::clipById(data, id);
        if (clip && (clip->kind == ClipKind::Media || clip->kind == ClipKind::Nested))
            break;
        clip = nullptr;
    }
    const int64_t playhead = m_ctx.project->timeline()->playhead();
    for (auto t = data.videoTracks.crbegin(); !clip && t != data.videoTracks.crend(); ++t)
        clip = t->clipAt(playhead);
    for (auto t = data.audioTracks.cbegin(); !clip && t != data.audioTracks.cend(); ++t)
        clip = t->clipAt(playhead);
    if (!clip)
        return false;
    const QString id = usage::itemIdOf(*clip, m_ctx.project->mediaPool()->state());
    if (id.isEmpty())
        return false;
    if (m_mediaPool->isHidden())
        setPanelVisible(PanelId::MediaPool, true);
    return m_mediaPool->selectMedia(id);
}

QList<PanelId> EditPage::switchGroup(PanelId id)
{
    switch (id) {
    case PanelId::MediaPool:
    case PanelId::Effects:
    case PanelId::EditIndex:
    case PanelId::Transcript:
    case PanelId::Keyframes:
    case PanelId::OnlineResources:
        return {PanelId::MediaPool, PanelId::Effects, PanelId::EditIndex, PanelId::Transcript,
            PanelId::Keyframes, PanelId::OnlineResources};
    case PanelId::Inspector:
    case PanelId::Metadata:
    case PanelId::Mixer:
        return {PanelId::Inspector, PanelId::Metadata, PanelId::Mixer};
    default:
        return {};
    }
}

QSplitter* EditPage::columnOf(PanelId id) const
{
    switch (id) {
    case PanelId::MediaPool:
    case PanelId::Effects:
    case PanelId::EditIndex:
    case PanelId::Transcript:
    case PanelId::Keyframes:
    case PanelId::OnlineResources:
        return m_leftColumn;
    case PanelId::Inspector:
    case PanelId::Metadata:
    case PanelId::Mixer:
        return m_rightColumn;
    default:
        return nullptr;
    }
}

QStringList EditPage::columnOrder(bool left) const
{
    const QSplitter* column = left ? m_leftColumn : m_rightColumn;
    QStringList order;
    for (int i = 0; i < column->count(); ++i)
        for (auto it = m_panels.cbegin(); it != m_panels.cend(); ++it)
            if (it.value() == PopOut::panelIn(column->widget(i)))
                order << panelIdToString(it.key());
    return order;
}

void EditPage::setupPanelSwitchers()
{
    m_defaultLeftOrder = columnOrder(true);
    m_defaultRightOrder = columnOrder(false);
    // Every panel of a group gets the title drop-down listing the group; the checked entry is the
    // panel itself, and a pick puts the chosen one in its place.
    for (auto it = m_panels.cbegin(); it != m_panels.cend(); ++it) {
        const PanelId self = it.key();
        const QList<PanelId> group = switchGroup(self);
        auto* frame = qobject_cast<PanelFrame*>(it.value());
        if (group.isEmpty() || !frame)
            continue;
        // The Full Height switch of the column, in the title bar (the registered actions, so the
        // Workspace menu, the interface bar and every title bar show the same state).
        if (m_ctx.actions) {
            const bool left = columnOf(self) == m_leftColumn;
            const QString id = QLatin1String(
                left ? "view.left_column_full_height" : "view.right_column_full_height");
            if (m_ctx.actions->contains(id)) {
                QAction* action = m_ctx.actions->action(id);
                (left ? m_leftTitleAction : m_rightTitleAction) = action;
            }
        }
        frame->setTitleSwitcher([this, self, group](QMenu* menu) {
            for (PanelId id : group) {
                const auto* other = qobject_cast<const PanelFrame*>(m_panels.value(id));
                QAction* action = menu->addAction(other ? other->title() : panelIdToString(id));
                action->setObjectName(QStringLiteral("Switch_") + panelIdToString(id));
                action->setCheckable(true);
                action->setChecked(id == self);
                connect(action, &QAction::triggered, this, [this, self, id] { switchPanel(self, id); });
            }
        });
    }
    syncTitleFullHeightButtons();
}

void EditPage::syncTitleFullHeightButtons()
{
    // The interface toolbar has the Full Height switches (left of Media Pool, right of Mixer), so
    // the title bars repeat them only while that toolbar is hidden: then they are the only way
    // to reach them (#69).
    QAction* bar = m_ctx.actions && m_ctx.actions->contains(QStringLiteral("view.show_interface_toolbar"))
        ? m_ctx.actions->action(QStringLiteral("view.show_interface_toolbar"))
        : nullptr;
    const bool wanted = !(bar && bar->isChecked());
    for (auto it = m_panels.cbegin(); it != m_panels.cend(); ++it) {
        auto* frame = qobject_cast<PanelFrame*>(it.value());
        QAction* action = columnOf(it.key()) == m_leftColumn ? m_leftTitleAction : m_rightTitleAction;
        if (!frame || !action || switchGroup(it.key()).isEmpty())
            continue;
        const auto buttons = frame->titleBar()->findChildren<QToolButton*>(
            QStringLiteral("PanelFullHeightButton"), Qt::FindDirectChildrenOnly);
        if (wanted && buttons.isEmpty()) {
            QToolButton* button = frame->addTitleBarAction(action);
            button->setObjectName(QStringLiteral("PanelFullHeightButton"));
        } else if (!wanted) {
            for (QToolButton* b : buttons)
                b->deleteLater();
        }
    }
}

void EditPage::applyColumnOrder(QSplitter* column, const QStringList& order)
{
    // The stored order first (unknown names are skipped), then whatever it did not mention.
    QList<QWidget*> widgets;
    for (const QString& name : order)
        for (auto it = m_panels.cbegin(); it != m_panels.cend(); ++it)
            if (panelIdToString(it.key()) == name && column->indexOf(it.value()) >= 0
                && !widgets.contains(it.value()))
                widgets << it.value();
    for (int i = 0; i < column->count(); ++i)
        if (!widgets.contains(column->widget(i)))
            widgets << column->widget(i);
    for (int i = 0; i < widgets.size(); ++i)
        if (column->indexOf(widgets[i]) != i)
            column->insertWidget(i, widgets[i]);
}

bool EditPage::switchPanel(PanelId from, PanelId to)
{
    QSplitter* column = columnOf(from);
    if (from == to || !column || columnOf(to) != column)
        return false;
    // Floating panels dock first; the Mixer comes from beside the timeline.
    for (PanelId id : {from, to}) {
        if (PopOut* popOut = PopOut::of(m_panels.value(id)))
            popOut->setFloating(false);
    }
    if (to == PanelId::Mixer && !mixerInRightColumn())
        placeMixer(true);
    QWidget* fromWidget = m_panels.value(from);
    QWidget* toWidget = m_panels.value(to);
    const int fromIndex = column->indexOf(fromWidget);
    const int toIndex = column->indexOf(toWidget);
    if (fromIndex < 0 || toIndex < 0)
        return false;
    // The two swap places; the slot keeps its size, so the new panel is as tall (or wide) as the
    // old one was. Then @p to opens and @p from closes (the interface bar toggles follow).
    const QList<int> sizes = column->sizes();
    QList<QWidget*> widgets;
    for (int i = 0; i < column->count(); ++i)
        widgets << column->widget(i);
    widgets.swapItemsAt(fromIndex, toIndex);
    for (int i = 0; i < widgets.size(); ++i)
        if (column->indexOf(widgets[i]) != i)
            column->insertWidget(i, widgets[i]);
    setPanelVisible(to, true);
    setPanelVisible(from, false);
    if (sizes.size() == column->count() && m_topRowLaidOut)
        PanelSplitter::setOpenSizes(column, sizes);
    return true;
}

bool EditPage::leftColumnFullHeight() const
{
    return m_leftColumn->parentWidget() == m_outer;
}

bool EditPage::rightColumnFullHeight() const
{
    return m_rightColumn->parentWidget() == m_outer;
}

bool EditPage::mixerInRightColumn() const
{
    return PopOut::slot(m_mixer)->parentWidget() == m_rightColumn;
}

void EditPage::setLeftColumnFullHeight(bool full)
{
    if (full == m_leftFullHeight)
        return;
    m_leftFullHeight = full;
    Q_EMIT leftColumnFullHeightChanged(full);
    if (m_fullHeightAction && m_fullHeightAction->isChecked() != full)
        m_fullHeightAction->setChecked(full);
    if (m_leftTitleAction && m_leftTitleAction->isChecked() != full)
        m_leftTitleAction->setChecked(full);
    updateColumns();
}

void EditPage::setRightColumnFullHeight(bool full)
{
    if (full == m_rightFullHeight)
        return;
    m_rightFullHeight = full;
    // An open Mixer follows the column in and, if it was brought in by this switch, back out.
    if (full && !PopOut::gone(m_mixer) && !mixerInRightColumn()) {
        placeMixer(true);
        m_mixerAutoPlaced = true;
    } else if (!full && m_mixerAutoPlaced && mixerInRightColumn()) {
        placeMixer(false);
    }
    if (!full)
        m_mixerAutoPlaced = false;
    Q_EMIT rightColumnFullHeightChanged(full);
    if (m_rightTitleAction && m_rightTitleAction->isChecked() != full)
        m_rightTitleAction->setChecked(full);
    updateColumns();
}

void EditPage::placeMixer(bool inRightColumn)
{
    if (inRightColumn == mixerInRightColumn() || PopOut::floating(m_mixer))
        return;
    if (inRightColumn) {
        m_rightColumn->addWidget(m_mixer);
    } else {
        m_bottomRow->insertWidget(1, m_mixer);
        m_mixerNeedsWidth = true;
    }
}

void EditPage::setViewerExpanded(bool expanded)
{
    if (expanded == m_viewerExpanded)
        return;
    m_viewerExpanded = expanded;
    if (expanded) {
        m_rowBeforeExpand = m_topRowLaidOut ? m_topRow->sizes() : QList<int>();
        m_outerBeforeExpand = m_outer->sizes();
        m_outer->insertWidget(m_outer->indexOf(m_main) + 1, m_viewerColumn);
        m_outer->setStretchFactor(m_outer->indexOf(m_viewerColumn), 0);
        m_viewerColumn->show();
        placeViewers();
        updateColumns();
        m_viewerNeedsWidth = true;
        applyViewerWidth();
    } else {
        placeViewers();
        m_viewerNeedsWidth = false;
        m_viewerColumn->hide();
        m_viewerColumn->setParent(this); // out of m_outer, whose saved states do not count it
        m_topRow->show();
        updateColumns();
        if (m_outerBeforeExpand.size() == m_outer->count())
            PanelSplitter::setOpenSizes(m_outer, m_outerBeforeExpand);
        if (m_topRowLaidOut) {
            if (m_rowBeforeExpand.size() == m_topRow->count())
                PanelSplitter::setOpenSizes(m_topRow, m_rowBeforeExpand);
            else
                applyDefaultWidths();
        }
    }
    Q_EMIT viewerExpandedChanged(expanded);
}

void EditPage::placeViewers()
{
    // The slots move: a floating viewer's placeholder, so that it docks where it belongs now.
    QWidget* source = PopOut::slot(m_sourceViewer);
    QWidget* program = PopOut::slot(m_timelineViewer);
    const int first = m_topRow->indexOf(m_leftColumn) >= 0 ? 1 : 0;
    if (m_viewerExpanded && m_singleViewer) {
        if (source->parentWidget() != m_viewerColumn)
            m_viewerColumn->insertWidget(0, source);
    } else if (source->parentWidget() != m_topRow) {
        m_topRow->insertWidget(first, source);
    }
    if (m_viewerExpanded) {
        if (program->parentWidget() != m_viewerColumn)
            m_viewerColumn->addWidget(program);
    } else if (program->parentWidget() != m_topRow) {
        m_topRow->insertWidget(first + 1, program);
    }
}

void EditPage::applyViewerWidth()
{
    const int total = m_outer->width();
    const int index = m_outer->indexOf(m_viewerColumn);
    if (!isVisible() || index < 0 || total <= 0)
        return; // showEvent()
    m_viewerNeedsWidth = false;
    const TimelineData& data = m_ctx.project->timeline()->data();
    const double aspect = data.height > 0 ? double(data.width) / data.height : 16.0 / 9.0;
    const int picture = int(std::lround((m_outer->height() - kViewerChromeHeight) * aspect));
    const int most = total * kExpandedViewerMaxPercent / 100;
    const int width = std::clamp(picture, std::min(most, kExpandedViewerMinWidth), most);
    QList<int> sizes = m_outer->sizes();
    const int main = m_outer->indexOf(m_main);
    sizes[main] = std::max(0, sizes[main] + sizes[index] - width);
    sizes[index] = width;
    PanelSplitter::setOpenSizes(m_outer, sizes);
}

void EditPage::floatingChanged()
{
    updateColumns();
    if (m_viewerExpanded)
        m_viewerColumn->refresh(); // a viewer that docked back into the collapsed column
}

void EditPage::placeColumns()
{
    // Like Resolve (issues 55, 69, spec 262): the left column (Media Pool, Effects, Edit Index,
    // Keyframes) takes the whole height of the page, beside the viewers and the timeline, when the
    // toggle left of the Media Pool button is on; whichever of its panels are open then sit in it.
    // Off, the column is in the top row, above the timeline. Nothing else decides, in particular
    // not whether the Media Pool is open. The right column (Inspector, Metadata, Mixer) does the
    // same on the right (issue 40, spec 272).
    const int total = std::max(m_outer->width(), 1920);
    const int leftWidth = kLeftColumnWidth * total / kReferenceWidth;
    const int rightWidth = kRightColumnWidth * total / kReferenceWidth;
    bool moved = false;
    if (m_leftFullHeight != leftColumnFullHeight()) {
        moved = true;
        if (m_leftFullHeight) {
            m_outer->insertWidget(0, m_leftColumn);
            m_outer->setStretchFactor(m_outer->indexOf(m_leftColumn), 0);
        } else {
            m_topRow->insertWidget(0, m_leftColumn);
        }
        m_leftColumn->show();
    }
    if (m_rightFullHeight != rightColumnFullHeight()) {
        moved = true;
        if (m_rightFullHeight) {
            m_outer->addWidget(m_rightColumn);
            m_outer->setStretchFactor(m_outer->indexOf(m_rightColumn), 0);
        } else {
            m_topRow->addWidget(m_rightColumn);
        }
        m_rightColumn->show();
    }
    if (!moved)
        return;
    m_outerBeforeExpand.clear(); // sized for other columns
    m_rowBeforeExpand.clear();
    m_outer->setStretchFactor(m_outer->indexOf(m_main), 1);
    QList<int> sizes(m_outer->count(), 0);
    int rest = total;
    for (int i = 0; i < m_outer->count(); ++i) {
        QWidget* w = m_outer->widget(i);
        sizes[i] = w == m_leftColumn   ? leftWidth
            : w == m_rightColumn       ? rightWidth
            : w == m_viewerColumn      ? std::max(w->width(), kExpandedViewerMinWidth)
                                       : 0;
        rest -= sizes[i];
    }
    sizes[m_outer->indexOf(m_main)] = rest;
    m_outer->setSizes(sizes);
    if (m_defaultWidths && m_topRowLaidOut)
        applyDefaultWidths();
}

void EditPage::updateColumns()
{
    // A column without visible panels would leave an empty strip: hide the column itself.
    auto anyVisible = [](std::initializer_list<QWidget*> panels) {
        return std::any_of(
            panels.begin(), panels.end(), [](QWidget* w) { return !PopOut::gone(w); });
    };
    placeColumns();
    const bool keyframesDocked = !PopOut::floating(m_keyframes) && m_keyframesShown;
    m_leftColumn->setVisible(keyframesDocked
        || anyVisible({m_mediaPool, m_editIndex, m_transcript, m_online}) || !PopOut::gone(m_effects));
    m_rightColumn->setVisible(anyVisible({m_inspector, m_metadata})
        || (mixerInRightColumn() && !PopOut::gone(m_mixer)));
    if (m_viewerExpanded) {
        const auto shown = [this](QWidget* viewer) {
            return PopOut::slot(viewer)->parentWidget() == m_viewerColumn && !PopOut::gone(viewer);
        };
        m_viewerColumn->setVisible(shown(m_sourceViewer) || shown(m_timelineViewer));
        // Single viewer mode can leave nothing above the timeline: it gets the whole height.
        const bool source = PopOut::slot(m_sourceViewer)->parentWidget() == m_topRow
            && !PopOut::gone(m_sourceViewer);
        m_topRow->setVisible(source
            || (m_topRow->indexOf(m_leftColumn) >= 0 && !m_leftColumn->isHidden())
            || (m_topRow->indexOf(m_rightColumn) >= 0 && !m_rightColumn->isHidden()));
    } else {
        m_viewerColumn->hide(); // docking a viewer back may have shown it again (PopOut)
    }
}

// ---- Keyframes panel ----

void EditPage::showKeyframes(bool visible)
{
    m_keyframesShown = visible;
    m_keyframes->setVisible(visible); // floating: its window follows
    updateColumns();
    if (PopOut::floating(m_keyframes)) {
        if (visible && keyframesWindow()->isVisible()) {
            keyframesWindow()->raise();
            keyframesWindow()->activateWindow();
        }
    } else if (visible) {
        ensureKeyframesHeight();
    }
}

void EditPage::ensureKeyframesHeight()
{
    // Not before the first layout (a docked panel restored at start-up): the sizes are not known
    // yet, and the stored left column already has the panel's height.
    if (!m_topRowLaidOut)
        return;
    // Docked in the left column: it takes a good part of the column's height from the other
    // visible panels there (each keeps a usable minimum) ...
    QList<int> sizes = m_leftColumn->sizes();
    const int index = m_leftColumn->indexOf(m_keyframes);
    if (index >= 0 && sizes.size() == m_leftColumn->count()
        && sizes[index] < kKeyframesMinDockHeight) {
        int total = 0;
        int spare = 0;
        for (int i = 0; i < sizes.size(); ++i) {
            total += sizes[i];
            if (i != index && !m_leftColumn->widget(i)->isHidden())
                spare += std::max(0, sizes[i] - kMinColumnPanelHeight);
        }
        const int want = std::max(kKeyframesMinDockHeight, int(total * kKeyframesDockShare));
        const int give = std::min(want - sizes[index], spare);
        if (give > 0) {
            int left = give;
            for (int i = 0; i < sizes.size() && left > 0; ++i) {
                if (i == index || m_leftColumn->widget(i)->isHidden())
                    continue;
                const int own = std::max(0, sizes[i] - kMinColumnPanelHeight);
                const int take = std::min(left, int(qint64(give) * own / spare) + 1);
                sizes[i] -= take;
                left -= take;
            }
            sizes[index] += give - left;
            PanelSplitter::setOpenSizes(m_leftColumn, sizes);
        }
    }
    // ... and the column gets wide enough for its curve editor (taken from the viewers).
    QList<int> row = m_topRow->sizes();
    const int col = m_topRow->indexOf(m_leftColumn);
    const int width = m_topRow->width();
    const int minWidth = int(qint64(kKeyframesMinColumnWidth) * width / kReferenceWidth);
    if (col < 0 || width <= 0 || row[col] >= minWidth)
        return;
    int need = minWidth - row[col];
    for (QWidget* viewer : {m_sourceViewer, m_timelineViewer}) {
        const int i = m_topRow->indexOf(viewer);
        if (i < 0 || viewer->isHidden() || need <= 0)
            continue;
        const int take = std::min(need, std::max(0, row[i] - 200));
        row[i] -= take;
        row[col] += take;
        need -= take;
    }
    PanelSplitter::setOpenSizes(m_topRow, row);
}

QWidget* EditPage::keyframesWindow() const
{
    return popOut(QStringLiteral("keyframes"))->window();
}

bool EditPage::isKeyframesFloating() const
{
    return PopOut::floating(m_keyframes);
}

void EditPage::setupPopOuts()
{
    const auto add = [this](const char* key, QWidget* panel, const QString& title, bool own = false) {
        return addPopOut(QLatin1String(key), panel, title, m_ctx.actions, own);
    };
    add("mediaPool", m_mediaPool, tr("Media Pool"));
    add("effects", m_effects, tr("Effects"));
    add("editIndex", m_editIndex, tr("Edit Index"));
    add("transcript", m_transcript, tr("Transcript"));
    add("onlineResources", m_online, tr("Online Resources"));
    add("sourceViewer", m_sourceViewer, tr("Source Viewer"));
    add("timelineViewer", m_timelineViewer, tr("Timeline Viewer"));
    add("inspector", m_inspector, tr("Inspector"));
    add("metadata", m_metadata, tr("Metadata"));
    add("mixer", m_mixer, tr("Mixer"));
    add("timeline", m_timeline, tr("Timeline"));
    PopOut* keyframes = add("keyframes", m_keyframes, tr("Keyframes"), true);
    keyframes->setWindowName(QStringLiteral("KeyframesWindow"));
    keyframes->setFloatSize(kKeyframesWindowSize);
    connect(keyframes, &PopOut::floatingChanged, this, [this](bool floating) {
        m_keyframes->setFloating(floating);
        if (!floating && m_keyframesShown)
            ensureKeyframesHeight();
    });
}

void EditPage::setKeyframesFloating(bool floating)
{
    popOut(QStringLiteral("keyframes"))->setFloating(floating);
}

void EditPage::tearOffKeyframes()
{
    if (isKeyframesFloating())
        return;
    // X11 lets a client place its window: put the header under the pointer. On Wayland the
    // compositor places it (the move is ignored there) and the interactive move below makes it
    // follow the pointer.
    const QPoint pointer = QCursor::pos();
    setKeyframesFloating(true);
    QWidget* window = keyframesWindow();
    if (!window)
        return;
    window->move(pointer - QPoint(window->width() / 2, kTearOffGrabY));
    // Hand the still-pressed drag over to the window manager once the new window is mapped:
    // xdg_toplevel.move / _NET_WM_MOVERESIZE with the press serial. The compositor accepts it
    // while the button is held (KWin checks the seat's implicit grab, not the surface); if it
    // refuses, the window simply stays where it opened.
    auto attempts = std::make_shared<int>(0);
    auto tryMove = std::make_shared<std::function<void()>>();
    *tryMove = [this, attempts, tryMove] {
        if (!isKeyframesFloating() || !(QGuiApplication::mouseButtons() & Qt::LeftButton))
            return;
        QWindow* handle = keyframesWindow()->windowHandle();
        if (handle && handle->isExposed()) {
            handle->startSystemMove();
            return;
        }
        if (++*attempts < kTearOffMoveAttempts)
            QTimer::singleShot(kTearOffMoveRetryMs, this, *tryMove);
    };
    QTimer::singleShot(0, this, *tryMove);
}

void EditPage::followTimelineInSingleViewer()
{
    if (!m_singleViewer || !isVisible() || !singleViewerShowsSource())
        return;
    showSourceInSingleViewer(false);
    m_timelineViewer->activate();
}

bool EditPage::eventFilter(QObject* watched, QEvent* event)
{
    if (event->type() == QEvent::MouseButtonPress && m_singleViewer && watched->isWidgetType()) {
        auto* w = static_cast<QWidget*>(watched);
        // The timeline, and the panels that move its playhead (a click in the Edit Index, a
        // scrub in the Keyframes panel), bring the timeline to the one viewer.
        const auto inside
            = [w](const QWidget* panel) { return panel && (w == panel || panel->isAncestorOf(w)); };
        if (inside(m_timeline) || inside(m_editIndex) || inside(m_keyframes)
            || (inside(m_transcript) && m_transcript->mode() == TranscriptPanel::Mode::Timeline))
            followTimelineInSingleViewer();
    }
    // Until the user drags a column splitter, keep the default column proportions at every
    // size (the window often starts small and is maximised right after the first show). Done
    // when the top row receives its new size, before QSplitter::resizeEvent() lays it out:
    // then the row is laid out once per resize step, at the default widths (QSplitter's own
    // pass finds every child at its size already). Re-applying from EditPage::resizeEvent()
    // laid every panel of the row out twice per live-resize step (test_resizebench sweep).
    if (watched == m_main && event->type() == QEvent::Resize && m_defaultHeights
        && m_proportionsApplied && !m_heightsRestored)
        applyDefaultHeights(false);
    if (watched == m_topRow && event->type() == QEvent::Resize) {
        if (m_defaultWidths && m_proportionsApplied)
            applyDefaultWidths();
        // QSplitter::resizeEvent() lays the row out right after this.
        if (static_cast<QResizeEvent*>(event)->size().width() > 0)
            m_topRowLaidOut = true;
    }
    return Page::eventFilter(watched, event);
}

void EditPage::setSingleViewer(bool single)
{
    if (single == m_singleViewer)
        return;
    m_singleViewer = single;
    // Entering single mode shows the viewer that was in use (the source one when it was the
    // transport target and has a clip).
    if (single)
        m_singleShowsSource = ViewerPanel::activeViewer() == m_sourceViewer;
    updateViewers();
    if (m_viewerExpanded)
        updateColumns();
    updateViewerModeButtons();
    emit singleViewerChanged(single);
}

bool EditPage::singleViewerShowsSource() const
{
    return m_singleViewer && !m_sourceViewer->isHidden();
}

bool EditPage::isSingleViewer() const
{
    return m_singleViewer;
}

void EditPage::saveLayout(QSettings& settings) const
{
    settings.setValue(QStringLiteral("layoutVersion"), kLayoutVersion);
    settings.setValue(QStringLiteral("panelUiVersion"), kPanelUiVersion);
    settings.setValue(QStringLiteral("main"), m_main->saveState());
    settings.setValue(QStringLiteral("leftColumnFullHeight"), m_leftFullHeight);
    settings.setValue(QStringLiteral("rightColumnFullHeight"), m_rightFullHeight);
    settings.setValue(QStringLiteral("viewerExpanded"), m_viewerExpanded);
    if (leftColumnFullHeight() || rightColumnFullHeight() || m_viewerExpanded)
        settings.setValue(QStringLiteral("effectsColumn"), m_outer->saveState());
    settings.setValue(QStringLiteral("topRow"), m_topRow->saveState());
    settings.setValue(QStringLiteral("columnsDragged"), !m_defaultWidths);
    settings.setValue(QStringLiteral("bottomRow"), m_bottomRow->saveState());
    // Which panel sits in which slot of the two columns (title drop-downs, spec 267).
    settings.setValue(QStringLiteral("slots/left"), columnOrder(true));
    settings.setValue(QStringLiteral("slots/right"), columnOrder(false));
    settings.setValue(QStringLiteral("leftColumn"), m_leftColumn->saveState());
    settings.setValue(QStringLiteral("rightColumn"), m_rightColumn->saveState());
    settings.setValue(QStringLiteral("singleViewer"), isSingleViewer());
    double sourceShare = m_sourceViewerShare;
    if (m_topRowLaidOut && !m_viewerExpanded && !PopOut::gone(m_sourceViewer)
        && !PopOut::gone(m_timelineViewer)) {
        const QList<int> sizes = m_topRow->sizes();
        const int source = sizes[m_topRow->indexOf(m_sourceViewer)];
        const int program = sizes[m_topRow->indexOf(m_timelineViewer)];
        if (source + program > 0)
            sourceShare = double(source) / (source + program);
    }
    settings.setValue(QStringLiteral("sourceViewerShare"), sourceShare);
    m_mediaPool->saveSplitterSizes(settings, QStringLiteral("mediaPoolPanel/"));
    m_effects->saveSplitterSizes(settings, QStringLiteral("effectsPanel/"));
    m_keyframes->saveState(settings, QStringLiteral("keyframes/"));
    settings.setValue(QStringLiteral("inspectorTab"), int(m_inspector->currentTab()));
    for (PanelId id : kAllPanels)
        settings.setValue(QStringLiteral("visible/") + panelIdToString(id), isPanelVisible(id));
}

void EditPage::restoreLayout(const QSettings& settings)
{
    // Splitter sizes stored by an older layout version are ignored (kLayoutVersion): the
    // column widths of versions before 4, the row heights and the left column of versions
    // before 3 (kRowsLayoutVersion). The page then starts with the default proportions for
    // them; panel visibility below is restored either way.
    const bool stored = settings.contains(QStringLiteral("main"));
    const int version = settings.value(QStringLiteral("layoutVersion"), 1).toInt();
    m_heightsRestored = stored && version >= kRowsLayoutVersion;
    m_defaultHeights = !m_heightsRestored;
    // Column widths nobody dragged stay the proportional defaults after a restart too.
    m_defaultWidths = !(stored && version >= kLayoutVersion
        && settings.value(QStringLiteral("columnsDragged"), false).toBool());
    // A layout from before the panel title drop-downs (no panelUiVersion, spec 272): its column
    // splitter states and dragged widths belong to the old arrangement and are not used, so the
    // columns start at their default proportions with the new panels in their slots. Everything
    // else of the layout (which panels are open, the timeline rows, single viewer, Keyframes) and
    // every other setting is kept; the next save writes the new version.
    const bool legacyPanels = stored && settings.value(QStringLiteral("panelUiVersion"), 0).toInt() < kPanelUiVersion;
    if (legacyPanels)
        m_defaultWidths = true;
    // The Mixer sits in the right column when it was switched in there; before the slot order.
    if (!legacyPanels
        && settings.value(QStringLiteral("slots/right")).toStringList().contains(panelIdToString(PanelId::Mixer))
        && settings.value(QStringLiteral("visible/") + panelIdToString(PanelId::Mixer), false).toBool())
        placeMixer(true);
    // Expand View (spec 365; older layouts: shrunk). The stored top row belongs to the widgets
    // it had then, so an expanded layout takes its shape before the splitter states.
    const bool expanded = settings.value(QStringLiteral("viewerExpanded"), false).toBool();
    if (expanded)
        setSingleViewer(settings.value(QStringLiteral("singleViewer"), false).toBool());
    // The same for a column of full height, which is not in the top row: restored into a row that
    // still had it, every stored width went to the panel beside its own (issue 114).
    setLeftColumnFullHeight(settings.value(QStringLiteral("leftColumnFullHeight"), false).toBool());
    setRightColumnFullHeight(settings.value(QStringLiteral("rightColumnFullHeight"), false).toBool());
    setViewerExpanded(expanded);
    // The panel order first: the stored column states belong to it.
    if (settings.contains(QStringLiteral("slots/left")))
        applyColumnOrder(m_leftColumn, settings.value(QStringLiteral("slots/left")).toStringList());
    if (settings.contains(QStringLiteral("slots/right")))
        applyColumnOrder(m_rightColumn, settings.value(QStringLiteral("slots/right")).toStringList());
    if (m_heightsRestored) {
        m_main->restoreState(settings.value(QStringLiteral("main")).toByteArray());
        if (!legacyPanels)
            m_leftColumn->restoreState(settings.value(QStringLiteral("leftColumn")).toByteArray());
    }
    if (!m_defaultWidths)
        m_topRow->restoreState(settings.value(QStringLiteral("topRow")).toByteArray());
    m_bottomRow->restoreState(settings.value(QStringLiteral("bottomRow")).toByteArray());
    if (!legacyPanels)
        m_rightColumn->restoreState(settings.value(QStringLiteral("rightColumn")).toByteArray());
    m_sourceViewerShare = std::clamp(
        settings.value(QStringLiteral("sourceViewerShare"), 0.5).toDouble(), 0.05, 0.95);
    m_mediaPool->restoreSplitterSizes(settings, QStringLiteral("mediaPoolPanel/"));
    m_effects->restoreSplitterSizes(settings, QStringLiteral("effectsPanel/"));
    // Splitter states may carry visibility too; the explicit flags below win.
    for (PanelId id : kAllPanels) {
        const QString key = QStringLiteral("visible/") + panelIdToString(id);
        // Layouts before version 5 started with the Inspector open: that default changed once.
        if (id == PanelId::Inspector && version < 5)
            continue;
        if (settings.contains(key))
            setPanelVisible(id, settings.value(key).toBool());
    }
    updateColumns();
    if ((leftColumnFullHeight() || rightColumnFullHeight() || m_viewerExpanded) && !legacyPanels
        && settings.contains(QStringLiteral("effectsColumn"))) {
        m_outer->restoreState(settings.value(QStringLiteral("effectsColumn")).toByteArray());
        m_viewerNeedsWidth = false; // the stored width
    }
    setSingleViewer(settings.value(QStringLiteral("singleViewer"), false).toBool());
    m_keyframes->restoreState(settings, QStringLiteral("keyframes/"));
    m_inspector->restoreTab(settings.value(QStringLiteral("inspectorTab"), 0).toInt());
    // Layouts from before spec 320 stored the floating Keyframes panel here.
    if (!settings.contains(QStringLiteral("popout/keyframes/floating"))
        && settings.value(QStringLiteral("keyframes/floating"), false).toBool())
        setKeyframesFloating(true);
    // The splitter state may have changed the docked panel's visibility: the flag wins.
    showKeyframes(m_keyframesShown);
}

void EditPage::resetLayout()
{
    dockAll();
    setViewerExpanded(false);
    setSingleViewer(false);
    setLeftColumnFullHeight(false);
    setRightColumnFullHeight(false);
    placeMixer(false);
    applyColumnOrder(m_leftColumn, m_defaultLeftOrder); // before the splitters get their sizes
    applyColumnOrder(m_rightColumn, m_defaultRightOrder);
    Page::resetLayout(); // splitters and panels as built
    updateColumns();
    m_sourceViewerShare = 0.5;
    m_defaultWidths = true;
    m_defaultHeights = true;
    m_heightsRestored = false;
    m_proportionsApplied = false;
    if (isVisible()) {
        m_proportionsApplied = true;
        applyDefaultWidths();
        applyDefaultHeights();
    }
}

} // namespace kk
