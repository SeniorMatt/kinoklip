// SPDX-License-Identifier: GPL-3.0-or-later
// ProjectManagerWindow — the Project Manager: browse, organise and open the library's projects.
#pragma once

#include <QDialog>
#include <QStringList>

#include <functional>

class QAbstractItemView;
class QComboBox;
class QHBoxLayout;
class QLabel;
class QLineEdit;
class QListView;
class QListWidget;
class QModelIndex;
class QPushButton;
class QSlider;
class QStackedWidget;
class QToolButton;
class QTreeView;

namespace kk {

class ProjectCardDelegate;
class ProjectLibrary;
class ProjectLibraryModel;
class ProjectSortProxy;

/// The Project Manager window (File > Project Manager, Shift+1; shown at start-up).
///
/// Left: the places (the project library, Recent Projects). Top: the folder path (each part
/// is a button and a drop target), search, sort (name / date, order), cards or list, card
/// size. Middle: the projects and folders of the shown folder as cards (ProjectCardDelegate)
/// or as a list with sortable columns, over one ProjectLibraryModel + ProjectSortProxy.
/// Bottom: Import, Export, New Folder, New Project, Open.
///
/// Opening goes through openRequested(): the window asks the switch guard first (the editor's
/// "save changes?" prompt) and only emits when the user did not cancel; the receiver opens the
/// project and closes the window. Every action is a public slot (dialogs) with a dialog-free
/// variant for tests. Keys: Enter opens, Delete moves to the trash, F2 renames, Backspace goes
/// up a folder. Non-modal by itself (show(); the caller sets the modality), so start-up and
/// tests never block on it.
class ProjectManagerWindow : public QDialog
{
    Q_OBJECT
public:
    /// @p library must outlive the window.
    explicit ProjectManagerWindow(ProjectLibrary* library, QWidget* parent = nullptr);
    ~ProjectManagerWindow() override;

    /// Called before a project is opened or created; returns false to stay (the user
    /// cancelled the "save changes?" prompt). Receives the window as the dialog parent.
    void setSwitchGuard(std::function<bool(QWidget*)> guard) { m_guard = std::move(guard); }
    /// The project open in the editor (marked "Open", cannot be deleted / renamed / moved).
    void setOpenProjectPath(const QString& path);
    /// Recent projects (File > Open Recent's list), shown under Recent Projects.
    void setRecentProjects(const QStringList& paths);
    /// Puts @p banner (owned by the window from now on) above everything else, e.g. the
    /// first start's keyboard preset choice (KeymapChoiceBanner).
    void setTopBanner(QWidget* banner);

    /// Shows the library folder @p folder (absolute; empty = the library root).
    void showFolder(const QString& folder = {});
    /// Shows the Recent Projects list.
    void showRecent();

    // ---- More than one project library (spec 198) ----

    /// Adds the folder @p root as a project library of its own (listed under Project Library
    /// in the places; remembered in the settings). Returns its index, or -1 for a folder that
    /// does not exist; a folder that is a library already returns that library's index.
    int addLibrary(const QString& root);
    /// Removes library @p index (the first, the main one from Preferences, stays). The folder
    /// and its projects are not touched.
    bool removeLibrary(int index);
    /// Shows library @p index (its root folder).
    void selectLibrary(int index);
    [[nodiscard]] int libraryCount() const { return int(m_libraries.size()); }
    [[nodiscard]] int currentLibraryIndex() const { return m_current; }
    [[nodiscard]] ProjectLibrary* libraryAt(int index) const
    {
        return m_libraries.at(size_t(index));
    }

    /// Open in a New Window: starts another Kinoklip with @p path (a project, not a folder).
    /// The launcher can be replaced (tests); the default starts this program (the AppImage
    /// itself when run from one) detached.
    bool openInNewWindow(const QString& path);
    void setNewWindowLauncher(std::function<bool(const QString& path)> launcher)
    {
        m_launcher = std::move(launcher);
    }
    /// Card (true) or list view.
    void setCardView(bool cards);
    [[nodiscard]] bool isCardView() const;
    /// Sorts by @p column (ProjectLibraryModel::Column) in @p order.
    void sortBy(int column, Qt::SortOrder order);
    /// Search text (filters by name).
    void setSearchText(const QString& text);

    /// Paths of the selected rows (in view order).
    [[nodiscard]] QStringList selectedPaths() const;
    /// Selects @p path (and makes it current); false if it is not shown.
    bool selectPath(const QString& path);

    // ---- Dialog-free operations (also used by the slots below) ----

    /// Creates a project named @p name of kind @p kindId (empty = NewProjectDialog's
    /// preferred kind) in the shown folder and asks to open it.
    QString createProject(const QString& name, const QString& kindId = {});
    /// Creates a folder named @p name in the shown folder.
    QString createFolder(const QString& name);
    /// Moves @p paths to the trash, after a confirmation when @p ask is set.
    bool trash(const QStringList& paths, bool ask);
    /// Removes @p paths from the Recent Projects list (files stay); the open project is
    /// refused. Cached posters of missing projects are dropped. Emits recentRemoved().
    bool removeFromRecent(const QStringList& paths);
    /// Opens @p path: a folder is entered, a project is requested (switch guard first).
    void openPath(const QString& path);

    [[nodiscard]] ProjectLibrary* library() const { return m_library; }
    [[nodiscard]] ProjectLibraryModel* model() const { return m_model; }
    [[nodiscard]] ProjectSortProxy* proxy() const { return m_proxy; }
    [[nodiscard]] QListView* cardView() const { return m_cardView; }
    [[nodiscard]] QTreeView* listView() const { return m_listView; }
    [[nodiscard]] ProjectCardDelegate* cardDelegate() const { return m_delegate; }
    [[nodiscard]] QSlider* cardSizeSlider() const { return m_sizeSlider; }

public slots:
    void newProject(); ///< asks for the name and the kind (NewProjectDialog)
    void newFolder(); ///< asks for the name
    void openSelected(); ///< the current item
    void renameSelected(); ///< inline editor on the current item
    void duplicateSelected();
    void deleteSelected(); ///< to the trash, with confirmation; missing projects leave Recent
    void removeSelectedFromRecent();
    void showSelectedInFileManager(); ///< the current item, or the shown folder
    /// Restore Project Archive into the shown folder of the library (spec 378).
    void restoreArchive();
    void importProject(); ///< file dialog, copies into the shown folder
    void exportSelected(); ///< save dialog (either kind; another kind converts)
    /// Export as a single file: the save dialog offers `.kinoklip` first (Pack).
    void exportAsSingleFile();
    void goUp(); ///< parent folder (not above the library root)
    /// Back / forward through the folders and lists shown (the mouse buttons 4 and 5).
    void goBack() { navigateHistory(-1); }
    void goForward() { navigateHistory(1); }

signals:
    /// The remaining Recent Projects list after removeFromRecent() (to be stored).
    void recentRemoved(const QStringList& remaining);
    /// The user chose to open @p path (the switch guard already agreed).
    void openRequested(const QString& path);
    /// Project Settings for the open project.
    void projectSettingsRequested();

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;
    void closeEvent(QCloseEvent* event) override;

private:
    void buildUi();
    void rebuildCrumbs();
    void updateActions();
    void showContextMenu(QAbstractItemView* view, const QPoint& pos);
    void applyCardWidth(int width);
    void reportError(const QString& message);
    /// Export with the save dialog offering @p singleFile's kind first.
    void exportProject(bool singleFile);
    void saveSettings() const;
    void restoreSettings();
    [[nodiscard]] QAbstractItemView* activeView() const;
    [[nodiscard]] QString currentPath() const;

    ProjectLibrary* m_library;
    std::vector<ProjectLibrary*> m_libraries; ///< the main one first, then the added ones
    std::vector<std::unique_ptr<ProjectLibrary>> m_ownedLibraries; ///< the added ones
    int m_current = 0; ///< index in m_libraries of the shown one
    QString m_openPath;
    std::function<bool(const QString&)> m_launcher;
    void rebuildPlaces();
    [[nodiscard]] int recentRow() const { return int(m_libraries.size()); }
    ProjectLibraryModel* m_model = nullptr;
    ProjectSortProxy* m_proxy = nullptr;
    ProjectCardDelegate* m_delegate = nullptr;
    std::function<bool(QWidget*)> m_guard;
    QStringList m_recent;
    QStringList m_history; ///< shown places: a folder path, or kRecentPlace
    int m_historyPos = -1;
    bool m_navigating = false;
    void recordPlace(const QString& place);
    void navigateHistory(int direction);

    QListWidget* m_places = nullptr;
    QToolButton* m_upButton = nullptr;
    QWidget* m_crumbs = nullptr;
    QHBoxLayout* m_crumbLayout = nullptr;
    QLineEdit* m_search = nullptr;
    QComboBox* m_sortCombo = nullptr;
    QToolButton* m_orderButton = nullptr;
    QToolButton* m_cardsButton = nullptr;
    QToolButton* m_listButton = nullptr;
    QSlider* m_sizeSlider = nullptr;
    QStackedWidget* m_views = nullptr;
    QListView* m_cardView = nullptr;
    QTreeView* m_listView = nullptr;
    QLabel* m_status = nullptr;
    QPushButton* m_importButton = nullptr;
    QPushButton* m_exportButton = nullptr;
    QPushButton* m_newFolderButton = nullptr;
    QPushButton* m_newProjectButton = nullptr;
    QPushButton* m_openButton = nullptr;
};

} // namespace kk
