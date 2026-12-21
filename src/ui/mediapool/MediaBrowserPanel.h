// SPDX-License-Identifier: GPL-3.0-or-later
// MediaBrowserPanel — file-system browser of the Media page: places, folder tree, media file
// list and "Add to Media Pool".
#pragma once

#include "ui/common/PanelFrame.h"

#include <QModelIndexList>
#include <QStringList>

class QAction;
class QLineEdit;
class QListView;
class QSlider;
class QStackedWidget;
class QToolButton;
class QObject;
class QSplitter;
class QFileSystemModel;
class QSortFilterProxyModel;
class QTreeView;

namespace kk {

struct AppContext;
class CloneToolDialog;

/// Browses the local file system (Media page, left column).
///
/// - Resolve 21 arrangement: the title bar holds the toolbar (folder list toggle, back /
///   forward, the current folder as the title, thumbnail size, sort, thumbnail / list view,
///   search, "..." with the places, Add to Media Pool and Clone Tool); below it the folder tree
///   (250 px) and the clip browser (thumbnails 112 x 63 px, or a list with size and date).
/// - Selecting a folder lists its media files (only importable extensions,
///   see mediaFileNamePatterns()).
/// - Selecting a file emits fileSelected() (preview); double-click, the button or the context
///   menu adds the selected files to the media pool (one undo step).
/// - The folder tree's context menu adds a whole folder: "Add Folder into Media Pool" (its own
///   files) and "Add Folder and Subfolders into Media Pool (Create Bins)" (FolderImport.h).
///
/// Both QFileSystemModels read the disk on Qt's own worker thread, so the GUI never blocks.
/// Thread-safety: GUI thread only.
class MediaBrowserPanel : public PanelFrame
{
    Q_OBJECT
public:
    /// Creates the browser rooted at the user's home directory.
    MediaBrowserPanel(AppContext& ctx, QWidget* parent = nullptr);

    /// Changes the root of the folder tree (and lists that folder).
    void setRootPath(const QString& path);
    /// Lists the media files of folder @p path (selects it in the tree if visible).
    void showFolder(const QString& path);
    /// Folder whose files are listed.
    [[nodiscard]] QString currentFolder() const { return m_folder; }
    /// Steps through the folders shown before (-1) or after (+1), like a file manager; the
    /// mouse back / forward buttons over the panel do the same (spec 89.16).
    void navigateHistory(int direction);
    /// Absolute paths of the selected files.
    [[nodiscard]] QStringList selectedFiles() const;
    /// The selected rows (first column), whichever view made the selection.
    [[nodiscard]] QModelIndexList selectedRows() const;
    /// Imports the selected files into the media pool (the import target bin,
    /// importTargetBin()). Returns the new media ids.
    QStringList addSelectedToMediaPool();
    /// Imports folder @p path into the media pool (the import target bin, importTargetBin()):
    /// only its own files, or with @p withSubfolders its subfolders too, as a bin named after
    /// it with sub-bins. One undo step. Returns the new media ids.
    QStringList addFolderToMediaPool(const QString& path, bool withSubfolders);
    /// Media page > Clone Tool: shows the clone dialog (made on first use) with @p sourceFolder
    /// as a source when it is a folder.
    void openCloneTool(const QString& sourceFolder = {});
    [[nodiscard]] CloneToolDialog* cloneDialog() const { return m_cloneDialog; }

signals:
    /// A file was selected (e.g. to preview it in the viewer).
    void fileSelected(const QString& path);

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;
    void changeEvent(QEvent* event) override;

private:
    void updateButton();
    void applyPosterWidth(int width);
    void applyViewColors();

    AppContext& m_ctx;
    QAction* m_clone = nullptr;
    CloneToolDialog* m_cloneDialog = nullptr;
    QToolButton* m_back = nullptr;
    QToolButton* m_forward = nullptr;
    QToolButton* m_gridButton = nullptr;
    QToolButton* m_listButton = nullptr;
    QSlider* m_zoom = nullptr;
    QLineEdit* m_search = nullptr;
    QStackedWidget* m_stack = nullptr;
    QSplitter* m_split = nullptr;
    QListView* m_thumbs = nullptr;
    QObject* m_tiles = nullptr; ///< the thumbnail delegate
    QFileSystemModel* m_dirs = nullptr;
    QFileSystemModel* m_files = nullptr;
    QSortFilterProxyModel* m_filesProxy = nullptr; ///< hides folders from the file list
    QTreeView* m_tree = nullptr;
    QTreeView* m_list = nullptr;
    QAction* m_add = nullptr;
    QString m_folder;
    QStringList m_history; ///< folders shown, oldest first
    int m_historyPos = -1;
    bool m_navigating = false;
};

} // namespace kk
