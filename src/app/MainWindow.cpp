// SPDX-License-Identifier: GPL-3.0-or-later
// MainWindow implementation: window chrome, page switching, panel toggles, persistence.
#include "app/MainWindow.h"
#include "app/HoldTool.h"
#include "ui/dialogs/BurnInDialog.h"
#include "ui/timeline/BoringDetector.h"
#include "ui/common/VimInput.h"
#include "ui/common/VimOptions.h"
#include "ui/timeline/TimelineController.h"
#include "export/TimelineFile.h"
#include "ui/common/MediaImport.h"
#include "ui/common/Icons.h"
#include "app/LayoutPresetFile.h"
#include "platform/FileDialogs.h"
#include "core/StartupTrace.h"

#include "app/AppInfo.h"
#include "app/AutosaveController.h"
#include "app/BugReportDialog.h"
#include "app/InterfaceBar.h"
#include "app/UpdateDialog.h"
#include "app/WelcomeDialog.h"
#include "app/LogExportDialog.h"
#include "app/PageBar.h"
#include "app/PluginHost.h"
#include "app/ProjectController.h"
#include "app/SettingsTransfer.h"
#include "app/MediaMetadataFiles.h"
#include "ui/online/OnlineImport.h"
#include "app/TimelineExport.h"
#include "app/TimelineImport.h"
#include "app/VimController.h"
#include "ui/common/VimPicker.h"
#include "ui/common/VimWhichKey.h"
#include "app/commands/Command.h"
#include "app/live/LiveServer.h"
#include "app/pages/AudioPage.h"
#include "app/pages/ColorPage.h"
#include "app/pages/CompositingPage.h"
#include "app/pages/CutPage.h"
#include "app/pages/EditPage.h"
#include "app/pages/MediaPage.h"
#include "core/Logging.h"
#include "core/Preferences.h"
#include "core/Project.h"
#include "plugins/PluginRegistry.h"
#include "ui/effects/EffectActions.h"
#include "render/FontReload.h"
#include "render/ProjectFonts.h"
#include "ui/audio/AdrPanel.h"
#include "ui/audio/VoiceOverController.h"
#include "ui/audio/VoiceOverPanel.h"
#include "ui/common/ActionRegistry.h"
#include "ui/common/AppContext.h"
#include "app/Theme.h"
#include "ui/common/StyleTokens.h"
#include "ui/common/ListKeyGuard.h"
#include "ui/common/MediaManagement.h"
#include "ui/common/MenuLayouts.h"
#include "ui/common/MenuSearch.h"
#include "ui/common/PanelSearchFocus.h"
#include "ui/common/ResizeProfiler.h"
#include "ui/common/ShortcutFallback.h"
#include "ui/common/StandardActions.h"
#include "ui/deliver/DeliverPage.h"
#include "ui/deliver/QuickExport.h"
#include "ui/dialogs/DialogActions.h"
#include "ui/dialogs/PreferencesDialog.h"
#include "ui/help/Guide.h"
#include "app/SupportReminder.h"
#include "ui/help/HelpController.h"
#include "ui/mediapool/MediaPoolPanel.h"
#include "ui/common/PopOut.h"
#include "ui/scopes/ScopesWindow.h"
#include "ui/timeline/TimelinePanel.h"
#include "ui/viewer/CleanFeed.h"
#include "ui/viewer/ViewerOverlaySettings.h"
#include "ui/viewer/ViewerPanel.h"
#include "ui/viewer/ViewerTransport.h"

#include <QAction>
#include <QActionGroup>
#include <algorithm>
#include <QApplication>
#include <QCloseEvent>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QMimeData>
#include <QElapsedTimer>
#include <QGuiApplication>
#include <QMenu>
#include <QScreen>
#include <QFrame>
#include <QHash>
#include <QMenuBar>
#include <QSignalBlocker>
#include <QToolButton>
#include <QInputDialog>
#include <QLineEdit>
#include <QFile>
#include <QMessageBox>
#include <QStatusBar>
#include <QMouseEvent>
#include <QPushButton>
#include <QSettings>
#include <QSplitter>
#include <QStackedWidget>
#include <QTimer>
#include <QUndoStack>
#include <QVBoxLayout>

#include <functional>

namespace kk {

namespace {

constexpr auto kDualScreenKey = "window/dualScreen";
constexpr auto kCleanFeedKey = "window/cleanFeed"; ///< name of the screen, empty: none
constexpr auto kLookSwitchGroup = "window/lookSwitchFloating";

constexpr char kGeometryKey[] = "mainWindow/geometry";
constexpr char kStateKey[] = "mainWindow/state";
/// A dragged splitter is stored this long after the last move (not only on quitting).
constexpr int kLayoutSaveDelayMs = 1000;
constexpr char kPageKey[] = "mainWindow/page";
const QSize kMinimumWindowSize(1024, 640);

/// Interface-toolbar toggles: action id → panel.
struct PanelToggle
{
    const char* actionId;
    PanelId panel;
    bool leftSide;
    bool takesDrops; ///< the panel accepts dropped files / clips: a drag over its button opens it
};
constexpr char kFullHeightAction[] = "view.left_column_full_height";
constexpr char kRightFullHeightAction[] = "view.right_column_full_height";
constexpr char kInterfaceToolbarAction[] = "view.show_interface_toolbar";
constexpr char kInterfaceToolbarKey[] = "interfaceToolbar"; ///< in the layout (settings group, presets)
constexpr PanelToggle kPanelToggles[] = {
    {"view.toggle_media_pool", PanelId::MediaPool, true, true},
    {"view.toggle_effects", PanelId::Effects, true, false},
    {"view.toggle_edit_index", PanelId::EditIndex, true, false},
    {"view.toggle_transcript", PanelId::Transcript, true, false},
    {"view.toggle_keyframes", PanelId::Keyframes, true, false}, // Resolve 20: top left
    {"view.toggle_online_resources", PanelId::OnlineResources, true, false}, // Edit and Media page
    {"view.toggle_gallery", PanelId::Gallery, true, false}, // Color page; first with the Resolve look
    {"view.toggle_clips", PanelId::Clips, true, false}, // Color page
    {"view.toggle_color_timeline", PanelId::ColorTimeline, false, false}, // Color page: right group, before Nodes
    {"view.toggle_nodes", PanelId::Nodes, false, true}, // Compositing and Color page node editors
    {"view.toggle_spline", PanelId::Spline, false, false}, // Compositing page
    {"view.toggle_scopes", PanelId::Scopes, false, false}, // Color page
    {"view.toggle_mixer", PanelId::Mixer, false, false},
    {"view.toggle_metadata", PanelId::Metadata, false, false},
    {"view.toggle_inspector", PanelId::Inspector, false, true},
};

/// Page bar slots in Resolve's order: page id, or nullptr for a page that is not built yet.
struct PageSlot
{
    const char* actionId;
    const char* pageId;
};
constexpr PageSlot kPageSlots[] = {
    {"view.page_media", "media"},
    {"view.page_cut", "cut"},
    {"view.page_edit", "edit"},
    {"view.page_compositing", "compositing"},
    {"view.page_color", "color"},
    {"view.page_audio", "audio"},
    {"view.page_deliver", "deliver"},
};

/// Panel sizes and visibility are kept per look: the Resolve look arranges the pages differently.
QString pageSettingsGroup(const QString& pageId, bool resolveLook)
{
    return (resolveLook ? QStringLiteral("pages/") : QStringLiteral("pages-classic/")) + pageId;
}

/// Closes an open menu when its title in the menu bar is clicked again, before QMenuBar does.
/// QMenuBar::mousePressEvent() calls QWidget::grabMouse() in that case (to receive the
/// release); Qt Wayland refuses explicit grabs outside popups and prints "This plugin supports
/// grabbing the mouse only for popup windows" for the grab and again for the release. The
/// implicit grab of the press already delivers the release, so nothing is lost.
class MenuBarGrabGuard final : public QObject
{
public:
    using QObject::QObject;

protected:
    bool eventFilter(QObject* watched, QEvent* event) override
    {
        if (event->type() != QEvent::MouseButtonPress)
            return false;
        auto* bar = qobject_cast<QMenuBar*>(watched);
        auto* mouse = static_cast<QMouseEvent*>(event);
        if (!bar || mouse->button() != Qt::LeftButton)
            return false;
        QAction* action = bar->actionAt(mouse->position().toPoint());
        QMenu* menu = action ? action->menu() : nullptr;
        if (!menu || action != bar->activeAction() || !menu->isVisible())
            return false;
        menu->hide();
        return true;
    }
};


/// The page restores its docked layout first, then takes the floating panels out again.
void restorePage(Page* page, const QSettings& settings)
{
    page->dockAll();
    page->restoreLayout(settings);
    page->restoreFloating(settings);
}

void savePage(const Page* page, QSettings& settings)
{
    page->saveLayout(settings);
    page->saveFloating(settings);
}

} // namespace

MainWindow::MainWindow(AppContext& ctx, const MainWindowOptions& options, QWidget* parent)
    : QMainWindow(parent)
    , m_ctx(ctx)
    , m_options(options)
{
    setMinimumSize(kMinimumWindowSize);
    // The owner's pixel-art icon (resources/icons/app), one file per size so none is rescaled;
    // a nightly build has its own (kinoklip-nightly.aseprite).
    QIcon appIcon;
    const QString iconName = appinfo::nightlyBuildCommit().isEmpty() ? QStringLiteral("kinoklip")
                                                                 : QStringLiteral("kinoklip-nightly");
    for (const int size : {16, 24, 32, 48, 64, 128, 256, 512}) {
        appIcon.addFile(
            QStringLiteral(":/icons/app/%1-%2.png").arg(iconName).arg(size), QSize(size, size));
    }
    setWindowIcon(appIcon);
    // Every registered action works as an application-wide shortcut, menu or not.
    addActions(ctx.actions->actions());
    // Ctrl+Shift+[ etc. also when the layout reports Ctrl+Shift+{ (alpha.2 feedback).
    new ShortcutFallback(*ctx.actions, this);
    // A focused list or tree panel keeps Delete, Ctrl+A and the arrow keys (spec 10.11).
    new ListKeyGuard(this);
    // Per-step live-resize timings with QT_LOGGING_RULES=kk.ui.resize.debug=true.
    ResizeProfiler::attach(this);

    auto* central = new QWidget(this);
    central->setObjectName(QStringLiteral("CentralWidget"));
    auto* layout = new QVBoxLayout(central);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    m_centralLayout = layout;
    m_stack = new QStackedWidget(central);
    layout->addWidget(m_stack, 1);
    createBars();
    setCentralWidget(central);
    // The status bar is there only while it says something: Qt makes it with the first message
    // and would leave it open, taking a row from the pages (#116).
    statusBar()->hide();
    connect(statusBar(), &QStatusBar::messageChanged, this,
        [this](const QString& message) { statusBar()->setVisible(!message.isEmpty()); });

    m_projectController = new ProjectController(ctx, this);
    startuptrace::mark("MainWindow: ProjectController done");
    if (ctx.voiceOver) {
        // Voice-over (spec 75): what the user must be told (a refused arm or Record, a failed
        // take). The result of a take is the clip on the track.
        connect(
            ctx.voiceOver, &VoiceOverController::message, this, [this](const QString& text, bool) {
                QMessageBox::warning(this, tr("Voice-Over"), text);
            });
        connect(ctx.actions->action(QStringLiteral("transport.voiceover_panel")),
            &QAction::triggered, this, [this, &ctx] { openVoiceOverPanel(ctx, this); });
        connect(ctx.actions->action(QStringLiteral("transport.adr_cues")), &QAction::triggered,
            this, [this, &ctx] { openAdrPanel(ctx, this); });
    }
    {
        // The Sound Library is a column of the Audio page: showing it goes there (spec 378).
        QAction* library = ctx.actions->action(QStringLiteral("view.toggle_sound_library"));
        library->setCheckable(true);
        connect(library, &QAction::triggered, this, [this](bool on) {
            if (on)
                setCurrentPage(QStringLiteral("audio"));
            if (audioPage())
                audioPage()->setSoundLibraryVisible(on);
        });
    }
    connectTimelineExportActions(ctx, this); // File > Export (EDL, OTIO, marker lists)
    connectQuickExport(ctx, this, [this] { return deliverPage()->renderQueue(); }); // File > Export > Quick Export
    connectMediaMetadataActions(ctx, this); // File > Import / Export > Metadata (CSV)
    connectTimelineImportActions(ctx, this); // File > Import > Timeline (OTIO)
    connect(ctx.actions->action(QStringLiteral("file.copy_credits")), &QAction::triggered, this,
        [this, &ctx] { online::copyCredits(ctx, this); });
    // The interface bar button is short; the menu says "Online Resources".
    ctx.actions->action(QStringLiteral("view.toggle_online_resources"))->setIconText(tr("Online"));
    // Panel sizes are stored shortly after a splitter drag, so a crash does not lose them.
    m_layoutSaveTimer = new QTimer(this);
    m_layoutSaveTimer->setSingleShot(true);
    m_layoutSaveTimer->setInterval(kLayoutSaveDelayMs);
    connect(m_layoutSaveTimer, &QTimer::timeout, this, [this] {
        if (m_options.saveLayout)
            saveSettings();
    });

    // ---- Pages (extension point: new pages are added in buildPages()) ----
    m_builtLook = style::resolveLook();
    buildPages();

    describeStandardActions(*ctx.actions); // status tips; the menu reference reads them
    m_menuLayout = menulayout::layout();
    buildMenus();
    startuptrace::mark("MainWindow: buildMenus done");
    // The page menu of the Streamlined layout follows the page shown.
    connect(m_stack, &QStackedWidget::currentChanged, this, &MainWindow::updatePageMenu);
    // Preferences > UI Settings > Menu layout: the menu bar is rebuilt at once.
    connect(&menulayout::notifier(), &menulayout::Notifier::changed, this,
        [this] { setMenuLayout(menulayout::layout()); });
    // A rebound key may take or free a menu title's Alt+letter.
    connect(ctx.actions, &ActionRegistry::shortcutsChanged, this, &MainWindow::updateMenuMnemonics);
    connect(
        ctx.actions, &ActionRegistry::activeProfileChanged, this, &MainWindow::updateMenuMnemonics);
    buildInterfaceBar();
    connectAppActions();
    startuptrace::mark("MainWindow: buildInterfaceBar done");
    connectPanelToggles();
    // Playback-owned actions (transport.*, view.fullscreen_viewer) -> the active viewer.
    m_transport = new ViewerTransport(ctx, this);
    m_transport->connectActions();
    // In-app help (src/ui/help): F1, Help > Guide, the "?" buttons of the panels.
    m_help = new HelpController(*ctx.actions, this, [this] { return currentPageId(); }, this);
    startuptrace::mark("MainWindow: HelpController done");

    connect(ctx.project, &Project::nameChanged, this, &MainWindow::updateTitle);
    connect(ctx.project, &Project::dirtyChanged, this, &MainWindow::updateTitle);
    connect(ctx.project, &Project::activeTimelineChanged, this, &MainWindow::updateTitle);
    connect(ctx.project, &Project::projectReset, this, &MainWindow::updateTitle);
    connect(ctx.project, &Project::projectReset, this, &MainWindow::applyStartPage);
    connect(ctx.project->timeline(), &Timeline::changed, this, &MainWindow::updateTitle);
    connect(
        m_projectController, &ProjectController::storageChanged, this, &MainWindow::updateTitle);
    updateTitle();

    // The stack shows the first added page (Media) until told otherwise, so without a restored
    // layout the default page has to be selected explicitly.
    startuptrace::mark("MainWindow: connections done");
    if (m_options.restoreLayout)
        restoreSettings();
    else
        setCurrentPage(QStringLiteral("edit"));
    if (currentPageId().isEmpty() || m_stack->currentWidget() == nullptr)
        setCurrentPage(QStringLiteral("edit"));
    applyStartPage(); // a project given on the command line is open already
    startuptrace::mark("MainWindow: restoreSettings done");
    if (m_options.autosave) {
        m_autosave = new AutosaveController(ctx.project, this);
        m_projectController->setAutosave(m_autosave);
    }

    // Local control (Preferences > Local Control): commands from `kinoklip mcp` run on this
    // window's project, one undo step per call. Listens only while the preference is on.
    commands::LiveTarget target;
    target.project = ctx.project;
    target.selection = ctx.selection;
    target.save = [this](QString* error) {
        if (m_projectController->save())
            return true;
        if (error)
            *error = tr("the window could not save the project (see the message it showed)");
        return false;
    };
    m_live = new live::LiveServer(commands::CommandRegistry::builtin(), target, this);
    connect(m_live, &live::LiveServer::clientCountChanged, m_interfaceBar,
        &InterfaceBar::setRemoteControlClients);
    applyLocalControlPreference();
    // Plugins: presets in the Effects library, Workspace > Scripts, .kkplugin drops.
    m_pluginHost = new PluginHost(ctx, target, this);
    effectactions::setPresetApplier(
        [this](Project& project, const QVector<quint64>& clips, const QString& id) {
            return m_pluginHost->applyPreset(project, clips, id);
        });
    effectactions::setEdgePresetApplier(
        [this](Project& project, quint64 clipId, bool head, const QString& id) {
            return m_pluginHost->applyPresetAtEdge(project, clipId, head, id);
        });
    m_pluginHost->attachScriptsMenu(menuBar()->findChild<QMenu*>(QStringLiteral("menu:settings.scripts")));
    setAcceptDrops(true);
    // Vim mode (Kinoklip menu > Vim Mode, off by default): the keys, the mode line, the `:` line.
    m_makeVim = [this, target] {
        m_vim = new VimController(m_ctx, m_editPage->timeline(), this, m_pageBar, target, this);
    };
    m_makeVim();
    // A tool key that is held switches the tool only until it is released (spec 334).
    new HoldTool(
        this, *ctx.actions,
        [this]() -> TimelineController* {
            return m_editPage ? m_editPage->timeline()->controller() : nullptr;
        },
        [this] {
            // In Vim's modes plain keys are Vim commands: only INSERT and Pass use tool keys.
            if (!vimopts::enabled() || !m_vim)
                return false;
            const VimMachine::Mode mode = m_vim->input()->machine().mode();
            return mode != VimMachine::Mode::Insert && mode != VimMachine::Mode::Pass;
        },
        this);
    connectPageBarActions();
    applyPageBarMode();
    startuptrace::mark("MainWindow: VimController done");
    // Resolve look switched in the running application (Settings > Look, Preferences): the pages
    // and bars are built again. Queued: the switch may come from a menu or the dialog that
    // the rebuild must not pull away under its own feet.
    connect(theme::lookNotifier(), &theme::LookNotifier::resolveLookChanged, this,
        [this](bool) { QMetaObject::invokeMethod(this, &MainWindow::rebuildForLook, Qt::QueuedConnection); });
    // A settings import may have switched Local Control off.
    connect(settingstransfer::notifier(), &settingstransfer::Notifier::applied, this,
        &MainWindow::applyLocalControlPreference, Qt::QueuedConnection);
}

/// The Resolve look was switched: the style, scheme and icons are already applied, so the pages
/// (which differ between the looks), the interface bar and the page bar are built again. The
/// project, the selection, the playhead and the undo stack live outside the window and stay.
void MainWindow::rebuildForLook()
{
    const bool look = style::resolveLook();
    if (look == m_builtLook)
        return;
    if (m_ctx.playback)
        m_ctx.playback->pause();
    const QString pageId = currentPageId();
    const QString bin = m_editPage && m_editPage->mediaPool() ? m_editPage->mediaPool()->currentBinKey() : QString();
    saveSettings(); // the panel sizes of the look that goes away (m_builtLook is still its)
    // Layouts are stored per look, but what floats now keeps floating in the other one.
    QStringList floatingPages;
    {
        QSettings settings;
        settings.remove(QLatin1String(kLookSwitchGroup));
        for (const PageEntry& entry : std::as_const(m_pages)) {
            floatingPages << entry.page->pageId();
            settings.beginGroup(QLatin1String(kLookSwitchGroup) + u'/' + entry.page->pageId());
            entry.page->saveFloating(settings);
            settings.endGroup();
        }
    }
    for (const PageEntry& entry : std::as_const(m_pages)) {
        QVector<TimelineWidget::Place> places;
        for (const TimelineWidget* view : entry.page->findChildren<TimelineWidget*>())
            places.append(view->place());
        m_timelinePlaces.insert(entry.page->pageId(), places);
    }
    setUpdatesEnabled(false);

    // Take the old pages and bars away.
    // Vim mode's pop-ups are children of this window, not of the controller.
    qDeleteAll(findChildren<VimWhichKey*>(Qt::FindDirectChildrenOnly));
    qDeleteAll(findChildren<VimPicker*>(Qt::FindDirectChildrenOnly));
    qDeleteAll(findChildren<QFrame*>(QStringLiteral("VimWildMenu"), Qt::FindDirectChildrenOnly));
    delete m_vim;
    m_vim = nullptr;
    m_ctx.currentMediaPoolBin = nullptr;
    delete m_buildScope; // the page connections
    m_buildScope = nullptr;
    delete m_pageActions;
    m_pageActions = nullptr;
    for (const PageEntry& entry : std::as_const(m_pages)) {
        m_stack->removeWidget(entry.page);
        delete entry.page;
    }
    m_pages.clear();
    m_mediaPage = nullptr;
    m_cutPage = nullptr;
    m_audioPage = nullptr;
    m_editPage = nullptr;
    m_compositingPage = nullptr;
    m_colorPage = nullptr;
    m_deliverPage = nullptr;
    m_deferredPages.clear();
    delete m_interfaceBar;
    menuBar()->setCornerWidget(nullptr, Qt::TopRightCorner); // the switcher goes with the bar
    delete m_pageBar;

    // Build them for the new look.
    m_builtLook = look;
    createBars();
    buildPages();
    buildInterfaceBar();
    if (m_live) {
        connect(m_live, &live::LiveServer::clientCountChanged, m_interfaceBar,
            &InterfaceBar::setRemoteControlClients);
        m_interfaceBar->setRemoteControlClients(m_live->clientCount());
    }
    if (m_makeVim)
        m_makeVim();
    applyPageBarMode();
    {
        QSettings settings;
        for (const PageEntry& entry : std::as_const(m_pages)) {
            settings.beginGroup(pageSettingsGroup(entry.page->pageId(), m_builtLook));
            restorePage(entry.page, settings);
            settings.endGroup();
        }
    }
    {
        QSettings settings;
        for (const QString& id : std::as_const(floatingPages)) {
            settings.beginGroup(QLatin1String(kLookSwitchGroup) + u'/' + id);
            const QStringList keys = settings.allKeys();
            const bool any = std::any_of(keys.cbegin(), keys.cend(), [&settings](const QString& k) {
                return k.endsWith(QLatin1String("/floating")) && settings.value(k).toBool();
            });
            if (Page* built = page(id); built) {
                built->dockAll();
                if (any)
                    built->restoreFloating(settings);
            }
            settings.endGroup();
        }
        settings.remove(QLatin1String(kLookSwitchGroup));
    }
    for (const PageEntry& entry : std::as_const(m_pages))
        restoreTimelinePlaces(entry.page);
    if (!bin.isEmpty()) {
        for (const PageEntry& entry : std::as_const(m_pages)) {
            if (auto* pool = entry.page->findChild<MediaPoolPanel*>())
                pool->setCurrentBinKey(bin);
        }
    }
    applyStoredPreferences();
    if (!setCurrentPage(pageId))
        setCurrentPage(QStringLiteral("edit"));
    updateTitle();
    m_ctx.actions->refreshIcons();
    setUpdatesEnabled(true);
    update();
    buildRemainingPagesSoon(); // with lazyPages: the pages the look switch left unbuilt
    emit looksRebuilt();
}

namespace {
constexpr char kPageBarShown[] = "pageBar/shown";
constexpr char kPageBarIconsOnly[] = "pageBar/iconsOnly";
constexpr char kPageBarInMenuBar[] = "pageBar/inMenuBar";
} // namespace

bool MainWindow::menuBarSwitcherAvailable() const
{
    return !menuBar()->isNativeMenuBar();
}

void MainWindow::connectPageBarActions()
{
    ActionRegistry& actions = *m_ctx.actions;
    const auto act = [&actions](const char* id) {
        return actions.action(QLatin1String(id));
    };
    const auto choose = [this](const char* key, bool value) {
        QSettings().setValue(QLatin1String(key), value);
        applyPageBarMode();
    };
    connect(act("view.show_page_navigation"), &QAction::triggered, this, [this](bool on) {
        QSettings().setValue(QLatin1String(kPageBarShown), on);
        applyPageBarMode();
    });
    connect(act("view.page_bar_labels"), &QAction::triggered, this,
        [choose] { choose(kPageBarIconsOnly, false); });
    connect(act("view.page_bar_icons"), &QAction::triggered, this,
        [choose] { choose(kPageBarIconsOnly, true); });
    connect(act("view.page_bar_bottom"), &QAction::triggered, this,
        [choose] { choose(kPageBarInMenuBar, false); });
    connect(act("view.page_bar_menu"), &QAction::triggered, this,
        [choose] { choose(kPageBarInMenuBar, true); });
    if (QAction* vim = act("settings.vim_mode"))
        connect(vim, &QAction::toggled, this, &MainWindow::applyPageBarMode);
}

void MainWindow::applyPageBarMode()
{
    if (!m_pageBar || !m_ctx.actions)
        return;
    const QSettings settings;
    const bool shown = settings.value(QLatin1String(kPageBarShown), true).toBool();
    const bool iconsOnly = settings.value(QLatin1String(kPageBarIconsOnly), false).toBool();
    const bool wantMenu = settings.value(QLatin1String(kPageBarInMenuBar), false).toBool();
    const bool inMenu = wantMenu && menuBarSwitcherAvailable();
    ActionRegistry& actions = *m_ctx.actions;
    const auto act = [&actions](const char* id) { return actions.action(QLatin1String(id)); };
    const QAction* vim = act("settings.vim_mode");
    const bool vimOn = vim && vim->isChecked();

    // The checks of the Workspace actions follow the stored choice (a radio click on the
    // current entry would otherwise uncheck it).
    const auto check = [&act](const char* id, bool on) {
        if (QAction* a = act(id)) {
            const QSignalBlocker block(a);
            a->setChecked(on);
        }
    };
    check("view.show_page_navigation", shown);
    check("view.page_bar_labels", !iconsOnly);
    check("view.page_bar_icons", iconsOnly);
    check("view.page_bar_bottom", !wantMenu);
    check("view.page_bar_menu", wantMenu);
    if (QAction* menuAction = act("view.page_bar_menu")) {
        menuAction->setEnabled(menuBarSwitcherAvailable());
        menuAction->setToolTip(menuBarSwitcherAvailable()
                ? QString()
                : tr("Not available with the desktop's global menu bar."));
    }

    m_pageBar->setContextActions({act("view.page_bar_labels"), act("view.page_bar_icons"), nullptr,
        act("view.page_bar_bottom"), act("view.page_bar_menu"), nullptr,
        act("view.show_page_navigation")});
    m_pageBar->setIconsOnly(iconsOnly);
    const bool pages = shown && !inMenu;
    m_pageBar->setPagesVisible(pages);
    // Without the page buttons the bar is only there for the Vim mode line.
    m_pageBar->setVisible(pages || vimOn);

    QToolButton* switcher = m_pageBar->switcherButton();
    if (shown && inMenu) {
        if (menuBar()->cornerWidget(Qt::TopRightCorner) != switcher) {
            // No taller than the menu titles in any style, so the menu row keeps its height.
            const int cap = std::max(14, menuBar()->sizeHint().height() - 6);
            switcher->setProperty("kkMaxHeight", cap);
            switcher->setFixedHeight(cap);
            menuBar()->setCornerWidget(switcher, Qt::TopRightCorner);
        }
        switcher->show();
    } else {
        if (menuBar()->cornerWidget(Qt::TopRightCorner) == switcher) {
            menuBar()->setCornerWidget(nullptr, Qt::TopRightCorner);
            switcher->setParent(m_pageBar); // back to the bar, which deletes it
        }
        switcher->hide();
    }
}

void MainWindow::applyLocalControlPreference()
{
    if (!prefs::localControlEnabled()) {
        m_live->close();
        return;
    }
    QString error;
    if (!m_live->listen(&error))
        qCWarning(lcCore).noquote() << "local control is on but not available:" << error;
}

MainWindow::~MainWindow() = default;

BugReportDialog* MainWindow::showBugReportDialog()
{
    if (!m_bugReport) {
        m_bugReport = new BugReportDialog(bugreport::collect(), this);
        m_bugReport->setAttribute(Qt::WA_DeleteOnClose);
    }
    m_bugReport->show();
    m_bugReport->raise();
    m_bugReport->activateWindow();
    return m_bugReport;
}

void MainWindow::createBars()
{
    QWidget* parent = m_centralLayout->parentWidget();
    m_interfaceBar = new InterfaceBar(parent);
    m_pageBar = new PageBar(parent);
    m_centralLayout->insertWidget(0, m_interfaceBar);
    m_centralLayout->addWidget(m_pageBar);
}

/// Builds the pages and the page bar (at start, and again when the Resolve look is switched,
/// because the pages are laid out differently in the two looks). Everything that belongs to one
/// build is connected with m_buildScope as context, so it goes away with the pages.
void MainWindow::buildPages()
{
    AppContext& ctx = m_ctx;
    m_buildScope = new QObject(this);
    m_pageActions = new QActionGroup(this);
    m_pageActions->setExclusive(true);
    {
        // The Edit page first: the Cut, Audio and Deliver pages work with its timeline controller.
        // (Without lazyPages the Media page is made before it, as it always was.)
        Page* const mediaPage
            = m_options.lazyPages ? nullptr : createPage(QStringLiteral("media"));
        Page* const editPage = createPage(QStringLiteral("edit"));
        for (const PageSlot& slot : kPageSlots) {
            const QString actionId = QLatin1String(slot.actionId);
            if (!slot.pageId) {
                QAction* placeholder = ctx.actions->action(actionId);
                placeholder->setToolTip(
                    tr("%1 page — coming in a later version").arg(placeholder->iconText()));
                m_pageBar->addPageAction(placeholder);
                continue;
            }
            const QString pageId = QLatin1String(slot.pageId);
            if (m_options.lazyPages && pageId != QLatin1String("edit")) {
                // Only the button now; the page is built on first use or right after start-up.
                QAction* action = ctx.actions->action(actionId);
                if (!action)
                    continue;
                action->setCheckable(true);
                m_pageActions->addAction(action);
                m_pageBar->addPageAction(action);
                connect(action, &QAction::triggered, m_buildScope,
                    [this, pageId] { setCurrentPage(pageId); });
                m_deferredPages.insert(pageId, actionId);
                continue;
            }
            Page* const made = pageId == QLatin1String("edit") ? editPage
                : pageId == QLatin1String("media")             ? mediaPage
                                                               : createPage(pageId);
            addPage(made, actionId);
        }
    }
    // Right end of the page bar: Project Manager and Project Settings, where R21 has them.
    for (const auto& [id, glyph] : {std::pair {"file.project_manager", "project_home"},
             std::pair {"file.project_settings", "project_settings"}}) {
        if (QAction* a = ctx.actions->action(QLatin1String(id)))
            m_pageBar->addTrailingAction(a, QLatin1String(glyph));
    }
    connectPageSignals();
}

void MainWindow::connectPageSignals()
{
    QAction* singleViewer = m_ctx.actions->action(QStringLiteral("view.single_viewer"));
    // The page also leaves / enters the mode itself (viewer header button, restored layout).
    connect(m_editPage, &EditPage::singleViewerChanged, singleViewer, &QAction::setChecked);
    connect(m_editPage, &EditPage::viewerExpandedChanged, this, [this](bool expanded) {
        QAction* a = m_ctx.actions->action(QStringLiteral("view.expand_viewer"));
        a->setText(expanded ? tr("Shrink View") : tr("Expand View"));
        a->setIcon(kk::icon(
            expanded ? QStringLiteral("viewer_shrink") : QStringLiteral("viewer_expand")));
        a->setProperty("kkIconName",
            expanded ? QStringLiteral("viewer_shrink") : QStringLiteral("viewer_expand"));
    });
    connect(m_editPage, &EditPage::leftColumnFullHeightChanged,
        m_ctx.actions->action(QLatin1String(kFullHeightAction)), &QAction::setChecked);
    connect(m_editPage, &EditPage::rightColumnFullHeightChanged,
        m_ctx.actions->action(QLatin1String(kRightFullHeightAction)), &QAction::setChecked);
    // ---- Compositing page: a transition of the timeline opened as a node graph (spec 128) ----
    connect(m_editPage, &EditPage::openTransitionInCompositingRequested, m_buildScope,
        [this](quint64 clipId, bool head) {
            compositingPage()->openTransition(clipId, !head);
            if (currentPageId() != QLatin1String("compositing"))
                setCurrentPage(QStringLiteral("compositing"));
        });
}

Page* MainWindow::createPage(const QString& pageId)
{
    AppContext& ctx = m_ctx;
    Page* page = nullptr;
    if (pageId == QLatin1String("media")) {
        m_mediaPage = new MediaPage(ctx);
        page = m_mediaPage;
    } else if (pageId == QLatin1String("edit")) {
        m_editPage = new EditPage(ctx);
        page = m_editPage;
    } else if (pageId == QLatin1String("cut")) {
        // The Cut page edits with the Edit page's timeline controller (one tool / target state).
        m_cutPage = new CutPage(ctx, m_editPage->timeline()->controller());
        page = m_cutPage;
    } else if (pageId == QLatin1String("audio")) {
        // The Audio page too: one tool / target state for every timeline view.
        m_audioPage = new AudioPage(ctx, m_editPage->timeline()->controller());
        page = m_audioPage;
    } else if (pageId == QLatin1String("compositing")) {
        m_compositingPage = new CompositingPage(ctx);
        page = m_compositingPage;
    } else if (pageId == QLatin1String("color")) {
        m_colorPage = new ColorPage(ctx);
        page = m_colorPage;
    } else if (pageId == QLatin1String("deliver")) {
        m_deliverPage = new DeliverPage(ctx, m_editPage->timeline()->controller());
        page = m_deliverPage;
    }
    startuptrace::mark(qPrintable(QStringLiteral("MainWindow: page %1 built").arg(pageId)));
    return page;
}

void MainWindow::buildPage(const QString& pageId)
{
    const auto it = m_deferredPages.find(pageId);
    if (it == m_deferredPages.end())
        return;
    const QString actionId = it.value();
    m_deferredPages.erase(it); // addPage() sees a finished button
    Page* page = createPage(pageId);
    addPage(page, actionId);
    if (m_options.restoreLayout) {
        QSettings settings;
        settings.beginGroup(pageSettingsGroup(pageId, m_builtLook));
        restorePage(page, settings);
        settings.endGroup();
    }
    restoreTimelinePlaces(page);
}

void MainWindow::restoreTimelinePlaces(Page* page)
{
    const QVector<TimelineWidget::Place> places = m_timelinePlaces.take(page->pageId());
    const QList<TimelineWidget*> views = page->findChildren<TimelineWidget*>();
    for (qsizetype i = 0; i < std::min(places.size(), views.size()); ++i)
        views[i]->setPlace(places[i]);
}

void MainWindow::buildRemainingPages()
{
    const QStringList ids = m_deferredPages.keys();
    for (const QString& id : ids)
        buildPage(id);
}

void MainWindow::buildRemainingPagesSoon()
{
    if (m_deferredPages.isEmpty())
        return;
    QTimer::singleShot(0, this, [this] {
        // Resolve's order, one page per turn: input and painting go between them.
        for (const PageSlot& slot : kPageSlots) {
            if (slot.pageId && m_deferredPages.contains(QLatin1String(slot.pageId))) {
                buildPage(QLatin1String(slot.pageId));
                break;
            }
        }
        buildRemainingPagesSoon();
    });
}

MediaPage* MainWindow::mediaPage() const
{
    const_cast<MainWindow*>(this)->buildPage(QStringLiteral("media"));
    return m_mediaPage;
}
CutPage* MainWindow::cutPage() const
{
    const_cast<MainWindow*>(this)->buildPage(QStringLiteral("cut"));
    return m_cutPage;
}
AudioPage* MainWindow::audioPage() const
{
    const_cast<MainWindow*>(this)->buildPage(QStringLiteral("audio"));
    return m_audioPage;
}
CompositingPage* MainWindow::compositingPage() const
{
    const_cast<MainWindow*>(this)->buildPage(QStringLiteral("compositing"));
    return m_compositingPage;
}
ColorPage* MainWindow::colorPage() const
{
    const_cast<MainWindow*>(this)->buildPage(QStringLiteral("color"));
    return m_colorPage;
}
DeliverPage* MainWindow::deliverPage() const
{
    const_cast<MainWindow*>(this)->buildPage(QStringLiteral("deliver"));
    return m_deliverPage;
}

void MainWindow::addPage(Page* page, const QString& actionId)
{
    QAction* action = m_ctx.actions->action(actionId);
    if (!action)
        return;
    // A deferred page's button is in the bar (and wired) since buildPages().
    const bool buttonExists = m_pageActions->actions().contains(action);
    if (!buttonExists) {
        action->setCheckable(true);
        m_pageActions->addAction(action);
    }
    m_stack->addWidget(page);
    m_pages.append(PageEntry {page, action});
    if (!buttonExists)
        m_pageBar->addPageAction(action);
    // The layout as built is what Workspace > Reset UI Layout returns to.
    page->captureDefaultLayout();
    for (QSplitter* splitter : page->findChildren<QSplitter*>())
        connect(
            splitter, &QSplitter::splitterMoved, m_layoutSaveTimer, qOverload<>(&QTimer::start));
    const QString id = page->pageId();
    if (!buttonExists)
        connect(action, &QAction::triggered, m_buildScope, [this, id] { setCurrentPage(id); });
    connect(page, &Page::panelVisibilityChanged, this, [this, page] {
        if (m_stack->currentWidget() == page)
            syncPanelToggles();
    });
}

void MainWindow::applyStartPage()
{
    // Issue 78: a project opens on the page chosen in Preferences, or on the page it was last on.
    const QString chosen = prefs::startPage();
    const QString page = chosen == QLatin1String("last") ? m_ctx.project->lastPage() : chosen;
    if (page.isEmpty() || page == currentPageId())
        return;
    const QString remembered = m_ctx.project->lastPage();
    m_applyingStartPage = true;
    setCurrentPage(page);
    m_applyingStartPage = false;
    m_ctx.project->setLastPage(chosen == QLatin1String("last") ? remembered : page);
}

bool MainWindow::setCurrentPage(const QString& pageId)
{
    buildPage(pageId);
    for (const PageEntry& entry : std::as_const(m_pages)) {
        if (entry.page->pageId() != pageId)
            continue;
        // One media pool, as in Resolve: the page shown next shows the same bin.
        auto* from = m_stack->currentWidget()
            ? m_stack->currentWidget()->findChild<MediaPoolPanel*>()
            : nullptr;
        if (auto* to = entry.page->findChild<MediaPoolPanel*>(); from && to && from != to)
            to->setCurrentBinKey(from->currentBinKey());
        m_stack->setCurrentWidget(entry.page);
        entry.action->setChecked(true);
        syncPanelToggles();
        if (m_ctx.project && !m_applyingStartPage)
            m_ctx.project->setLastPage(pageId); // saved with the project (issue 78)
        return true;
    }
    return false;
}

QString MainWindow::currentPageId() const
{
    const auto* page = qobject_cast<const Page*>(m_stack->currentWidget());
    return page ? page->pageId() : QString();
}

Page* MainWindow::page(const QString& pageId) const
{
    const_cast<MainWindow*>(this)->buildPage(pageId);
    for (const PageEntry& entry : m_pages) {
        if (entry.page->pageId() == pageId)
            return entry.page;
    }
    return nullptr;
}

void MainWindow::discardMenus()
{
    // The menus go later (this can run from an action of one of them, e.g. the Preferences
    // dialog); until then they are out of the bar and nameless, so nothing finds them.
    const auto old = menuBar()->findChildren<QMenu*>(Qt::FindDirectChildrenOnly);
    for (QMenu* menu : old) {
        menuBar()->removeAction(menu->menuAction());
        menu->hide();
        menu->setObjectName(QString());
        const auto inner = menu->findChildren<QObject*>();
        for (QObject* child : inner)
            child->setObjectName(QString());
        menu->deleteLater();
    }
    m_pageMenu = nullptr;
}

void MainWindow::setMenuLayout(menulayout::Layout layout)
{
    if (layout == m_menuLayout && !menuBar()->actions().isEmpty())
        return;
    m_menuLayout = layout;
    buildMenus();
}

void MainWindow::buildMenus()
{
    discardMenus();
    // Menus are data (docs/archive/plan.md 5.9): each category lists action ids, separators and
    // submenu markers; nothing here knows what a menu contains.
    const ActionRegistry& registry = *m_ctx.actions;
    if (m_menuLayout == menulayout::Layout::Streamlined) {
        // The second table (src/ui/common/MenuLayouts.cpp): the same actions, arranged by task.
        for (const menulayout::Menu& spec : menulayout::streamlinedMenus()) {
            const QString title = spec.id == QLatin1String("app")
                ? QGuiApplication::applicationDisplayName()
                : spec.title;
            QMenu* menu = menuBar()->addMenu(title);
            menu->setObjectName(QStringLiteral("menu:") + spec.id);
            menu->menuAction()->setProperty("kkTitle", title);
            menulayout::fill(menu, spec.entries, *m_ctx.actions, menu->objectName());
        }
        updatePageMenu();
    } else {
        // Resolve's application menu has no Vim Mode: the switch is in Preferences > Keyboard
        // and its shortcut still works, as in the Streamlined menus (menulayout::hiddenActions()).
        static const QStringList kNotInResolveMenus{QStringLiteral("settings.vim_mode")};
        std::function<void(QMenu*, const QString&)> fillMenu;
        fillMenu = [&registry, &fillMenu](QMenu* menu, const QString& category) {
            for (const QString& id : registry.menuEntries(category)) {
                if (id == QLatin1String(ActionRegistry::kSeparator)) {
                    menu->addSeparator();
                } else if (const QString sub = ActionRegistry::submenuOf(id); !sub.isEmpty()) {
                    QMenu* submenu = menu->addMenu(registry.submenuTitle(sub));
                    submenu->setObjectName(QStringLiteral("menu:") + sub);
                    fillMenu(submenu, sub);
                } else if (!kNotInResolveMenus.contains(id)) {
                    menu->addAction(registry.action(id));
                }
            }
        };
        QStringList known;
        QMenu* helpMenu = nullptr;
        for (const MenuCategory& category : standardMenus()) {
            known.append(category.id);
            QMenu* menu = menuBar()->addMenu(category.title);
            menu->setObjectName(QStringLiteral("menu:") + category.id);
            menu->menuAction()->setProperty("kkTitle", category.title);
            fillMenu(menu, category.id);
            if (category.id == QLatin1String("help"))
                helpMenu = menu;
        }
        // Categories registered by other modules get their own menu before Help (submenu
        // categories are already shown inside their parent menu).
        for (const QString& category : registry.categories()) {
            if (known.contains(category) || registry.isSubmenu(category))
                continue;
            QString title = category;
            title[0] = title[0].toUpper();
            QMenu* menu = new QMenu(title, menuBar());
            menu->setObjectName(QStringLiteral("menu:") + category);
            menuBar()->insertMenu(helpMenu ? helpMenu->menuAction() : nullptr, menu);
            fillMenu(menu, category);
        }
    }
    // Help starts with a search over every menu (issue #77).
    MenuSearchBox::install(menuBar()->findChild<QMenu*>(QStringLiteral("menu:help")), menuBar());
    if (!menuBar()->findChild<QObject*>(QStringLiteral("MenuBarGrabGuard"))) {
        auto* guard = new MenuBarGrabGuard(menuBar());
        guard->setObjectName(QStringLiteral("MenuBarGrabGuard"));
        menuBar()->installEventFilter(guard);
    }
    updateMenuMnemonics();
    // Submenus whose entries depend on this computer or the user's files: the menu reference
    // (MenuReference.h) lists each as one row instead of its entries.
    const struct
    {
        const char* menu;
        const char* what;
    } dynamicMenus[] = {
        {"menu:file.recent",
            QT_TR_NOOP("Lists the projects opened lately, newest first; choosing one opens it.")},
        {"menu:view.guide_presets",
            QT_TR_NOOP("Lists the built-in and saved guide presets; choosing one applies it to "
                       "the viewer.")},
        {"menu:view.guide_presets_delete",
            QT_TR_NOOP("Lists the guide presets you saved; choosing one deletes it.")},
        {"menu:settings.color_scheme",
            QT_TR_NOOP("Lists the colour schemes found on this computer; choosing one changes the "
                       "colours of the whole window.")},
        {"menu:settings.style",
            QT_TR_NOOP("Lists the widget styles found on this computer; choosing one changes how "
                       "buttons and panels are drawn.")},
        {"menu:view.floating_panels",
            QT_TR_NOOP("Lists the panels of this page; choosing one opens it in its own window "
                       "or docks it again.")},
        {"menu:view.clean_feed",
            QT_TR_NOOP("Lists the screens; choosing one fills it with the picture of the timeline "
                       "and nothing else.")},
        {"menu:settings.layout_load",
            QT_TR_NOOP("Lists the saved layouts; choosing one puts the panels of every page "
                       "back as they were saved.")},
        {"menu:settings.layout_delete",
            QT_TR_NOOP("Lists the saved layouts; choosing one deletes it.")},
        {"menu:settings.layout_export",
            QT_TR_NOOP("Lists the saved layouts; choosing one writes it to a .kklayout file you "
                       "can share or copy to another computer.")},
        {"menu:settings.scripts",
            QT_TR_NOOP("Lists the scripts of the enabled plugins; choosing one runs it and shows "
                       "its output.")},
    };
    for (const auto& entry : dynamicMenus) {
        if (auto* menu = menuBar()->findChild<QMenu*>(QLatin1String(entry.menu))) {
            menu->setProperty("kkDynamicMenu", true);
            menu->menuAction()->setStatusTip(tr(entry.what));
        }
    }
    if (m_pluginHost)
        m_pluginHost->attachScriptsMenu(
            menuBar()->findChild<QMenu*>(QStringLiteral("menu:settings.scripts")));
    if (auto* floating = menuBar()->findChild<QMenu*>(QStringLiteral("menu:view.floating_panels")))
        connect(floating, &QMenu::aboutToShow, this, [this, floating] { fillFloatingMenu(floating); });
    if (auto* feed = menuBar()->findChild<QMenu*>(QStringLiteral("menu:view.clean_feed")))
        connect(feed, &QMenu::aboutToShow, this, [this, feed] { fillCleanFeedMenu(feed); });
    syncDualScreenChecks();
    attachLayoutPresetMenus(menuBar()->findChild<QMenu*>(QStringLiteral("menu:settings.layout_load")),
        menuBar()->findChild<QMenu*>(QStringLiteral("menu:settings.layout_delete")),
        menuBar()->findChild<QMenu*>(QStringLiteral("menu:settings.layout_export")));
    // File > Open Recent lists files, not registered commands: filled by ProjectController.
    if (auto* recent = menuBar()->findChild<QMenu*>(QStringLiteral("menu:file.recent")))
        m_projectController->attachRecentMenu(recent);
    // View > Guides > Load / Delete Guide Preset list preset files, not registered commands.
    ViewerOverlaySettings::instance().attachPresetMenus(
        menuBar()->findChild<QMenu*>(QStringLiteral("menu:view.guide_presets")),
        menuBar()->findChild<QMenu*>(QStringLiteral("menu:view.guide_presets_delete")));
}

void MainWindow::updatePageMenu()
{
    if (m_menuLayout != menulayout::Layout::Streamlined)
        return;
    if (m_pageMenu) {
        menuBar()->removeAction(m_pageMenu->menuAction());
        m_pageMenu->hide();
        m_pageMenu->setObjectName(QString());
        const auto inner = m_pageMenu->findChildren<QObject*>();
        for (QObject* child : inner)
            child->setObjectName(QString());
        m_pageMenu->deleteLater();
        m_pageMenu = nullptr;
    }
    const menulayout::Menu spec = menulayout::pageMenu(currentPageId());
    if (spec.id.isEmpty())
        return;
    // Before Help; the title follows the page (Cut, Nodes, Grade).
    QAction* before = nullptr;
    if (const QMenu* help = menuBar()->findChild<QMenu*>(QStringLiteral("menu:help")))
        before = help->menuAction();
    auto* menu = new QMenu(spec.title, menuBar());
    menu->setObjectName(QStringLiteral("menu:") + spec.id);
    menu->menuAction()->setProperty("kkTitle", spec.title);
    menulayout::fill(menu, spec.entries, *m_ctx.actions, menu->objectName());
    menuBar()->insertMenu(before, menu);
    m_pageMenu = menu;
    updateMenuMnemonics();
}

void MainWindow::updateMenuMnemonics()
{
    for (QAction* item : menuBar()->actions()) {
        const QString title = item->property("kkTitle").toString();
        const qsizetype amp = title.indexOf(QLatin1Char('&'));
        if (amp < 0 || amp + 1 >= title.size())
            continue;
        const QKeySequence alt(QKeyCombination(
            Qt::AltModifier, Qt::Key(QKeySequence(title.mid(amp + 1, 1).toUpper())[0].key())));
        const bool taken = !m_ctx.actions->actionForShortcut(alt).isEmpty();
        item->setText(taken ? QString(title).remove(amp, 1) : title);
    }
}

void MainWindow::buildInterfaceBar()
{
    const auto add = [this](const PanelToggle& toggle) {
        QAction* action = m_ctx.actions->action(QLatin1String(toggle.actionId));
        if (toggle.leftSide)
            m_interfaceBar->addLeftAction(action);
        else
            m_interfaceBar->addRightAction(action);
        // A drag resting on the button of a panel that takes drops opens the panel (spec 74).
        if (toggle.takesDrops)
            m_interfaceBar->enableSpringLoad(action);
        // Resolve's Color page bar also has LUTs after the Gallery and Lightbox after the Nodes.
        const QString id = QLatin1String(toggle.actionId);
        const QString extra = id == QLatin1String("view.toggle_gallery")
            ? QStringLiteral("view.show_luts")
            : id == QLatin1String("view.toggle_nodes") ? QStringLiteral("color.lightbox") : QString();
        if (!extra.isEmpty() && m_ctx.actions->contains(extra)) {
            if (toggle.leftSide)
                m_interfaceBar->addLeftAction(m_ctx.actions->action(extra));
            else
                m_interfaceBar->addRightAction(m_ctx.actions->action(extra));
        }
    };
    const bool r21 = style::resolveLook();
    for (const PanelToggle& toggle : kPanelToggles) {
        if (r21 && toggle.panel == PanelId::Gallery)
            add(toggle); // Resolve 21 puts the Gallery before the Media Pool
    }
    // Edit page: the full / half height switch of the left column, left of the Media Pool (spec 262).
    m_interfaceBar->addLeftAction(m_ctx.actions->action(QLatin1String(kFullHeightAction)));
    for (const PanelToggle& toggle : kPanelToggles) {
        // Resolve's Color page bar has no Scopes button: the panel stays in View > Panels.
        if (r21 && toggle.panel == PanelId::Scopes)
            continue;
        if (r21 && toggle.panel == PanelId::Gallery)
            continue;
        add(toggle);
    }
    // Edit page: the full / half height switch of the right column, right of the Inspector.
    m_interfaceBar->addRightAction(m_ctx.actions->action(QLatin1String(kRightFullHeightAction)));
    // Like Resolve: icon only, the icon shows the state (full height / condensed) (issue 69).
    for (const auto& [id, name] : {std::pair {kFullHeightAction, "left_column"},
             std::pair {kRightFullHeightAction, "right_column"}}) {
        QAction* a = m_ctx.actions->action(QLatin1String(id));
        const QString base = QLatin1String(name);
        const auto update = [a, base](bool full) {
            a->setIcon(kk::icon(base + (full ? QStringLiteral("_full") : QStringLiteral("_half"))));
            a->setToolTip(full ? MainWindow::tr("Full Height: the column spans the page, click for the condensed look")
                               : MainWindow::tr("Condensed: the column sits above the timeline, click for full height"));
        };
        update(a->isChecked());
        connect(a, &QAction::toggled, a, update);
        m_interfaceBar->setActionIconOnly(a);
    }
}

void MainWindow::connectAppActions()
{
    ActionRegistry& actions = *m_ctx.actions;
    Project* project = m_ctx.project;
    QUndoStack* undoStack = project->undoStack();

    // ---- View > Video Scopes: the floating scopes window (any page) ----
    if (QAction* scopes = actions.action(QStringLiteral("view.video_scopes"))) {
        connect(scopes, &QAction::toggled, this, [this, scopes](bool on) {
            if (!m_scopesWindow) {
                if (!on)
                    return;
                m_scopesWindow = new ScopesWindow(m_ctx.playback, this);
                connect(m_scopesWindow, &ScopesWindow::closed, scopes,
                    [scopes] { scopes->setChecked(false); });
            }
            m_scopesWindow->setVisible(on);
        });
    }

    // ---- Workspace > Reset UI Layout: every page back to its default panels and sizes ----
    connect(actions.action(QStringLiteral("view.reset_ui_layout")), &QAction::triggered, this,
        &MainWindow::resetUiLayout);
    connect(actions.action(QStringLiteral("view.dual_screen_on")), &QAction::triggered, this,
        [this] { setDualScreen(true); });
    connect(actions.action(QStringLiteral("view.dual_screen_off")), &QAction::triggered, this,
        [this] { setDualScreen(false); });
    connect(actions.action(QStringLiteral("view.swap_screens")), &QAction::triggered, this,
        &MainWindow::swapScreens);
    connect(actions.action(QStringLiteral("settings.layout_save")), &QAction::triggered, this,
        &MainWindow::saveLayoutPresetAsked);
    connect(actions.action(QStringLiteral("settings.layout_import")), &QAction::triggered, this,
        &MainWindow::importLayoutPresetAsked);

    // ---- Undo / redo (through Project so they are refused mid-drag) ----
    QAction* undo = actions.action(QStringLiteral("edit.undo"));
    QAction* redo = actions.action(QStringLiteral("edit.redo"));
    // An edit left open by a gesture whose mouse release never arrived would refuse every
    // undo for the rest of the session (owner report on 0.4.0: "Ctrl+Z doesn't work"). With
    // no mouse button down no gesture can be running: close it first, and say which it was.
    auto closeStale = [project] {
        if (project->isEditing() && QGuiApplication::mouseButtons() == Qt::NoButton)
            qCWarning(lcCore).noquote() << "closed an edit left open:" << project->closeStaleEdit();
    };
    connect(undo, &QAction::triggered, project, [project, closeStale] {
        closeStale();
        project->undo();
    });
    connect(redo, &QAction::triggered, project, [project, closeStale] {
        closeStale();
        project->redo();
    });
    auto updateUndo = [undo, redo, undoStack] {
        undo->setEnabled(undoStack->canUndo());
        redo->setEnabled(undoStack->canRedo());
        undo->setText(
            undoStack->canUndo() ? tr("&Undo %1").arg(undoStack->undoText()) : tr("&Undo"));
        redo->setText(
            undoStack->canRedo() ? tr("&Redo %1").arg(undoStack->redoText()) : tr("&Redo"));
    };
    connect(undoStack, &QUndoStack::indexChanged, this, updateUndo);
    connect(undoStack, &QUndoStack::cleanChanged, this, updateUndo);
    updateUndo();

    // ---- Window ----
    connect(
        actions.action(QStringLiteral("file.quit")), &QAction::triggered, this, &QWidget::close);
    QAction* fullScreen = actions.action(QStringLiteral("view.fullscreen"));
    connect(fullScreen, &QAction::triggered, this, [this](bool on) {
        if (on)
            showFullScreen();
        else
            showNormal();
    });
    connect(actions.action(QStringLiteral("view.data_burn_in")), &QAction::triggered, this,
        [this] {
            // One panel, kept beside the viewer.
            auto* dialog = findChild<BurnInDialog*>();
            if (!dialog) {
                dialog = new BurnInDialog(*m_ctx.project, m_ctx.selection, this);
                dialog->setAttribute(Qt::WA_DeleteOnClose);
            }
            dialog->show();
            dialog->raise();
        });
    QAction* boringAction = actions.action(QStringLiteral("view.boring_detector"));
    boringAction->setChecked(boring::limits().on);
    const auto repaintAll = [this] {
        for (QWidget* w : findChildren<QWidget*>())
            w->update();
    };
    connect(boringAction, &QAction::toggled, this, [repaintAll](bool on) {
        boring::Limits l = boring::limits();
        l.on = on;
        boring::setLimits(l);
        repaintAll();
    });
    connect(actions.action(QStringLiteral("view.boring_detector_limits")), &QAction::triggered,
        this, [this, repaintAll] {
            if (boring::editLimits(this))
                repaintAll();
        });
    connect(actions.action(QStringLiteral("view.viewer_zoom_fit")), &QAction::triggered, this,
        [] { ViewerPanel::zoomTargetToFit(); });
    QAction* singleViewer = actions.action(QStringLiteral("view.single_viewer"));
    connect(singleViewer, &QAction::triggered, this,
        [this](bool on) { m_editPage->setSingleViewer(on); });
    connect(actions.action(QLatin1String(kFullHeightAction)), &QAction::triggered, this,
        [this](bool on) { m_editPage->setLeftColumnFullHeight(on); });
    connect(actions.action(QLatin1String(kRightFullHeightAction)), &QAction::triggered, this,
        [this](bool on) { m_editPage->setRightColumnFullHeight(on); });
    QAction* expandViewer = actions.action(QStringLiteral("view.expand_viewer"));
    connect(expandViewer, &QAction::triggered, this,
        [this] { m_editPage->setViewerExpanded(!m_editPage->viewerExpanded()); });
    connect(actions.action(QLatin1String(kInterfaceToolbarAction)), &QAction::triggered, this,
        [this](bool on) { setInterfaceToolbarShown(on); });

    // ---- Compositing page: Clip > Open in Compositing Page (the selected clip) ----
    connect(actions.action(QStringLiteral("clip.open_in_compositing")), &QAction::triggered, this,
        [this] {
            if (currentPageId() == QLatin1String("compositing"))
                compositingPage()->openClip();
            else
                setCurrentPage(QStringLiteral("compositing"));
        });

    // ---- Help ----
    connect(actions.action(QStringLiteral("help.about")), &QAction::triggered, this, [this] {
        const QString title = tr("About %1").arg(appinfo::displayName());
        const QString text
            = tr("<h3>%1 %2</h3><p>A non-linear video editor built with Qt and FFmpeg.</p>"
                 "<p>Licensed under the GNU GPL v3 or later.</p>")
                  .arg(appinfo::displayName(), appinfo::displayVersion());
        if (m_menuLayout != menulayout::Layout::Streamlined) {
            QMessageBox::about(this, title, text);
            return;
        }
        // Streamlined: Help has no "About Qt" entry; the box offers it (spec 82).
        QMessageBox box(this);
        box.setWindowTitle(title);
        box.setText(text);
        box.setIconPixmap(windowIcon().pixmap(64, 64));
        QPushButton* aboutQt = box.addButton(tr("About Qt"), QMessageBox::ActionRole);
        box.addButton(QMessageBox::Ok);
        box.exec();
        if (box.clickedButton() == aboutQt)
            QApplication::aboutQt();
    });
    connect(actions.action(QStringLiteral("help.about_qt")), &QAction::triggered, qApp,
        &QApplication::aboutQt);
    // Help > Report a Bug or Inconsistency: the user sees what would be shared and decides.
    connect(actions.action(QStringLiteral("help.report_bug")), &QAction::triggered, this,
        [this] { showBugReportDialog(); });
    // Help > Export Log File...: says what the file holds, shows it, saves it where you choose.
    connect(actions.action(QStringLiteral("help.export_log")), &QAction::triggered, this,
        [this] { LogExportDialog::run(this); });
    // Help > Join the Community on Discord: the invite opens in the browser.
    connect(actions.action(QStringLiteral("help.community")), &QAction::triggered, this,
        [this] { guide::openUrl(QUrl(QLatin1String(appinfo::communityUrl)), this); });
    // Help > Support Kinoklip on Ko-fi: the Ko-fi page opens in the browser.
    connect(actions.action(QStringLiteral("help.support")), &QAction::triggered, this,
        [this] { guide::openUrl(QUrl(QLatin1String(support::kofiUrl)), this); });

    // ---- Fonts installed while the program runs: watched folders and a look on activation ----
    {
        auto* fontWatcher = new render::fonts::FontWatcher(render::fonts::defaultFontDirs(), this);
        connect(fontWatcher, &render::fonts::FontWatcher::fontsAdded, this, [this] {
            if (m_ctx.playback)
                m_ctx.playback->redrawStill(); // titles in a font that was missing show it now
        });
        // The fonts a single-file project carries (spec 360).
        const auto useFonts = [this] {
            if (render::fonts::useProjectFonts(m_ctx.project->fontRecords(), m_ctx.project->filePath())
                && m_ctx.playback)
                m_ctx.playback->redrawStill();
        };
        connect(m_ctx.project, &Project::projectReset, this, useFonts);
        useFonts();
        // Backup for changes the folder watch misses (a new font folder, inotify limits): look
        // again whenever Kinoklip becomes the active window, at most every 10 seconds.
        auto* sinceScan = new QElapsedTimer;
        sinceScan->start();
        connect(qApp, &QGuiApplication::applicationStateChanged, fontWatcher,
            [fontWatcher, sinceScan](Qt::ApplicationState state) {
                if (state != Qt::ApplicationActive || sinceScan->elapsed() < 10000)
                    return;
                sinceScan->restart();
                fontWatcher->reload();
            });
        connect(fontWatcher, &QObject::destroyed, [sinceScan] { delete sinceScan; });
    }

    // ---- Dialogs (src/ui/dialogs) ----
    connectDialogActions(m_ctx, this, [this] { applyStoredPreferences(); });
    connect(actions.action(QStringLiteral("help.welcome")), &QAction::triggered, this,
        [this] { showWelcome(); });
    connect(actions.action(QStringLiteral("help.command_palette")), &QAction::triggered, this,
        [this] { m_vim->openPicker(QStringLiteral("palette")); });
    connect(actions.action(QStringLiteral("help.checkupdates")), &QAction::triggered, this, [this] {
        auto* dlg = new kk::update::UpdateDialog(this);
        dlg->setAttribute(Qt::WA_DeleteOnClose);
        dlg->open();
    });
    // Opt-in only (Help > Check for Updates > "Check for updates automatically", off by default):
    // no network request is made otherwise.
    QTimer::singleShot(8000, this, [this] { kk::update::runAutoCheck(this); });
    applyRuntimePreferences(m_ctx.playback); // stored choices from start-up on
}

void MainWindow::applyStoredPreferences()
{
    if (m_autosave)
        m_autosave->setIntervalMinutes(prefs::autosaveMinutes());
    applyRuntimePreferences(m_ctx.playback);
    applyLocalControlPreference();
    if (m_ctx.media) // cache folder may have moved (Preferences > Media Storage)
        m_ctx.media->preferencesChanged();
    m_editPage->timeline()->applyPreferences(); // timeline tabs on / off
    m_editPage->mediaPool()->applyPreferences(); // default smart bins on / off
    if (m_mediaPage)
        m_mediaPage->mediaPool()->applyPreferences();
    if (m_cutPage)
        m_cutPage->mediaPool()->applyPreferences();
    if (m_compositingPage)
        m_compositingPage->mediaPool()->applyPreferences();
}

WelcomeDialog* MainWindow::showWelcome()
{
    // A window still open is raised; a closed one is replaced, so it shows what is stored now.
    for (WelcomeDialog* old : findChildren<WelcomeDialog*>()) {
        if (old->isVisible()) {
            old->raise();
            return old;
        }
        old->deleteLater();
    }
    auto* welcome = new WelcomeDialog(*m_ctx.actions, this);
    connect(welcome, &WelcomeDialog::applied, this, [this] { applyStoredPreferences(); });
    welcome->open();
    return welcome;
}

void MainWindow::connectPanelToggles()
{
    // Opened from the keyboard, a panel with a search field can take the focus there
    // (Preferences > Keyboard, off by default; spec 49.5).
    auto* shortcutWatch = new ShortcutTriggerWatch(this);
    for (const PanelToggle& toggle : kPanelToggles) {
        QAction* action = m_ctx.actions->action(QLatin1String(toggle.actionId));
        const PanelId panel = toggle.panel;
        shortcutWatch->watch(action);
        // triggered (not toggled): only user actions drive the page; syncPanelToggles() sets
        // the checked state programmatically without feedback loops.
        connect(action, &QAction::triggered, this, [this, panel, action, shortcutWatch](bool on) {
            auto* page = qobject_cast<Page*>(m_stack->currentWidget());
            if (!page)
                return;
            page->setPanelVisible(panel, on);
            if (on && shortcutWatch->firedByShortcut(action) && prefs::focusSearchOnPanelKey())
                panelsearch::focusSearch(page, panel);
        });
    }
}

void MainWindow::syncPanelToggles()
{
    const auto* page = qobject_cast<const Page*>(m_stack->currentWidget());
    for (const PanelToggle& toggle : kPanelToggles) {
        QAction* action = m_ctx.actions->action(QLatin1String(toggle.actionId));
        const bool available = page && page->hasPanel(toggle.panel);
        action->setEnabled(available);
        action->setChecked(available && page->isPanelVisible(toggle.panel));
        m_interfaceBar->setActionShown(action, available);
    }
    for (const char* id : {"view.show_luts", "color.lightbox"}) {
        if (m_ctx.actions->contains(QLatin1String(id)))
            m_interfaceBar->setActionShown(
                m_ctx.actions->action(QLatin1String(id)), page && page == m_colorPage);
    }
    QAction* fullHeight = m_ctx.actions->action(QLatin1String(kFullHeightAction));
    fullHeight->setEnabled(page == m_editPage);
    fullHeight->setChecked(m_editPage->leftColumnFullHeight());
    m_interfaceBar->setActionShown(fullHeight, page == m_editPage);
    QAction* rightFullHeight = m_ctx.actions->action(QLatin1String(kRightFullHeightAction));
    rightFullHeight->setEnabled(page == m_editPage);
    rightFullHeight->setChecked(m_editPage->rightColumnFullHeight());
    m_interfaceBar->setActionShown(rightFullHeight, page == m_editPage);
    m_ctx.actions->action(QStringLiteral("view.expand_viewer"))->setEnabled(page == m_editPage);
    QAction* singleViewer = m_ctx.actions->action(QStringLiteral("view.single_viewer"));
    singleViewer->setEnabled(page == m_editPage);
    singleViewer->setChecked(m_editPage->isSingleViewer());
}

void MainWindow::updateTitle()
{
    QString name = m_ctx.project->name();
    // A single-file project locked elsewhere or on a read-only medium (spec 39.24).
    if (m_projectController->isReadOnly())
        name = tr("%1 (Read-Only)").arg(name);
    // The active timeline's picture size and frame rate (issue 30).
    QString info;
    if (const Timeline* tl = m_ctx.project->timeline()) {
        const TimelineData& d = tl->data();
        info = QStringLiteral("%1x%2 %3 fps")
                   .arg(d.width)
                   .arg(d.height)
                   .arg(QString::number(d.fps.toDouble(), 'g', 5));
    }
    setWindowTitle(QStringLiteral("%1[*]%2 — %3 %4")
                       .arg(name, info.isEmpty() ? QString() : QStringLiteral(" - ") + info,
                           appinfo::displayName(), appinfo::displayVersion()));
    setWindowModified(m_ctx.project->isDirty());
    m_interfaceBar->setTitle(m_ctx.project->isDirty() ? name + QStringLiteral(" •") : name);
    m_interfaceBar->setTitleInfo(info);
}

void MainWindow::showRestored()
{
    if (m_geometryRestored)
        show();
    else
        showMaximized();
}

void MainWindow::dragEnterEvent(QDragEnterEvent* event)
{
    QStringList paths;
    for (const QUrl& url : event->mimeData()->urls())
        paths << url.toLocalFile();
    if ((m_pluginHost && PluginHost::hasPluginFile(paths))
        || std::any_of(paths.cbegin(), paths.cend(), &timelinefile::isTimelineFile))
        event->acceptProposedAction();
    else
        QMainWindow::dragEnterEvent(event);
}

void MainWindow::dropEvent(QDropEvent* event)
{
    QStringList paths;
    for (const QUrl& url : event->mimeData()->urls())
        paths << url.toLocalFile();
    if (m_pluginHost && m_pluginHost->installDropped(paths)) {
        event->acceptProposedAction();
        return;
    }
    QStringList timelines;
    for (const QString& path : std::as_const(paths)) {
        if (timelinefile::isTimelineFile(path))
            timelines << path;
    }
    if (timelines.isEmpty() || !m_ctx.importTimelineFile) {
        QMainWindow::dropEvent(event);
        return;
    }
    event->acceptProposedAction();
    // From the event loop: the drag's source is still waiting, and the import shows messages.
    QTimer::singleShot(0, this, [this, timelines] {
        for (const QString& path : timelines)
            m_ctx.importTimelineFile(path, importTargetBin(m_ctx));
    });
}

bool MainWindow::event(QEvent* event)
{
    if (event->type() == QEvent::StatusTip)
        return true;
    return QMainWindow::event(event);
}

void MainWindow::closeEvent(QCloseEvent* event)
{
    // `:q!` of the Vim line closes without asking (spec section 83).
    if (!property("kkDiscardOnClose").toBool() && !m_projectController->maybeSave()) {
        event->ignore();
        return;
    }
    // After a settings import the file's layout stays: this window's old one must not overwrite it.
    if (m_options.saveLayout && !settingstransfer::importPending())
        saveSettings();
    // Normal shutdown: the user saved or discarded the changes, so the autosave is obsolete
    // (one left behind means a crash, see AutosaveController).
    if (m_autosave)
        m_autosave->discard();
    event->accept();
}

void MainWindow::changeEvent(QEvent* event)
{
    QMainWindow::changeEvent(event);
    // Keep View ▸ Full Screen checked state right when the window manager changes it (Esc, ...).
    if (event->type() == QEvent::WindowStateChange)
        m_ctx.actions->action(QStringLiteral("view.fullscreen"))->setChecked(isFullScreen());
}

void MainWindow::setInterfaceToolbarShown(bool shown)
{
    m_interfaceToolbarShown = shown;
    if (m_interfaceBar)
        m_interfaceBar->setVisible(shown);
    if (QAction* a = m_ctx.actions ? m_ctx.actions->action(QLatin1String(kInterfaceToolbarAction)) : nullptr) {
        const QSignalBlocker block(a);
        a->setChecked(shown);
    }
    if (m_editPage)
        m_editPage->syncTitleFullHeightButtons();
    if (m_layoutSaveTimer)
        m_layoutSaveTimer->start();
}

void MainWindow::resetUiLayout()
{
    setInterfaceToolbarShown(true);
    buildRemainingPages();
    m_dualScreen = false;
    syncDualScreenChecks();
    for (const PageEntry& entry : std::as_const(m_pages)) {
        entry.page->dockAll();
        entry.page->resetLayout();
    }
    syncPanelToggles();
    m_layoutSaveTimer->start();
}

namespace {

/// QSettings group of layout preset @p name (the name is percent-encoded: no '/' or '\\').
QString layoutPresetGroup(const QString& name)
{
    return QStringLiteral("layoutPresets/")
        + QString::fromLatin1(name.trimmed().toUtf8().toPercentEncoding());
}

} // namespace

QStringList MainWindow::layoutPresetNames()
{
    QSettings settings;
    settings.beginGroup(QStringLiteral("layoutPresets"));
    QStringList names;
    for (const QString& group : settings.childGroups())
        names << settings.value(group + QStringLiteral("/name")).toString();
    names.removeAll(QString());
    names.sort(Qt::CaseInsensitive);
    return names;
}

bool MainWindow::saveLayoutPreset(const QString& name)
{
    buildRemainingPages();
    if (name.trimmed().isEmpty())
        return false;
    QSettings settings;
    const QString group = layoutPresetGroup(name);
    settings.remove(group);
    settings.beginGroup(group);
    settings.setValue(QStringLiteral("name"), name.trimmed());
    settings.setValue(QStringLiteral("state"), saveState());
    // The window's size and place (and whether it is maximised) belong to the layout.
    settings.setValue(QStringLiteral("geometry"), saveGeometry());
    settings.setValue(QLatin1String(kInterfaceToolbarKey), m_interfaceToolbarShown);
    for (const PageEntry& entry : m_pages) {
        settings.beginGroup(pageSettingsGroup(entry.page->pageId(), m_builtLook));
        savePage(entry.page, settings);
        settings.endGroup();
    }
    settings.endGroup();
    settings.sync();
    return true;
}

bool MainWindow::loadLayoutPreset(const QString& name)
{
    buildRemainingPages();
    QSettings settings;
    const QString group = layoutPresetGroup(name);
    if (!settings.contains(group + QStringLiteral("/name")))
        return false;
    settings.beginGroup(group);
    // Presets saved before the size and place were kept have no geometry: the window stays.
    if (const QByteArray geometry = settings.value(QStringLiteral("geometry")).toByteArray();
        !geometry.isEmpty() && !isFullScreen())
        restoreGeometry(geometry);
    restoreState(settings.value(QStringLiteral("state")).toByteArray());
    setInterfaceToolbarShown(settings.value(QLatin1String(kInterfaceToolbarKey), true).toBool());
    for (const PageEntry& entry : std::as_const(m_pages)) {
        settings.beginGroup(pageSettingsGroup(entry.page->pageId(), m_builtLook));
        restorePage(entry.page, settings);
        settings.endGroup();
    }
    settings.endGroup();
    syncPanelToggles();
    m_layoutSaveTimer->start();
    return true;
}

bool MainWindow::deleteLayoutPreset(const QString& name)
{
    QSettings settings;
    const QString group = layoutPresetGroup(name);
    if (!settings.contains(group + QStringLiteral("/name")))
        return false;
    settings.remove(group);
    return true;
}

bool MainWindow::exportLayoutPreset(const QString& name, const QString& path, QString* error)
{
    QSettings settings;
    const QString group = layoutPresetGroup(name);
    if (!settings.contains(group + QStringLiteral("/name"))) {
        if (error)
            *error = tr("There is no layout preset named “%1”.").arg(name);
        return false;
    }
    layoutpreset::Preset preset;
    preset.name = settings.value(group + QStringLiteral("/name")).toString();
    settings.beginGroup(group);
    for (const QString& key : settings.allKeys()) {
        if (key != QLatin1String("name"))
            preset.values.insert(key, settings.value(key));
    }
    settings.endGroup();
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)
        || file.write(layoutpreset::toFile(preset)) < 0) {
        if (error)
            *error = tr("The file could not be written: %1").arg(file.errorString());
        return false;
    }
    return true;
}

QString MainWindow::importLayoutPreset(const QString& path, QString* error)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        if (error)
            *error = tr("The file could not be read: %1").arg(file.errorString());
        return {};
    }
    const QByteArray data = file.read(layoutpreset::kMaxFileBytes + 1);
    const std::optional<layoutpreset::Preset> preset = layoutpreset::fromFile(data, error);
    if (!preset)
        return {};
    QSettings settings;
    const QString group = layoutPresetGroup(preset->name);
    settings.remove(group);
    settings.beginGroup(group);
    settings.setValue(QStringLiteral("name"), preset->name);
    for (auto it = preset->values.cbegin(); it != preset->values.cend(); ++it)
        settings.setValue(it.key(), it.value());
    settings.endGroup();
    settings.sync();
    return preset->name;
}

void MainWindow::exportLayoutPresetAsked(const QString& name)
{
    const QString path = platform::getSaveFileName(this, tr("Export Layout Preset"),
        tr("Layout presets (*.%1)").arg(QLatin1String(layoutpreset::kFileSuffix)),
        QStringLiteral("paths/lastLayoutDir"),
        name + QLatin1Char('.') + QLatin1String(layoutpreset::kFileSuffix));
    if (path.isEmpty())
        return;
    QString error;
    if (!exportLayoutPreset(name, path, &error))
        QMessageBox::warning(this, tr("Export Layout Preset"), error);
}

void MainWindow::importLayoutPresetAsked()
{
    const QString path = platform::getOpenFileName(this, tr("Import Layout Preset"),
        tr("Layout presets (*.%1)").arg(QLatin1String(layoutpreset::kFileSuffix)),
        QStringLiteral("paths/lastLayoutDir"));
    if (path.isEmpty())
        return;
    QString error;
    const QString name = importLayoutPreset(path, &error);
    if (name.isEmpty())
        QMessageBox::warning(this, tr("Import Layout Preset"), error);
    else
        statusBar()->showMessage(tr("Layout preset “%1” imported; choose it in Load Layout Preset.").arg(name), 6000);
}

void MainWindow::saveLayoutPresetAsked()
{
    bool ok = false;
    const QString title = tr("Save Layout as Preset");
    const QString name = QInputDialog::getText(
        this, title, tr("Name of the layout preset:"), QLineEdit::Normal, QString(), &ok)
                             .trimmed();
    if (!ok || name.isEmpty())
        return;
    if (layoutPresetNames().contains(name, Qt::CaseSensitive)
        && QMessageBox::question(this, title, tr("Replace the layout preset “%1”?").arg(name))
            != QMessageBox::Yes)
        return;
    saveLayoutPreset(name);
}

void MainWindow::attachLayoutPresetMenus(QMenu* load, QMenu* remove, QMenu* exportMenu)
{
    // Rebuilt on every opening: reflects presets saved meanwhile.
    auto fill = [this](QMenu* menu, bool removing, bool exporting = false) {
        menu->clear();
        const QStringList names = layoutPresetNames();
        if (names.isEmpty()) {
            menu->addAction(tr("No Layout Presets"))->setEnabled(false);
            return;
        }
        for (const QString& name : names) {
            QAction* a = menu->addAction(name);
            connect(a, &QAction::triggered, this, [this, name, removing, exporting] {
                if (exporting)
                    exportLayoutPresetAsked(name);
                else if (removing)
                    deleteLayoutPreset(name);
                else
                    loadLayoutPreset(name);
            });
        }
    };
    if (load)
        connect(load, &QMenu::aboutToShow, this, [load, fill] { fill(load, false); });
    if (remove)
        connect(remove, &QMenu::aboutToShow, this, [remove, fill] { fill(remove, true); });
    if (exportMenu)
        connect(exportMenu, &QMenu::aboutToShow, this, [exportMenu, fill] { fill(exportMenu, false, true); });
}

void MainWindow::fillFloatingMenu(QMenu* menu)
{
    menu->clear();
    auto* page = qobject_cast<Page*>(m_stack->currentWidget());
    if (!page)
        return;
    for (PopOut* popOut : page->popOuts()) {
        QAction* a = menu->addAction(popOut->title());
        a->setObjectName(QStringLiteral("float:") + popOut->key());
        a->setCheckable(true);
        a->setChecked(popOut->isFloating());
        connect(a, &QAction::triggered, popOut, [popOut] { popOut->toggleAction()->trigger(); });
    }
    menu->addSeparator();
    QAction* dock = menu->addAction(tr("Dock All Panels"));
    dock->setObjectName(QStringLiteral("float:dockAll"));
    connect(dock, &QAction::triggered, this, [this] { setDualScreen(false); });
}

void MainWindow::setDualScreen(bool on)
{
    buildRemainingPages();
    m_dualScreen = on;
    syncDualScreenChecks();
    // The screen the main window is not on; with one screen the viewers float over it.
    QScreen* other = screen();
    for (QScreen* candidate : QGuiApplication::screens()) {
        if (candidate != screen()) {
            other = candidate;
            break;
        }
    }
    for (const PageEntry& entry : std::as_const(m_pages)) {
        if (!on) {
            entry.page->dockAll();
            continue;
        }
        QList<PopOut*> viewers;
        for (PopOut* popOut : entry.page->popOuts()) {
            if (popOut->key().contains(QLatin1String("iewer"))
                || popOut->key() == QLatin1String("scopes"))
                viewers << popOut;
        }
        const QRect area = other->availableGeometry();
        for (int i = 0; i < viewers.size(); ++i) {
            const int width = area.width() / int(viewers.size());
            // Room for the window frame and title bar.
            viewers[i]->floatOn(
                other, QRect(area.x() + i * width, area.y() + 30, width, area.height() - 30));
        }
    }
}

void MainWindow::syncDualScreenChecks()
{
    m_ctx.actions->action(QStringLiteral("view.dual_screen_on"))->setChecked(m_dualScreen);
    m_ctx.actions->action(QStringLiteral("view.dual_screen_off"))->setChecked(!m_dualScreen);
}

void MainWindow::swapScreens()
{
    const QList<QScreen*> screens = QGuiApplication::screens();
    if (screens.size() < 2)
        return;
    const auto otherThan = [&screens](const QScreen* s) {
        return s == screens[0] ? screens[1] : screens[0];
    };
    QScreen* mainTo = otherThan(screen());
    for (const PageEntry& entry : std::as_const(m_pages)) {
        for (PopOut* popOut : entry.page->popOuts()) {
            if (popOut->isFloating() && popOut->window()->isVisible())
                popOut->moveToScreen(otherThan(popOut->window()->screen()));
        }
    }
    // Wayland compositors do not let a window place itself: there only the hint is given.
    const bool maximised = isMaximized();
    if (maximised)
        showNormal();
    const QRect from = screen()->availableGeometry();
    setScreen(mainTo);
    setGeometry(PopOut::fitToScreens(
        geometry().translated(mainTo->availableGeometry().topLeft() - from.topLeft()),
        {mainTo->availableGeometry()}));
    if (maximised)
        showMaximized();
}

void MainWindow::fillCleanFeedMenu(QMenu* menu)
{
    menu->clear();
    const bool open = m_cleanFeed && m_cleanFeed->isVisible();
    QAction* none = menu->addAction(tr("None"));
    none->setObjectName(QStringLiteral("feed:none"));
    none->setCheckable(true);
    none->setChecked(!open);
    connect(none, &QAction::triggered, this, [this] { setCleanFeed(nullptr); });
    menu->addSeparator();
    for (QScreen* s : QGuiApplication::screens()) {
        const QSize pixels = s->size() * s->devicePixelRatio();
        const QString model = s->model().isEmpty() ? s->name() : s->model();
        QString text = QStringLiteral("%1 (%2 × %3)").arg(model).arg(pixels.width()).arg(pixels.height());
        text.replace(QLatin1Char('&'), QLatin1String("&&"));
        QAction* a = menu->addAction(text);
        a->setObjectName(QStringLiteral("feed:") + s->name());
        a->setCheckable(true);
        a->setChecked(open && m_cleanFeed->screen() == s);
        connect(a, &QAction::triggered, s, [this, s] { setCleanFeed(s); });
    }
}

void MainWindow::setCleanFeed(QScreen* screen)
{
    if (!screen) {
        if (m_cleanFeed)
            m_cleanFeed->close();
    } else {
        if (!m_cleanFeed)
            m_cleanFeed = new CleanFeed(m_ctx, this);
        m_cleanFeed->showOn(screen);
    }
}

CleanFeed* MainWindow::cleanFeed() const
{
    return m_cleanFeed;
}

void MainWindow::saveSettings() const
{
    QSettings settings;
    settings.setValue(QLatin1String(kGeometryKey), saveGeometry());
    settings.setValue(QLatin1String(kStateKey), saveState());
    settings.setValue(QLatin1String(kPageKey), currentPageId());
    settings.setValue(QLatin1String(kDualScreenKey), m_dualScreen);
    settings.setValue(QLatin1String(kCleanFeedKey),
        m_cleanFeed && m_cleanFeed->isVisible() ? m_cleanFeed->screen()->name() : QString());
    settings.setValue(QLatin1String(kInterfaceToolbarKey), m_interfaceToolbarShown);
    for (const PageEntry& entry : m_pages) {
        settings.beginGroup(pageSettingsGroup(entry.page->pageId(), m_builtLook));
        savePage(entry.page, settings);
        settings.endGroup();
    }
}

void MainWindow::restoreSettings()
{
    QSettings settings;
    m_dualScreen = settings.value(QLatin1String(kDualScreenKey), false).toBool();
    // The clean feed comes back on its screen, but never over the window itself (monitor unplugged).
    const QString feedScreen = settings.value(QLatin1String(kCleanFeedKey)).toString();
    if (!feedScreen.isEmpty()) {
        QTimer::singleShot(1500, this, [this, feedScreen] {
            for (QScreen* s : QGuiApplication::screens()) {
                if (s->name() == feedScreen && s != screen() && isVisible())
                    setCleanFeed(s);
            }
        });
    }
    syncDualScreenChecks();
    m_geometryRestored = restoreGeometry(settings.value(QLatin1String(kGeometryKey)).toByteArray());
    restoreState(settings.value(QLatin1String(kStateKey)).toByteArray());
    setInterfaceToolbarShown(settings.value(QLatin1String(kInterfaceToolbarKey), true).toBool());
    for (const PageEntry& entry : std::as_const(m_pages)) {
        settings.beginGroup(pageSettingsGroup(entry.page->pageId(), m_builtLook));
        restorePage(entry.page, settings);
        settings.endGroup();
    }
    setCurrentPage(settings.value(QLatin1String(kPageKey), QStringLiteral("edit")).toString());
}

} // namespace kk
