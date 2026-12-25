// SPDX-License-Identifier: GPL-3.0-or-later
// MainWindow — menu bar, interface toolbar, page stack and page bar.
#pragma once

#include "ui/common/MenuLayouts.h"
#include "ui/common/Page.h"
#include "ui/timeline/TimelineWidget.h"

#include <functional>

#include <QHash>
#include <QMainWindow>
#include <QPointer>
#include <QVector>

class QAction;
class QActionGroup;
class QMenu;
class QScreen;
class QStackedWidget;
class QVBoxLayout;
class QTimer;

namespace kk {

struct AppContext;
class AutosaveController;
class BugReportDialog;
class DeliverPage;
class AudioPage;
class ColorPage;
class CompositingPage;
class ScopesWindow;
class CleanFeed;
class CutPage;
class EditPage;
class HelpController;
class InterfaceBar;
class MediaPage;
class PageBar;
class ProjectController;
class ViewerTransport;
class WelcomeDialog;
class VimController;
class PluginHost;
namespace live {
class LiveServer;
}

/// Options for special runs (screenshots, tests).
struct MainWindowOptions
{
    bool restoreLayout = true; ///< restore geometry/splitters/panels from QSettings
    bool saveLayout = true; ///< save them again on close
    bool autosave = true; ///< run the AutosaveController
    /// Build only the Edit page now; the others on first use or one per event-loop turn after
    /// buildRemainingPagesSoon() (faster start). Every accessor and page() builds on demand.
    bool lazyPages = false;
};

/// The application window.
///
/// Layout: menu bar (built from the ActionRegistry) / InterfaceBar (panel toggles + project
/// name) / QStackedWidget of Pages / PageBar. Pages are registered with addPage(), which is the
/// extension point for new pages (see src/app/readme.md).
class MainWindow : public QMainWindow
{
    Q_OBJECT
public:
    /// Builds the window, the standard pages and menus; connects the app-level actions.
    explicit MainWindow(
        AppContext& ctx, const MainWindowOptions& options = {}, QWidget* parent = nullptr);
    ~MainWindow() override;

    /// Adds @p page to the stack and binds it to the checkable page action @p actionId
    /// (its button appears in the page bar). Takes ownership.
    void addPage(Page* page, const QString& actionId);
    /// Switches to the page with Page::pageId() == @p pageId. Returns false if unknown.
    bool setCurrentPage(const QString& pageId);
    /// Id of the visible page.
    [[nodiscard]] QString currentPageId() const;
    /// Page with id @p pageId, or nullptr.
    [[nodiscard]] Page* page(const QString& pageId) const;

    [[nodiscard]] MediaPage* mediaPage() const;
    [[nodiscard]] CutPage* cutPage() const;
    [[nodiscard]] AudioPage* audioPage() const;
    [[nodiscard]] EditPage* editPage() const { return m_editPage; }
    [[nodiscard]] CompositingPage* compositingPage() const;
    /// Builds every page that lazyPages left for later (one per event-loop turn).
    void buildRemainingPagesSoon();
    /// Builds them now.
    void buildRemainingPages();
    /// True while pages are still waiting to be built (lazyPages).
    [[nodiscard]] bool hasUnbuiltPages() const { return !m_deferredPages.isEmpty(); }
    [[nodiscard]] ColorPage* colorPage() const;
    /// The Video Scopes window (View > Video Scopes), created on first use; may be null.
    [[nodiscard]] ScopesWindow* scopesWindow() const { return m_scopesWindow; }
    [[nodiscard]] DeliverPage* deliverPage() const;
    [[nodiscard]] ProjectController* projectController() const { return m_projectController; }
    /// The local control server (Preferences > Local Control); never null, listens only while
    /// the preference is on.
    [[nodiscard]] live::LiveServer* liveServer() const { return m_live; }
    /// The vim key layer and its `:` command line (active only with the Vim keyboard profile).
    [[nodiscard]] VimController* vimController() const { return m_vim; }
    /// Plugin presets, scripts and dropped .kkplugin files (app/PluginHost.h).
    [[nodiscard]] PluginHost* pluginHost() const { return m_pluginHost; }
    /// Starts or stops the local control server to match Preferences > Local Control. Called
    /// at start-up and when the preferences were saved.
    void applyLocalControlPreference();
    /// The in-app help (F1, Help > Guide).
    [[nodiscard]] HelpController* helpController() const { return m_help; }
    /// Help > Report a Bug or Inconsistency…: shows (or raises) the report dialog, with the
    /// system information read now (bugreport::collect(), in memory only).
    BugReportDialog* showBugReportDialog();
    /// The application objects this window was built with.
    [[nodiscard]] AppContext& context() const { return m_ctx; }

    /// Shows the window: restored geometry if available, otherwise maximised.
    void showRestored();

    /// Opens the welcome window (Help > Welcome, and the first start): not blocking, closes
    /// itself; its choices are applied to this window through the same code as Preferences.
    /// A window that is already open is raised and returned.
    WelcomeDialog* showWelcome();

    /// The page bar (Workspace > Show Page Navigation, Page Bar; the switcher button of the
    /// menu-bar placement belongs to it).
    [[nodiscard]] PageBar* pageBar() const { return m_pageBar; }
    /// True when the page switcher can sit in the menu bar: not with a global (native) menu bar,
    /// which has no room for widgets.
    [[nodiscard]] bool menuBarSwitcherAvailable() const;
    /// Applies the stored page navigation settings (shown, icons only, placement) to the bars.
    void applyPageBarMode();

    /// The arrangement of the menu bar in use (Preferences > UI Settings > Menu layout).
    [[nodiscard]] menulayout::Layout menuLayout() const { return m_menuLayout; }
    /// Rebuilds the menu bar in @p layout at once, without touching the stored preference
    /// (the menu reference writes both). Shortcuts and check states live in the actions, so
    /// they carry over.
    void setMenuLayout(menulayout::Layout layout);

    /// Workspace > Layout Presets: names of the saved layouts, sorted.
    [[nodiscard]] static QStringList layoutPresetNames();
    /// Keeps the panels, their visibility and splitter sizes of every page under @p name
    /// (replaces a preset of that name). False for an empty name.
    bool saveLayoutPreset(const QString& name);
    /// Workspace > Dual Screen: on, the viewers and scopes of every page float on the second
    /// screen (the timeline and the pool stay); off, every panel docks again.
    void setDualScreen(bool on);
    [[nodiscard]] bool isDualScreen() const { return m_dualScreen; }
    /// Workspace > Dual Screen > Swap Screens.
    void swapScreens();
    /// Workspace > Video Clean Feed: the program picture alone fills @p screen; null closes it.
    void setCleanFeed(QScreen* screen);
    [[nodiscard]] CleanFeed* cleanFeed() const;
    /// Applies the saved layout @p name to every page. False when there is none.
    bool loadLayoutPreset(const QString& name);
    /// Workspace > Show Interface Toolbar: shows or hides the bar at the top of the window; saved
    /// with the layout (spec 272).
    void setInterfaceToolbarShown(bool shown);
    [[nodiscard]] bool interfaceToolbarShown() const { return m_interfaceToolbarShown; }
    /// Removes the saved layout @p name. False when there is none.
    static bool deleteLayoutPreset(const QString& name);
    /// Writes the saved layout @p name to the .kklayout file @p path (to share it or move it to
    /// another computer). False with @p error set when there is no such layout or the file
    /// cannot be written.
    static bool exportLayoutPreset(const QString& name, const QString& path, QString* error = nullptr);
    /// Saves the layout in the .kklayout file @p path under its own name (replacing a layout of
    /// that name). Returns the name, empty with @p error set when the file is not a layout preset.
    static QString importLayoutPreset(const QString& path, QString* error = nullptr);

protected:
    /// Ignores the status tips of menu entries: the bar is for messages only (#116).
    bool event(QEvent* event) override;
    void closeEvent(QCloseEvent* event) override;
    void changeEvent(QEvent* event) override;
    /// A .kkplugin file dropped on the window installs the plugin (Preferences > Plugins).
    void dragEnterEvent(QDragEnterEvent* event) override;
    void dropEvent(QDropEvent* event) override;

signals:
    /// The pages were built again after the Resolve look was switched.
    void looksRebuilt();

private:
    /// Re-reads the stored preferences into the running window (after Preferences or the
    /// welcome window saved).
    void applyStoredPreferences();

    struct PageEntry
    {
        Page* page;
        QAction* action;
    };

    /// Makes the page @p pageId (no-op if built or unknown); its button is in the bar already.
    void buildPage(const QString& pageId);
    /// Switches to the page the open project should show (Preferences > Open projects on).
    void applyStartPage();
    bool m_applyingStartPage = false;
    /// Constructs the page object (and sets its member); the caller adds it with addPage().
    Page* createPage(const QString& pageId);

    void buildMenus();
    /// Removes the menus of the menu bar (deleted later: this may run from one of them).
    void discardMenus();
    /// Streamlined layout: the menu of the page shown (Cut, Nodes, Grade), none on other pages.
    void updatePageMenu();
    /// Creates the interface bar and the page bar in the central layout.
    void createBars();
    /// Creates the pages, the page bar entries and what is connected to them.
    void buildPages();
    void connectPageSignals();
    /// Builds the pages again after the Resolve look was switched.
    void rebuildForLook();
    /// Drops the Alt+letter mnemonic of a menu bar title whose Alt+letter is a keyboard
    /// shortcut (Alt+V Paste Attributes, Alt+F Find in Media Pool, Alt+M Delete Marker), so the
    /// shortcut wins instead of both being ignored as ambiguous (spec 23.9).
    void updateMenuMnemonics();
    void buildInterfaceBar();
    void connectAppActions();
    /// Connects the Workspace actions of the page bar once; applyPageBarMode() does the rest.
    void connectPageBarActions();
    void connectPanelToggles();
    void syncPanelToggles();
    void updateTitle();
    /// Workspace > Reset UI Layout (Page::resetLayout() on every page).
    void resetUiLayout();
    /// Workspace > Floating Panels: the current page's panels, checked while they float.
    void fillFloatingMenu(QMenu* menu);
    /// Workspace > Video Clean Feed: None and the screens of this computer.
    void fillCleanFeedMenu(QMenu* menu);
    void syncDualScreenChecks();
    /// Workspace > Layout Presets > Save Layout as Preset…: asks for a name, then saves.
    void saveLayoutPresetAsked();
    /// Workspace > Layout Presets > Export Layout Preset > <name>: asks for the file.
    void exportLayoutPresetAsked(const QString& name);
    /// Workspace > Layout Presets > Import Layout Preset…: asks for the file.
    void importLayoutPresetAsked();
    /// Fills Workspace > Layout Presets > Load / Delete / Export when they open.
    void attachLayoutPresetMenus(QMenu* load, QMenu* remove, QMenu* exportMenu);
    void saveSettings() const;
    void restoreSettings();

    AppContext& m_ctx;
    MainWindowOptions m_options;
    InterfaceBar* m_interfaceBar = nullptr;
    bool m_interfaceToolbarShown = true;
    bool m_dualScreen = false;
    QPointer<CleanFeed> m_cleanFeed;
    QStackedWidget* m_stack = nullptr;
    PageBar* m_pageBar = nullptr;
    QActionGroup* m_pageActions = nullptr;
    menulayout::Layout m_menuLayout = menulayout::Layout::Resolve;
    QPointer<QMenu> m_pageMenu;
    QVector<PageEntry> m_pages;
    /// Zoom and position of each page's timelines while the look switch builds the pages again.
    QHash<QString, QVector<TimelineWidget::Place>> m_timelinePlaces;
    void restoreTimelinePlaces(Page* page);
    QHash<QString, QString> m_deferredPages; ///< page id -> action id, pages not built yet
    MediaPage* m_mediaPage = nullptr;
    CutPage* m_cutPage = nullptr;
    AudioPage* m_audioPage = nullptr;
    EditPage* m_editPage = nullptr;
    CompositingPage* m_compositingPage = nullptr;
    ColorPage* m_colorPage = nullptr;
    ScopesWindow* m_scopesWindow = nullptr;
    QPointer<BugReportDialog> m_bugReport;
    DeliverPage* m_deliverPage = nullptr;
    ProjectController* m_projectController = nullptr;
    AutosaveController* m_autosave = nullptr;
    live::LiveServer* m_live = nullptr;
    VimController* m_vim = nullptr;
    PluginHost* m_pluginHost = nullptr;
    HelpController* m_help = nullptr;
    ViewerTransport* m_transport = nullptr; ///< routes transport actions to the active viewer
    bool m_geometryRestored = false;
    QVBoxLayout* m_centralLayout = nullptr;
    QObject* m_buildScope = nullptr; ///< context of the connections of one build of the pages
    bool m_builtLook = false; ///< the Resolve look the pages were built for
    std::function<void()> m_makeVim;
    QTimer* m_layoutSaveTimer = nullptr; ///< stores the layout after a splitter drag
};

} // namespace kk
