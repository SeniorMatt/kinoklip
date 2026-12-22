// SPDX-License-Identifier: GPL-3.0-or-later
// CompositingPage — the node compositor: two viewers, time ruler and transport, the node
// editor with its tool bar, the Inspector and the Nodes library (docs/compositing-page.md).
#pragma once

#include "ui/common/Page.h"

#include <QStringList>

class QSplitter;
class QAction;
class QToolButton;

namespace kk {

class PanelFrame;

class ActionRegistry;
struct AppContext;
class CompInspector;
class CompSession;
class CompTransport;
class CompViewer;
class NodeEditor;
class KeyframesPanel;
class MediaPoolPanel;
class NodeLibraryPanel;
class SelectNodePopup;

/// Compositing page layout (a node compositor's page, own look):
/// ```
/// | Nodes   | Left viewer          | Right viewer         | Inspector |
/// | library |----------------------------------------------|           |
/// | (toggle)| time ruler + transport over the clip's frames |           |
/// |         | node tool bar                                 |           |
/// |         | node editor                                   |           |
/// ```
/// Interface bar toggles: Effects (the Nodes library), Nodes (the node editor) and Inspector.
/// Splitter sizes and panel visibility are saved like the other pages.
///
/// The page shows the composition of one clip (CompSession): on show, the selected clip on a
/// video track, else the clip under the playhead on the top video track; "Open in Compositing
/// Page" opens a specific clip. Without a clip every panel shows "Select a clip on the Edit
/// page". The comp.* commands act while the page is shown.
///
/// The Edit page's timeline is hidden here, so its editing commands (Edit, Trim, Timeline,
/// Clip and Mark menus: Delete, Copy / Paste, Blade, the number keys of the multicam angles,
/// ...) are disabled while the page is shown and enabled again when it hides, the way the Cut
/// and Audio pages switch their own commands; a key the node editor does not claim then does
/// nothing instead of changing a timeline the user cannot see. Transport and navigation,
/// undo / redo, the page keys, Open in / Reset Composition and the dialogs stay available.
///
/// Thread-safety: GUI thread only.
class CompositingPage : public Page
{
    Q_OBJECT
public:
    explicit CompositingPage(AppContext& ctx, QWidget* parent = nullptr);
    ~CompositingPage() override;

    [[nodiscard]] QString pageId() const override { return QStringLiteral("compositing"); }
    [[nodiscard]] bool hasPanel(PanelId id) const override;
    void setPanelVisible(PanelId id, bool visible) override;
    [[nodiscard]] bool isPanelVisible(PanelId id) const override;
    void saveLayout(QSettings& settings) const override;
    void restoreLayout(const QSettings& settings) override;

    /// Opens clip @p clipId (0: the clip the page would pick itself, see the class doc).
    void openClip(quint64 clipId = 0);
    /// Render Savers: renders the open composition and writes what its Saver nodes save (spec 128).
    void renderSavers();
    /// Asks for a name and saves the open transition's graph as a preset of the Effects Library
    /// (core/TransitionPresets.h); only while a transition is open.
    void saveTransitionPreset();
    /// Opens the transition stored in clip @p clipId (its transitionOut when @p tail, else its
    /// transitionIn); when the page is not shown yet, it opens when it is (spec 128).
    void openTransition(quint64 clipId, bool tail);

    [[nodiscard]] CompSession* session() const { return m_session; }
    [[nodiscard]] NodeEditor* nodeEditor() const { return m_editor; }
    [[nodiscard]] CompViewer* viewer(int index) const { return index == 0 ? m_left : m_right; }
    [[nodiscard]] CompInspector* inspector() const { return m_inspector; }
    [[nodiscard]] CompTransport* transport() const { return m_transport; }
    [[nodiscard]] NodeLibraryPanel* library() const { return m_library; }
    /// The Spline panel (interface bar "Spline") and the Keyframes panel (interface bar
    /// "Keyframes"), both off by default and shown beside the node editor.
    [[nodiscard]] KeyframesPanel* splinePanel() const { return m_spline; }
    [[nodiscard]] KeyframesPanel* keyframesPanel() const { return m_keyframes; }
    /// The page's media pool (interface bar "Media Pool", off by default): its items are
    /// dragged onto the node editor as MediaIn nodes (spec 42b.30).
    [[nodiscard]] MediaPoolPanel* mediaPool() const { return m_mediaPool; }
    [[nodiscard]] SelectNodePopup* selectNodePopup() const { return m_selectNode; }
    /// Tool bar button that adds node type @p type, or nullptr.
    [[nodiscard]] QToolButton* toolButton(const QString& type) const;

    /// Ids of the timeline commands the page disables while it is shown (see the class doc and
    /// TimelineCommandSuspension).
    [[nodiscard]] static QStringList suspendedCommandIds(const ActionRegistry& registry);
    /// Timeline menu commands the page keeps enabled (TimelineCommandSuspension's kept ids).
    [[nodiscard]] static QStringList keptCommandIds();

protected:
    void showEvent(QShowEvent* event) override;
    void hideEvent(QHideEvent* event) override;

private:
    QWidget* buildToolBar();
    void connectActions();
    void setNodeCommandsEnabled(bool enabled);
    /// Opens the "Select Node" popup over the node editor.
    void showSelectNode();
    /// "Make Macro..." (spec 120): opens the controls dialog for group @p group; Ok makes the
    /// macro (one undo step). The dialog does not block: it is a child named "MakeMacroDialog".
    void makeMacro(quint64 group);
    /// "Save Macro as Title...": asks for the title's name (a child QInputDialog named
    /// "SaveMacroDialog"), writes the macro file; the Effects Library lists it at once.
    void saveMacro(quint64 group);

    AppContext& m_ctx;
    CompSession* m_session = nullptr;
    QAction* m_renderSavers = nullptr;
    QAction* m_savePreset = nullptr; ///< "Save Transition Preset", enabled for a transition
    quint64 m_pendingTransitionClip = 0; ///< openTransition() before the page was shown
    bool m_pendingTransitionTail = false;
    CompViewer* m_left = nullptr;
    CompViewer* m_right = nullptr;
    CompTransport* m_transport = nullptr;
    NodeEditor* m_editor = nullptr;
    PanelFrame* m_nodesFrame = nullptr;
    QWidget* m_nodeArea = nullptr; ///< tool bar + node editor (the "Nodes" panel)
    CompInspector* m_inspector = nullptr;
    NodeLibraryPanel* m_library = nullptr;
    MediaPoolPanel* m_mediaPool = nullptr;
    QSplitter* m_leftColumn = nullptr; ///< media pool | library (hidden when both are)
    void updateLeftColumn();
    void floatingChanged() override
    {
        updateLeftColumn();
        updateNodeRow();
    }
    SelectNodePopup* m_selectNode = nullptr;
    QWidget* m_toolBar = nullptr;
    QSplitter* m_columns = nullptr; ///< left column | centre | inspector
    QSplitter* m_centre = nullptr; ///< viewers + transport | node row
    QSplitter* m_nodeRow = nullptr; ///< node area | Spline | Keyframes (hidden when all are)
    KeyframesPanel* m_spline = nullptr;
    KeyframesPanel* m_keyframes = nullptr;
    void updateNodeRow();
    QSplitter* m_viewers = nullptr; ///< left | right viewer
};

} // namespace kk
