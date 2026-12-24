// SPDX-License-Identifier: GPL-3.0-or-later
// EditPage — the main editing page, laid out like PLAN §4 with nested splitters.
#pragma once

#include "ui/common/Page.h"

#include <QList>
#include <QMap>
#include <QStringList>

class QAction;
class QMenu;
class QSplitter;
class QToolButton;

namespace kk {

struct AppContext;
class EditIndexPanel;
class EffectsLibraryPanel;
class InspectorPanel;
class KeyframesPanel;
class MediaPoolPanel;
class MetadataPanel;
class OnlineResourcesPanel;
class PanelFrame;
class TimecodeEntry;
class TimelinePanel;
class TranscriptPanel;
class ViewerPanel;

/// Edit page layout:
/// ```
/// | Media Pool / Effects / Edit Index | Source | Timeline viewer | Inspector / Metadata |
/// |                 Timeline                                      |       Mixer          |
/// ```
/// Toggleable panels are shown/hidden from the interface toolbar; a column disappears when all
/// its panels are hidden. "Single viewer" mode hides the source viewer.
///
/// The Keyframes panel docks as a full-width row between the viewers and the timeline (a third
/// pane of the main vertical splitter) or floats in its own window (setKeyframesFloating(), the
/// panel's title-bar button); closing that window docks it again (spec 320), and it persists with the
/// window. Dock state, window geometry and the panel's own splitters persist with the layout.
class EditPage : public Page
{
    Q_OBJECT
public:
    /// Builds the page and all its panels.
    EditPage(AppContext& ctx, QWidget* parent = nullptr);

    [[nodiscard]] QString pageId() const override { return QStringLiteral("edit"); }
    [[nodiscard]] bool hasPanel(PanelId id) const override { return m_panels.contains(id); }
    void setPanelVisible(PanelId id, bool visible) override;
    [[nodiscard]] bool isPanelVisible(PanelId id) const override;
    void saveLayout(QSettings& settings) const override;
    void restoreLayout(const QSettings& settings) override;
    /// Workspace > Reset UI Layout: the default panels, dual viewers, docked Keyframes and the
    /// default proportions for the current size (which follow resizes again).
    void resetLayout() override;

    /// Single viewer mode (Resolve's Workspace > Single Viewer Mode): one viewer gets the
    /// width of both. It shows the timeline, or the source clip after one was opened (media pool
    /// double-click, match frame); Q switches between the two, activating the timeline viewer
    /// (e.g. by clicking in the timeline) shows the timeline. Persisted with the layout.
    void setSingleViewer(bool single);
    /// Find in Media Pool: selects the media pool item of the selected timeline clip (else the
    /// top clip under the playhead). False when there is no such clip / item.
    bool findInMediaPool();
    /// True in single-viewer mode.
    [[nodiscard]] bool isSingleViewer() const;
    /// Single mode: true if the one viewer shows the source clip (false: the timeline).
    [[nodiscard]] bool singleViewerShowsSource() const;
    /// The viewer mode buttons at the right of the viewer headers (source, timeline).
    [[nodiscard]] const QList<QToolButton*>& viewerModeButtons() const
    {
        return m_viewerModeButtons;
    }

    /// Docks (false) or floats (true) the Keyframes panel.
    void setKeyframesFloating(bool floating);
    /// Floats the docked Keyframes panel because its header was dragged out, and lets the new
    /// window follow the pointer while the button is held (QWindow::startSystemMove()).
    void tearOffKeyframes();
    [[nodiscard]] bool isKeyframesFloating() const;
    /// The floating Keyframes window (exists once the panel was floated), or nullptr.
    [[nodiscard]] QWidget* keyframesWindow() const;

signals:
    /// The full-height left column toggle changed (the main window syncs its toolbar button).
    void leftColumnFullHeightChanged(bool full);
    /// The same for the right column (Inspector, Metadata, Mixer).
    void rightColumnFullHeightChanged(bool full);
    /// Expand View / Shrink View was switched (the main window renames its action).
    void viewerExpandedChanged(bool expanded);
    /// Single viewer mode was switched on or off (the main window syncs its menu entry).
    void singleViewerChanged(bool single);
    /// "Open in Compositing Page" on a transition of the timeline (see
    /// TimelineWidget::openTransitionInCompositingRequested()).
    void openTransitionInCompositingRequested(quint64 clipId, bool head);

public:
    // Panel accessors for modules that wire behaviour (playback, timeline, panels agents).
    [[nodiscard]] PanelFrame* mixerFrame() const { return m_mixer; }
    [[nodiscard]] MediaPoolPanel* mediaPool() const { return m_mediaPool; }
    [[nodiscard]] EffectsLibraryPanel* effectsLibrary() const { return m_effects; }
    [[nodiscard]] EditIndexPanel* editIndex() const { return m_editIndex; }
    [[nodiscard]] TranscriptPanel* transcript() const { return m_transcript; }
    [[nodiscard]] ViewerPanel* sourceViewer() const { return m_sourceViewer; }
    [[nodiscard]] ViewerPanel* timelineViewer() const { return m_timelineViewer; }
    [[nodiscard]] InspectorPanel* inspector() const { return m_inspector; }
    [[nodiscard]] MetadataPanel* metadata() const { return m_metadata; }
    [[nodiscard]] TimelinePanel* timeline() const { return m_timeline; }
    [[nodiscard]] KeyframesPanel* keyframes() const { return m_keyframes; }
    /// True while the whole left column (Media Pool, Effects, ...) has the full page height.
    [[nodiscard]] bool leftColumnFullHeight() const;
    /// The toggle left of the Media Pool button (also in the Effects options menu): the whole left
    /// column takes the page's full height. Saved with the layout (spec 262).
    void setLeftColumnFullHeight(bool full);
    [[nodiscard]] EffectsLibraryPanel* effectsPanel() const { return m_effects; }
    /// The same for the right column: Inspector, Metadata and the Mixer (when it was switched in)
    /// take the page's full height at the right of the viewers and the timeline (spec 272).
    [[nodiscard]] bool rightColumnFullHeight() const;
    void setRightColumnFullHeight(bool full);
    /// Expand View (spec 365): the timeline viewer takes the page's full height beside the
    /// timeline, for vertical video. In single viewer mode the one viewer does. Saved with the
    /// layout; Shrink View puts the viewer back above the timeline.
    [[nodiscard]] bool viewerExpanded() const { return m_viewerExpanded; }
    void setViewerExpanded(bool expanded);
    /// True while the Mixer sits in the right column (switched in through a title drop-down)
    /// instead of beside the timeline.
    [[nodiscard]] bool mixerInRightColumn() const;
    /// The Full Height buttons of the panel title bars (left and right column), for tests.
    /// Shows the Full Height buttons in the panel title bars only while the interface toolbar is
    /// hidden (it has the same switches); call after that toolbar is shown or hidden.
    void syncTitleFullHeightButtons();
    [[nodiscard]] QAction* leftTitleFullHeightAction() const { return m_leftTitleAction; }
    [[nodiscard]] QAction* rightTitleFullHeightAction() const { return m_rightTitleAction; }

    /// Panel switching through the title (issue 40, spec 267): @p to takes the place of @p from
    /// (same slot of its column, same size) and @p from closes; when @p to is already open the two
    /// swap places. Both must be in the same group (Media Pool, Effects, Edit Index in the left
    /// column; Inspector, Metadata in the right one). The interface bar toggles follow.
    bool switchPanel(PanelId from, PanelId to);
    /// The panels of a title drop-down group (empty for panels without one).
    [[nodiscard]] static QList<PanelId> switchGroup(PanelId id);
    /// The panel ids of the left (true) or right column, top to bottom, as saved with the layout.
    [[nodiscard]] QStringList columnOrder(bool left) const;

protected:
    void showEvent(QShowEvent* event) override;
    bool eventFilter(QObject* watched, QEvent* event) override;
    void floatingChanged() override;

private:
    void updateColumns();
    void setupPopOuts();
    void setupPanelSwitchers();
    bool m_mixerAutoPlaced = false; ///< the Mixer went into the full height right column by itself
    QSplitter* columnOf(PanelId id) const;
    void applyColumnOrder(QSplitter* column, const QStringList& order);
    /// Moves the left and right column between the top row and the full-height slots of m_outer.
    void placeColumns();
    /// Moves the viewers between the top row and the full-height viewer column.
    void placeViewers();
    /// The default width of the expanded viewer: the picture fills the page's height.
    void applyViewerWidth();
    /// Moves the Mixer between the bottom row (beside the timeline) and the right column.
    void placeMixer(bool inRightColumn);
    /// Shows / hides the two viewers for the current mode.
    void updateViewers();
    /// Single mode: which viewer to show (source only once a clip is loaded).
    void showSourceInSingleViewer(bool source);
    void followTimelineInSingleViewer();
    void updateViewerModeButtons();
    [[nodiscard]] QAction* singleViewerAction() const;
    /// Resolve's default row heights for the page's actual size (first show without a stored
    /// layout): viewers about half the height, the Mixer at its default width.
    void applyDefaultHeights(bool mixerToo = true);
    /// Sets the top row to the default column widths for its current width (side columns
    /// scaled from 1920 px, the viewers share the rest).
    void applyDefaultWidths();
    /// Shows / hides the Keyframes panel where it lives (docked row or its window).
    void showKeyframes(bool visible);
    /// Gives the docked Keyframes row a usable height (taken from the timeline row).
    void ensureKeyframesHeight();
    /// Typed timecodes, the viewer edit overlay and the two-up trim view (EditPageAids.cpp).
    void setupEditingAids();

    AppContext& m_ctx;
    MediaPoolPanel* m_mediaPool = nullptr;
    EffectsLibraryPanel* m_effects = nullptr;
    EditIndexPanel* m_editIndex = nullptr;
    TranscriptPanel* m_transcript = nullptr;
    ViewerPanel* m_sourceViewer = nullptr;
    ViewerPanel* m_timelineViewer = nullptr;
    InspectorPanel* m_inspector = nullptr;
    MetadataPanel* m_metadata = nullptr;
    TimelinePanel* m_timeline = nullptr;
    PanelFrame* m_mixer = nullptr;
    KeyframesPanel* m_keyframes = nullptr;
    OnlineResourcesPanel* m_online = nullptr;
    bool m_keyframesShown = false;
    QList<QToolButton*> m_viewerModeButtons;
    bool m_singleViewer = false;
    bool m_singleShowsSource = false;

    bool m_leftFullHeight = false;
    bool m_rightFullHeight = false;
    bool m_viewerExpanded = false;
    bool m_viewerNeedsWidth = false; ///< expanded before the page had a size
    QList<int> m_rowBeforeExpand;    ///< top row and outer sizes before Expand View
    QList<int> m_outerBeforeExpand;
    QSplitter* m_viewerColumn = nullptr; ///< the expanded viewer, in m_outer only while expanded
    bool m_mixerNeedsWidth = false; ///< the Mixer returned to the bottom row: set its width when it shows
    QAction* m_fullHeightAction = nullptr;
    QAction* m_leftTitleAction = nullptr; ///< Full Height button in the left panels' title bars
    QAction* m_rightTitleAction = nullptr; ///< ... and the right panels'
    QSplitter* m_outer = nullptr; ///< [left column, when full height |] main [| viewer] [| right column]
    QSplitter* m_main = nullptr; ///< vertical: top row, Keyframes (docked), bottom row
    QSplitter* m_topRow = nullptr; ///< left column | source | timeline viewer | right column
    QSplitter* m_leftColumn = nullptr; ///< media pool / effects / edit index
    QSplitter* m_rightColumn = nullptr; ///< inspector / metadata
    QSplitter* m_bottomRow = nullptr; ///< timeline | mixer
    QMap<PanelId, QWidget*> m_panels;
    QStringList m_defaultLeftOrder; ///< column orders as built, for Reset UI Layout
    QStringList m_defaultRightOrder;
    bool m_heightsRestored = false; ///< restoreLayout() found stored row heights
    bool m_proportionsApplied = false; ///< the first show applied the defaults
    /// The top row still has the default column widths (no user drag, no stored layout of the
    /// current kLayoutVersion): resizes re-apply them.
    bool m_defaultHeights = true; ///< row heights follow the default proportions (no stored layout, no drag)
    bool m_defaultWidths = true;
    /// The top row was laid out at least once: before that QSplitter::sizes() returns the
    /// children's unrelated initial widths, not the splitter's sizes.
    bool m_topRowLaidOut = false;
    /// Share of the viewer width the source viewer has in dual viewer mode, kept while single
    /// mode shows one viewer (and stored with the layout).
    double m_sourceViewerShare = 0.5;
    TimecodeEntry* m_timecodeEntry = nullptr; ///< typed timecode (spec 2.10)
};

} // namespace kk
