// SPDX-License-Identifier: GPL-3.0-or-later
// AudioPage layout and wiring.
#include "app/pages/AudioPage.h"

#include "core/EffectRegistry.h"
#include "core/MixerOps.h"
#include "core/Project.h"
#include "core/Timeline.h"
#include "playback/PlaybackEngine.h"
#include "ui/audio/AudioTransportRow.h"
#include "ui/audio/SoundLibraryPanel.h"
#include "ui/audio/AutomationBar.h"
#include "ui/audio/AnalyzerPanel.h"
#include "ui/audio/LoudnessPanel.h"
#include "ui/audio/MeterModel.h"
#include "ui/audio/MixerController.h"
#include "ui/audio/MixerPanel.h"
#include "ui/common/PopOut.h"
#include "ui/common/ActionRegistry.h"
#include "ui/common/AppContext.h"
#include "ui/common/PanelInfo.h"
#include "ui/common/PanelSplitter.h"
#include "ui/common/SchemeColors.h"
#include "ui/common/StyleTokens.h"
#include "ui/effects/EffectsLibraryPanel.h"
#include "ui/inspector/InspectorPanel.h"
#include "ui/timeline/TimelineController.h"
#include "ui/timeline/TimelineLayout.h"
#include "ui/timeline/TimelineWidget.h"
#include "ui/viewer/ViewerPanel.h"

#include <QAction>
#include <QHideEvent>
#include <QSettings>
#include <QSplitter>
#include <QVBoxLayout>

namespace kk {

namespace {

// Default sizes for a 1920x1080 window (splitters scale them).
// Resolve 21 at 1920x1080: meters 56..255 (200 px, the viewer 355 px wide at the right edge),
// a 36 px transport row, then the timeline and the 272 px mixer panel that starts 51 px lower.
constexpr int kViewerWidth = 355;
constexpr int kMetersWidth = 900;
constexpr int kTopRowHeight = 199; ///< + the 3 px handle (line at y = 256) + the 36 px transport row
constexpr int kBottomRowHeight = 780;
constexpr int kTimelineWidth = 1648;
constexpr int kMixerWidth = 272;
// Without the Resolve look: the older arrangement (viewer, meters and analyzer in one row).
constexpr int kClassicViewerWidth = 420;
constexpr int kClassicMetersWidth = 1000;
constexpr int kClassicTopRowHeight = 250;
constexpr int kClassicBottomRowHeight = 710;
constexpr int kClassicTimelineWidth = 1080;
constexpr int kClassicMixerWidth = 840;
constexpr int kClassicAnalyzerWidth = 760;
constexpr double kClassicAudioRowScale = 2.0;
constexpr int kHeaderWidth = AudioTransportRow::kHeaderColumnWidth; ///< R21 Audio page: line at x = 230
constexpr int kMixerTopGap = 51; ///< empty strip above the mixer's title bar
constexpr int kPanelTitleHeight = 24;
constexpr int kAnalyzerWidth = 665;
const QSize kFloatingViewerSize(480, 300);
constexpr int kEffectsWidth = 320;
constexpr int kInspectorWidth = 380;
constexpr int kCentreWidth = 2300;

/// Page-only commands (enabled while the Audio page is shown).
constexpr const char* kPageActions[] = {"audio.float_viewer"};

QAction* registryAction(const AppContext& ctx, const char* id)
{
    return ctx.actions && ctx.actions->contains(QLatin1String(id))
        ? ctx.actions->action(QLatin1String(id))
        : nullptr;
}

} // namespace

AudioPage::AudioPage(AppContext& ctx, TimelineController* controller, QWidget* parent)
    : Page(parent)
    , m_ctx(ctx)
{
    m_mixerController = new MixerController(ctx, this);
    m_mixerController->setWritePassesEnabled(false); // on while the page is shown
    m_meterModel = new MeterModel(this);
    m_meterModel->setEngine(ctx.playback);

    const bool r21 = style::resolveLook();
    m_viewer = new ViewerPanel(ViewerPanel::Mode::Timeline, ctx);
    m_viewer->setObjectName(QStringLiteral("AudioViewer"));
    if (r21)
        m_viewer->setChromeVisible(false); // the picture only; the transport row has the controls
    m_viewerDock = new QWidget;
    auto* dockLayout = new QVBoxLayout(m_viewerDock);
    dockLayout->setContentsMargins(0, 0, 0, 0);
    dockLayout->addWidget(m_viewer);
    m_meters = new LoudnessPanel(ctx, m_mixerController, m_meterModel);
    if (r21)
        m_meters->setTitleHeightOverride(kPanelTitleHeight);

    m_timeline = new TimelineWidget(ctx, controller);
    setPanelInfo(m_timeline, tr("Audio Timeline"),
        tr("The timeline with tall audio tracks, level lines and fade handles."));
    m_timeline->setObjectName(QStringLiteral("AudioTimeline"));
    TimelineViewOptions options;
    options.audioHeightScale = r21 ? kAudioRowScale : kClassicAudioRowScale;
    options.videoHeightScale = kVideoRowScale;
    options.rowsFromTop = true; // audio tracks from the top, under a thin strip of video
    options.audioPageHeaders = true;
    if (r21) {
        options.cornerTimecode = false;
        options.headerWidth = kHeaderWidth;
    }
    options.keepsViewState = false; // the Edit page's view owns the per-timeline zoom
    options.doubleClickOpensSource = false;
    options.headerMeter = [this](quint64 trackId) {
        const MeterReading r = m_meterModel->track(trackId);
        return std::pair<float, float> {r.levelDb[0], r.mono ? r.levelDb[0] : r.levelDb[1]};
    };
    m_timeline->setViewOptions(options);
    m_timeline->setProperty("kkProgramFocus", true);
    // The header meters repaint with the meters (only the header column).
    const int headerWidth = r21 ? kHeaderWidth : timelinemetrics::defaultHeaderWidth();
    connect(m_meterModel, &MeterModel::changed, this, [this, headerWidth] {
        m_timeline->viewport()->update(
            QRect(0, 0, headerWidth, m_timeline->viewport()->height()));
    });

    m_mixer = new MixerPanel(ctx, m_mixerController, m_meterModel);
    m_analyzer = new AnalyzerPanel(ctx, m_mixerController, m_meterModel);
    m_topRow = new PanelSplitter(Qt::Horizontal);
    m_bottomRow = new PanelSplitter(Qt::Horizontal);
    m_main = new PanelSplitter(Qt::Vertical);
    if (r21) {
        m_topRow->addWidget(m_meters);
        m_analyzer->setTitleHeightOverride(kPanelTitleHeight);
        m_topRow->addWidget(m_analyzer);
        m_topRow->addWidget(m_viewerDock);
        m_topRow->setStretchFactor(0, 1);
        m_topRow->setStretchFactor(1, 1);
        setDefaultSizes(m_topRow, {kMetersWidth, kAnalyzerWidth, kViewerWidth}, 0);

        // Left: the tool row (in / out timecodes, tools) above the timeline; right: the mixer
        // under an empty strip as tall as the tool row's icons.
        m_mixer->setTitleHeightOverride(kPanelTitleHeight);
        auto* timelineColumn = new QWidget;
        auto* timelineLayout = new QVBoxLayout(timelineColumn);
        timelineLayout->setContentsMargins(0, 0, 0, 0);
        timelineLayout->setSpacing(0);
        timelineLayout->addWidget(new AudioToolRow(ctx));
        timelineLayout->addWidget(m_timeline, 1);
        m_mixerColumn = new QWidget;
        auto* mixerLayout = new QVBoxLayout(m_mixerColumn);
        mixerLayout->setContentsMargins(0, 0, 0, 0);
        mixerLayout->setSpacing(0);
        auto* gap = new QWidget;
        gap->setFixedHeight(kMixerTopGap);
        gap->setAutoFillBackground(true);
        {
            QPalette pal = gap->palette();
            pal.setColor(QPalette::Window, schemeColors().chromePanelTitle);
            gap->setPalette(pal);
        }
        mixerLayout->addWidget(gap);
        mixerLayout->addWidget(m_mixer, 1);
        m_bottomRow->addWidget(timelineColumn);
        m_bottomRow->addWidget(m_mixerColumn);
        m_bottomRow->setStretchFactor(0, 1);
        setDefaultSizes(m_bottomRow, {kTimelineWidth, kMixerWidth}, 0);

        m_main->addWidget(m_topRow);
        // The transport row (timecode, transport, Automation modes) spans the timeline and mixer.
        auto* bottom = new QWidget;
        auto* bottomLayout = new QVBoxLayout(bottom);
        bottomLayout->setContentsMargins(0, 0, 0, 0);
        bottomLayout->setSpacing(0);
        m_transportRow = new AudioTransportRow(ctx, m_mixerController);
        m_automationBar = m_transportRow->automationBar();
        bottomLayout->addWidget(m_transportRow);
        bottomLayout->addWidget(m_bottomRow, 1);
        m_main->addWidget(bottom);
        m_main->setStretchFactor(1, 1);
        m_main->setSizes({kTopRowHeight, kBottomRowHeight});
        m_topRow->setMaximumHeight(kTopRowHeight);
    } else {
        m_mixerColumn = m_mixer;
        m_topRow->addWidget(m_viewerDock);
        m_topRow->addWidget(m_meters);
        m_topRow->addWidget(m_analyzer);
        m_topRow->setStretchFactor(1, 1);
        m_topRow->setStretchFactor(2, 1);
        setDefaultSizes(m_topRow, {kClassicViewerWidth, kClassicMetersWidth, kClassicAnalyzerWidth}, 2);

        m_bottomRow->addWidget(m_timeline);
        m_bottomRow->addWidget(m_mixer);
        m_bottomRow->setStretchFactor(0, 1);
        setDefaultSizes(m_bottomRow, {kClassicTimelineWidth, kClassicMixerWidth}, 0);

        m_main->addWidget(m_topRow);
        // The Automation toolbar sits above the timeline and the mixer.
        auto* bottom = new QWidget;
        auto* bottomLayout = new QVBoxLayout(bottom);
        bottomLayout->setContentsMargins(0, 0, 0, 0);
        bottomLayout->setSpacing(0);
        m_automationBar = new AutomationBar(m_mixerController);
        bottomLayout->addWidget(m_automationBar);
        bottomLayout->addWidget(m_bottomRow, 1);
        m_main->addWidget(bottom);
        m_main->setStretchFactor(1, 1);
        m_main->setSizes({kClassicTopRowHeight, kClassicBottomRowHeight});
    }

    // Effects Library (Audio FX) and Inspector: columns left and right, hidden until toggled.
    m_effects = new EffectsLibraryPanel(ctx);
    m_effects->selectCategory(int(EffectCategory::AudioEffect));
    m_inspector = new InspectorPanel(ctx);
    m_effects->hide();
    m_inspector->hide();
    m_outer = new PanelSplitter(Qt::Horizontal);
    m_outer->addWidget(m_effects);
    // The Sound Library shares the centre's slot, so stored splitter states keep fitting.
    auto* centre = new PanelSplitter(Qt::Horizontal);
    m_library = new SoundLibraryPanel(ctx);
    m_library->hide();
    centre->addWidget(m_library);
    centre->addWidget(m_main);
    centre->setStretchFactor(1, 1);
    centre->setSizes({260, kCentreWidth});
    m_outer->addWidget(centre);
    m_outer->addWidget(m_inspector);
    m_outer->setStretchFactor(1, 1);
    m_outer->setSizes({kEffectsWidth, kCentreWidth, kInspectorWidth});

    // A clicked strip shows its track's effects in the Inspector; a double-clicked slot opens
    // its controls there.
    connect(m_mixer, &MixerPanel::stripSelected, this, [this](const MixTarget& target) {
        if (target.isTrack())
            m_inspector->showTrack(target.id);
    });
    connect(m_mixer, &MixerPanel::effectOpenRequested, this,
        [this](const MixTarget& target, quint64 effectId) {
            setPanelVisible(PanelId::Inspector, true);
            m_inspector->inspectTrackEffect(target.id, effectId);
        });

    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->addWidget(m_outer);

    PopOut* viewerOut
        = addPopOut(QStringLiteral("viewer"), m_viewer, tr("Viewer"), ctx.actions);
    viewerOut->setWindowName(QStringLiteral("AudioViewerWindow"));
    viewerOut->setFloatSize(kFloatingViewerSize);
    connect(viewerOut, &PopOut::floatingChanged, this, [this](bool floating) {
        if (QAction* a = registryAction(m_ctx, "audio.float_viewer"))
            a->setChecked(floating);
        m_viewer->activate();
    });
    addPopOut(QStringLiteral("effects"), m_effects, tr("Effects"), ctx.actions);
    addPopOut(QStringLiteral("inspector"), m_inspector, tr("Inspector"), ctx.actions);
    addPopOut(QStringLiteral("mixer"), m_mixerColumn, tr("Mixer"), ctx.actions);
    addPopOut(QStringLiteral("timeline"), m_timeline, tr("Timeline"), ctx.actions);

    connectActions();
    setPageActionsEnabled(false);
}

AudioPage::~AudioPage() = default;

void AudioPage::connectActions()
{
    if (QAction* add = registryAction(m_ctx, "audio.add_bus")) {
        connect(add, &QAction::triggered, this, [this] {
            m_mixerController->edit(tr("Add Bus"), [](TimelineData& d) {
                mixerops::addBus(d, false);
                return true;
            });
        });
    }
    if (QAction* add = registryAction(m_ctx, "audio.add_vca")) {
        connect(add, &QAction::triggered, this, [this] {
            m_mixerController->edit(tr("Add VCA Group"), [](TimelineData& d) {
                mixerops::addVca(d);
                return true;
            });
        });
    }
    if (QAction* reset = registryAction(m_ctx, "audio.reset_loudness")) {
        connect(reset, &QAction::triggered, this, [this] {
            if (m_ctx.playback)
                m_ctx.playback->resetLoudness();
        });
    }
    if (QAction* floating = registryAction(m_ctx, "audio.float_viewer")) {
        connect(floating, &QAction::triggered, this, [this](bool on) {
            if (isVisible())
                setViewerFloating(on);
        });
    }
}

void AudioPage::setPageActionsEnabled(bool enabled)
{
    for (const char* id : kPageActions) {
        if (QAction* a = registryAction(m_ctx, id))
            a->setEnabled(enabled);
    }
}

void AudioPage::setViewerFloating(bool floating)
{
    popOut(QStringLiteral("viewer"))->setFloating(floating);
}

bool AudioPage::isViewerFloating() const
{
    return PopOut::floating(m_viewer);
}

void AudioPage::showEvent(QShowEvent* event)
{
    Page::showEvent(event);
    setPageActionsEnabled(true);
    m_mixerController->setWritePassesEnabled(true);
    m_viewer->activate(); // the transport keys drive the program here
}

void AudioPage::hideEvent(QHideEvent* event)
{
    Page::hideEvent(event);
    if (event->spontaneous())
        return; // minimised: keep the state
    setPageActionsEnabled(false);
    m_mixerController->setWritePassesEnabled(false);
}

QWidget* AudioPage::panelWidget(PanelId id) const
{
    switch (id) {
    case PanelId::Mixer:
        return m_mixerColumn;
    case PanelId::Effects:
        return m_effects;
    case PanelId::Inspector:
        return m_inspector;
    default:
        return nullptr;
    }
}

void AudioPage::setPanelVisible(PanelId id, bool visible)
{
    QWidget* panel = panelWidget(id);
    if (!panel || panel->isHidden() == !visible)
        return;
    panel->setVisible(visible);
    emit panelVisibilityChanged(id, visible);
}

bool AudioPage::isPanelVisible(PanelId id) const
{
    const QWidget* panel = panelWidget(id);
    return panel && !panel->isHidden();
}

void AudioPage::setSoundLibraryVisible(bool visible)
{
    m_library->setVisible(visible);
    if (QAction* a = registryAction(m_ctx, "view.toggle_sound_library"))
        a->setChecked(visible);
}

void AudioPage::saveLayout(QSettings& settings) const
{
    settings.setValue(QStringLiteral("soundLibraryVisible"), !m_library->isHidden());
    settings.setValue(QStringLiteral("outer"), m_outer->saveState());
    settings.setValue(QStringLiteral("main"), m_main->saveState());
    saveSplitter(settings, QStringLiteral("topRow"), m_topRow);
    saveSplitter(settings, QStringLiteral("bottomRow"), m_bottomRow);
    for (PanelId id : {PanelId::Mixer, PanelId::Effects, PanelId::Inspector})
        settings.setValue(QStringLiteral("visible/") + panelIdToString(id), isPanelVisible(id));
}

void AudioPage::restoreLayout(const QSettings& settings)
{
    setSoundLibraryVisible(settings.value(QStringLiteral("soundLibraryVisible"), false).toBool());
    m_outer->restoreState(settings.value(QStringLiteral("outer")).toByteArray());
    m_main->restoreState(settings.value(QStringLiteral("main")).toByteArray());
    restoreSplitter(settings, QStringLiteral("topRow"), m_topRow);
    restoreSplitter(settings, QStringLiteral("bottomRow"), m_bottomRow);
    // Splitter states carry visibility too; the explicit flags win.
    for (PanelId id : {PanelId::Mixer, PanelId::Effects, PanelId::Inspector}) {
        const QString key = QStringLiteral("visible/") + panelIdToString(id);
        if (settings.contains(key))
            setPanelVisible(id, settings.value(key).toBool());
    }
}

} // namespace kk
