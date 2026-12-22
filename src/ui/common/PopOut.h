// SPDX-License-Identifier: GPL-3.0-or-later
// PopOut — floats one panel of a page in its own window and docks it back (spec 320, issue 87).
//
// Behaviour after KDDockWidgets as Kdenlive uses it and OBS Studio's floating docks: the dock
// place is kept by a hidden placeholder in the panel's own splitter or layout, closing the floating
// window docks the panel, and a window is never restored outside the screens that exist. No docking
// library: the pages keep their splitters.
#pragma once

#include <QList>
#include <QObject>
#include <QPointer>
#include <QRect>
#include <QString>
#include <QWidget>

class QAction;
class QScreen;
class QSettings;

namespace kk {

class ActionRegistry;

class PopOut : public QObject
{
    Q_OBJECT
public:
    /// How the panel is offered for popping out.
    enum class Controls {
        Automatic, ///< a title bar button (PanelFrame), context menu, double-click to dock
        Own        ///< the panel has its own button and header gestures (Keyframes)
    };

    /// @p page shows and hides the window with itself; @p panel must sit in a QSplitter or a
    /// layout inside it. @p key is stable (settings), @p title the translated panel name.
    PopOut(QWidget* page, const QString& key, QWidget* panel, const QString& title,
        ActionRegistry* actions, Controls controls = Controls::Automatic);
    ~PopOut() override;

    [[nodiscard]] QString key() const { return m_key; }
    [[nodiscard]] QString title() const { return m_title; }
    [[nodiscard]] QWidget* panel() const { return m_panel; }
    [[nodiscard]] bool isFloating() const { return m_floating; }
    /// The floating window; nullptr until the panel was floated (or ensureWindow()).
    [[nodiscard]] QWidget* window() const { return m_window; }
    QWidget* ensureWindow();
    /// Name of the floating window (objectName), "Floating_<key>" by default.
    void setFloatSize(const QSize& size) { m_floatSize = size; }
    void setWindowName(const QString& name) { m_windowName = name; }
    /// Pop Out / Dock, as in the title bar button and the context menu.
    [[nodiscard]] QAction* toggleAction() const { return m_action; }

    void setFloating(bool floating);
    /// Floats on @p screen, at @p geometry (global, ignored by Wayland compositors).
    void floatOn(QScreen* screen, const QRect& geometry);
    /// Moves the floating window from its screen to @p to, keeping its place relative to it.
    void moveToScreen(QScreen* to);

    void save(QSettings& settings) const;
    /// Call while docked, after the page restored its splitters.
    void restore(const QSettings& settings);

    /// The PopOut of @p panel, or nullptr.
    [[nodiscard]] static PopOut* of(const QWidget* panel);
    /// True while @p panel is in a window of its own.
    [[nodiscard]] static bool floating(const QWidget* panel);
    /// Not in the page's layout: hidden or floating.
    [[nodiscard]] static bool gone(const QWidget* panel);
    /// What stands for @p panel in the page's layout: its placeholder while floating.
    [[nodiscard]] static QWidget* slot(QWidget* panel);
    /// The other way round: the panel a placeholder stands for, else @p widget.
    [[nodiscard]] static QWidget* panelIn(QWidget* widget);
    /// Like isAncestorOf(), but also true through a floating window.
    [[nodiscard]] static bool within(const QWidget* ancestor, const QWidget* widget);
    /// @p wanted moved (and if needed shrunk) so that it is usable on one of @p screens
    /// (available geometries, the first is the fallback).
    [[nodiscard]] static QRect fitToScreens(const QRect& wanted, const QList<QRect>& screens);

signals:
    void floatingChanged(bool floating);

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    void lift();
    void land();
    void syncWindow(bool pageShown);
    void collapseEmptyParents(QWidget* from);
    void buildHeader();
    void showContextMenu(const QPoint& global);

    QPointer<QWidget> m_page;
    QPointer<QWidget> m_panel;
    QPointer<QWidget> m_placeholder;
    QPointer<QWidget> m_window;
    QPointer<QWidget> m_header; ///< own header for panels without a visible title bar
    QList<QPointer<QWidget>> m_collapsed;
    ActionRegistry* m_actions = nullptr;
    QAction* m_action = nullptr;
    QString m_key;
    QString m_title;
    QString m_windowName;
    Controls m_controls;
    QSize m_floatSize; ///< first size of the window, else the docked size
    QRect m_geometry; ///< last window geometry (global)
    QString m_screen; ///< last screen name
    int m_extent = 0; ///< size along the splitter before it left
    QList<int> m_sizes; ///< and the sizes of the whole splitter then
    bool m_floating = false;
    bool m_moving = false;
};

} // namespace kk
