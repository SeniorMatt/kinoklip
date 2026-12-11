// SPDX-License-Identifier: GPL-3.0-or-later
// PanelFrame — the common chrome of every panel: a slim title bar (title + tool area) and a body.
#pragma once

#include <QFrame>
#include <QString>

#include <functional>

class QAction;
class QGridLayout;
class QHBoxLayout;
class QLabel;
class QSettings;
class QLineEdit;
class QMenu;
class QToolButton;

namespace kk {

/// Base widget for all panels so they look the same: a title bar with the panel name on the
/// left and an optional row of small tool buttons/widgets on the right, above a content widget.
///
/// Styling hooks for the theme's style sheet: object names "PanelFrame", "PanelTitleBar",
/// "PanelTitle".
class PanelFrame : public QFrame
{
    Q_OBJECT
public:
    /// Creates a panel titled @p title.
    explicit PanelFrame(const QString& title, QWidget* parent = nullptr);
    ~PanelFrame() override;

    /// Panel title shown in the title bar.
    [[nodiscard]] QString title() const;
    /// Changes the panel title.
    void setTitle(const QString& title);

    /// Stable key of the panel for the in-app help ("inspector", "media_pool", ...; the
    /// `panel:<key>` contexts of docs/guide/index.json, see src/ui/help). Empty = none.
    void setPanelKey(const QString& key) { m_panelKey = key; }
    [[nodiscard]] QString panelKey() const { return m_panelKey; }

    /// The panel's search field, if it has one (Media Pool, Effects, Edit Index): the field a
    /// panel toggle focuses with Preferences > Keyboard > "Focus the search field ..." on
    /// (spec 49.5). Not owned.
    void setSearchField(QLineEdit* field) { m_searchField = field; }
    [[nodiscard]] QLineEdit* searchField() const { return m_searchField; }
    /// Gives the panel's search field the keyboard focus with its text selected, so typing
    /// replaces the last search. False without a field (or while it cannot take the focus).
    bool focusSearchField();

    /// Sets the body widget (re-parented to the panel; the previous one is deleted).
    void setContentWidget(QWidget* widget);
    /// The body widget, or nullptr.
    [[nodiscard]] QWidget* contentWidget() const { return m_content; }

    /// Adds a compact tool button for @p action at the right of the title bar.
    QToolButton* addTitleBarAction(QAction* action);
    /// Adds an arbitrary widget (e.g. a timecode label) at the right of the title bar.
    void addTitleBarWidget(QWidget* widget);
    /// Adds a widget at the left of the title bar, before the title (e.g. a viewer's zoom).
    void addTitleBarLeadingWidget(QWidget* widget);
    /// Centres the title in the bar (viewer headers show the clip / timeline name centred,
    /// with zoom on the left and the timecode on the right); default: left aligned.
    void setTitleCentered(bool centered);
    /// Layout of the title bar's tool area, for custom arrangements.
    [[nodiscard]] QHBoxLayout* titleBarToolsLayout() const { return m_toolsLayout; }
    /// Shows or hides the title bar (e.g. for the viewer in full-screen mode).
    void setTitleBarVisible(bool visible);
    /// Adds @p widget to the tool row above the title bar (R21's second row: 23 px + line, zoom
    /// at the left, display options at the right). The row is created with the first widget.
    void addToolRowWidget(QWidget* widget, bool right = false);
    /// Makes @p widget (a ready toolbar with its own layout) the whole tool row, edge to edge.
    void setToolRowContent(QWidget* widget);
    /// Hides or shows the tool row above the title bar (a page look that moved its controls into
    /// the title bar hides the then empty row). No effect before the row exists.
    void setToolRowVisible(bool visible);
    /// Fixes the title bar height to @p height px in every style (0 = the style's own height);
    /// for page-specific looks such as the Cut page's 30 px headers.
    void setTitleHeightOverride(int height);
    /// The title bar widget, e.g. to install an event filter for header gestures
    /// (the Keyframes panel floats / docks on a header double-click or drag).
    [[nodiscard]] QWidget* titleBar() const { return m_titleBar; }

    /// Saves the sizes of the splitters inside the panel (Media Pool bin list | clips, Effects
    /// sidebar | list, ...) under @p prefix of the page's settings group.
    void saveSplitterSizes(QSettings& settings, const QString& prefix) const;
    /// Restores what saveSplitterSizes() wrote (missing keys keep the built sizes).
    void restoreSplitterSizes(const QSettings& settings, const QString& prefix);

    /// Makes the title a drop-down (issue 40, spec 267): a click on the title or its arrow opens a
    /// menu that @p fill builds (called each time it opens), to switch which panel is shown in
    /// this panel's place. An empty function removes the drop-down.
    void setTitleSwitcher(std::function<void(QMenu*)> fill);
    [[nodiscard]] bool hasTitleSwitcher() const { return static_cast<bool>(m_switcherFill); }
    /// Builds the title menu and shows it under the title; returns it (owned by the panel).
    QMenu* openTitleMenu();
    /// The small arrow next to the title, or nullptr without a switcher.
    [[nodiscard]] QToolButton* titleSwitchButton() const { return m_switchButton; }

    /// Compact panel headers (Preferences > UI Settings): panels with a toolbar row of their own
    /// (the Media Pool's) show it in the title bar instead, so the two rows become one, as long as
    /// the panel is wide enough for both (narrower, it keeps two rows and nothing is squeezed).
    /// Applies to every panel at once and is remembered (unless @p remember is false: screenshots).
    static void setCompactHeaders(bool on, bool remember = true);
    [[nodiscard]] static bool compactHeaders();
    /// A page look that places the tool row's widget itself calls this first: the widget goes back
    /// to the tool row (if merged) and compact headers no longer move it.
    void detachToolRowContent();
    /// True while this panel shows its toolbar row merged into the title bar.
    [[nodiscard]] bool headerMerged() const { return m_merged; }

    /// Draws (or removes) the accent frame that shows which panel has the focus while Vim mode
    /// is on (spec section 83). A transparent overlay: layout and painting of the panel stay.
    void setVimFocusFrame(bool on);
    [[nodiscard]] bool vimFocusFrame() const
    {
        return m_focusRing != nullptr && m_focusRing->isVisible();
    }

protected:
    void resizeEvent(QResizeEvent* event) override;
    void changeEvent(QEvent* event) override;
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    void applyTitleHeight();
    void applyCompactHeader();
    [[nodiscard]] bool headerFits() const;
    QWidget* m_toolRowContent = nullptr; ///< setToolRowContent()'s widget
    bool m_merged = false;
    std::function<void(QMenu*)> m_switcherFill;
    QToolButton* m_switchButton = nullptr;
    QMenu* m_titleMenu = nullptr;
    QWidget* m_focusRing = nullptr;
    int m_titleHeightOverride = 0;
    QWidget* m_titleBar = nullptr;
    QWidget* m_toolRow = nullptr;
    bool m_toolRowHidden = false;
    QHBoxLayout* m_toolRowLayout = nullptr;
    QLabel* m_titleLabel = nullptr;
    QHBoxLayout* m_toolsLayout = nullptr;
    QHBoxLayout* m_leadingLayout = nullptr;
    QGridLayout* m_titleGrid = nullptr;
    QWidget* m_content = nullptr;
    QString m_panelKey;
    QLineEdit* m_searchField = nullptr;
};

/// A centred, dimmed explanatory label used for empty states and not-yet-implemented panels.
[[nodiscard]] QWidget* createPlaceholderContent(const QString& text, QWidget* parent = nullptr);

/// A PanelFrame whose body is a placeholder text (for panels that will be implemented later).
[[nodiscard]] PanelFrame* createPlaceholderPanel(
    const QString& title, const QString& text, QWidget* parent = nullptr);

} // namespace kk
