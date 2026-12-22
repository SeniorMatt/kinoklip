// SPDX-License-Identifier: GPL-3.0-or-later
// Page — base class of the main window's pages (Media, Edit, Deliver, ...).
#pragma once

#include <QByteArray>
#include <QList>
#include <QPair>
#include <QPointer>
#include <QString>
#include <QWidget>

class QSettings;
class QSplitter;

namespace kk {

class ActionRegistry;
class PopOut;

/// Panels that the interface toolbar can show/hide on a page.
enum class PanelId {
    MediaPool,
    Effects,
    EditIndex,
    Transcript,
    Mixer,
    Metadata,
    Inspector,
    Keyframes, ///< the large keyframe editor (dockable / floating)
    Nodes, ///< the node editor (Compositing and Color pages)
    Spline, ///< the Spline panel (Compositing page)
    Gallery, ///< Color page stills
    Clips, ///< Color page thumbnail strip
    ColorTimeline, ///< Color page mini timeline
    Scopes, ///< Color page scopes
    OnlineResources ///< free stock media search (Edit and Media page)
};

/// Stable string of a PanelId, used for settings keys ("mediaPool", "inspector", ...).
[[nodiscard]] inline QString panelIdToString(PanelId id)
{
    switch (id) {
    case PanelId::MediaPool:
        return QStringLiteral("mediaPool");
    case PanelId::Effects:
        return QStringLiteral("effects");
    case PanelId::EditIndex:
        return QStringLiteral("editIndex");
    case PanelId::Transcript:
        return QStringLiteral("transcript");
    case PanelId::Mixer:
        return QStringLiteral("mixer");
    case PanelId::Metadata:
        return QStringLiteral("metadata");
    case PanelId::Inspector:
        return QStringLiteral("inspector");
    case PanelId::Keyframes:
        return QStringLiteral("keyframes");
    case PanelId::Nodes:
        return QStringLiteral("nodes");
    case PanelId::Spline:
        return QStringLiteral("spline");
    case PanelId::Gallery:
        return QStringLiteral("gallery");
    case PanelId::Clips:
        return QStringLiteral("clips");
    case PanelId::ColorTimeline:
        return QStringLiteral("colorTimeline");
    case PanelId::Scopes:
        return QStringLiteral("scopes");
    case PanelId::OnlineResources:
        return QStringLiteral("onlineResources");
    }
    return {};
}

/// All toggleable panels, in interface-toolbar order.
inline constexpr PanelId kAllPanels[] = {PanelId::MediaPool, PanelId::Effects, PanelId::EditIndex,
    PanelId::Transcript, PanelId::Keyframes, PanelId::OnlineResources, PanelId::Gallery, PanelId::Clips, PanelId::ColorTimeline, PanelId::Nodes,
    PanelId::Spline, PanelId::Scopes, PanelId::Mixer, PanelId::Metadata, PanelId::Inspector};

/// A full-window page selected from the page bar. Pages report which toggleable panels they
/// have; the main window keeps the interface-toolbar toggles in sync with them.
class Page : public QWidget
{
    Q_OBJECT
public:
    using QWidget::QWidget;

    /// Stable id used for settings and the --screenshot option ("media", "edit", "deliver").
    [[nodiscard]] virtual QString pageId() const = 0;

    /// True if the page contains a panel the interface toolbar can toggle.
    [[nodiscard]] virtual bool hasPanel(PanelId id) const
    {
        Q_UNUSED(id);
        return false;
    }
    /// Shows/hides a toggleable panel (ignored if !hasPanel(id)).
    virtual void setPanelVisible(PanelId id, bool visible)
    {
        Q_UNUSED(id);
        Q_UNUSED(visible);
    }
    /// Current visibility of a toggleable panel.
    [[nodiscard]] virtual bool isPanelVisible(PanelId id) const
    {
        Q_UNUSED(id);
        return false;
    }

    /// Saves splitter sizes / panel visibility under the settings group of this page.
    virtual void saveLayout(QSettings& settings) const { Q_UNUSED(settings); }
    /// Restores what saveLayout() wrote (missing keys keep the defaults).
    virtual void restoreLayout(const QSettings& settings) { Q_UNUSED(settings); }

    /// Remembers the page's splitters and panel visibility as built, the layout resetLayout()
    /// returns to. The main window calls it right after building the page, before restoreLayout().
    void captureDefaultLayout();
    /// Workspace > Reset UI Layout: back to the layout captureDefaultLayout() saw. Pages whose
    /// defaults depend on their size extend it.
    virtual void resetLayout();

protected:
    /// Gives @p splitter the sizes @p reference, designed for a 1920x1080 window, and keeps
    /// their proportions in a smaller one: every panel shrinks, not only the one that
    /// stretches. A larger window gives the extra room to the panel @p stretch. This ends
    /// once the user drags a handle or restoreSplitter() brings sizes back.
    void setDefaultSizes(QSplitter* splitter, const QList<int>& reference, int stretch);
    /// The page gave @p splitter other sizes itself: they stay as they are from now on.
    static void endDefaultSizes(QSplitter* splitter);
    /// Saves the sizes of @p splitter, and whether they are only the defaults.
    static void saveSplitter(QSettings& settings, const QString& key, const QSplitter* splitter);
    /// Restores what saveSplitter() wrote; sizes nobody dragged stay the proportional
    /// defaults, so another window size, screen or scale starts with a fitting layout.
    static void restoreSplitter(const QSettings& settings, const QString& key, QSplitter* splitter);

public:
    /// The panels of this page that can float (spec 320), in the order they were added.
    [[nodiscard]] QList<PopOut*> popOuts() const { return m_popOuts; }
    [[nodiscard]] PopOut* popOut(const QString& key) const;
    /// Every floating panel back into the page.
    void dockAll();
    /// Which panels float, where and how big (under the page's settings group).
    void saveFloating(QSettings& settings) const;
    void restoreFloating(const QSettings& settings);

protected:
    /// Lets @p panel float; see PopOut.
    PopOut* addPopOut(const QString& key, QWidget* panel, const QString& title,
        ActionRegistry* actions, bool ownControls = false);
    /// A panel was floated or docked: recompute what depends on it.
    virtual void floatingChanged() {}

signals:
    /// A panel was shown or hidden (by the toolbar or by the page itself).
    void panelVisibilityChanged(kk::PanelId id, bool visible);

private:
    QList<QPair<QPointer<QSplitter>, QByteArray>> m_defaultSplitters;
    QList<QPair<PanelId, bool>> m_defaultPanels;
    QList<PopOut*> m_popOuts;
};

} // namespace kk
