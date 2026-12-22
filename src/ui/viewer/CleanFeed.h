// SPDX-License-Identifier: GPL-3.0-or-later
// CleanFeed — Workspace > Video Clean Feed (spec 320.7): the timeline's picture and nothing else,
// filling a screen of your choice.
#pragma once

#include <QWidget>

class QScreen;

namespace kk {

struct AppContext;
class ViewerSurface;

/// A full-screen window with the program picture: no handles, guides, buttons or pointer. It never
/// takes the keyboard from the main window, which owns it (it closes together with that one).
///
/// Thread-safety: GUI thread only.
class CleanFeed : public QWidget
{
    Q_OBJECT
public:
    /// @p ctx must outlive this window; @p mainWindow owns it.
    CleanFeed(const AppContext& ctx, QWidget* mainWindow);
    ~CleanFeed() override;

    /// Fills @p screen (moves there when it is open already).
    void showOn(QScreen* screen);

protected:
    void resizeEvent(QResizeEvent* event) override;
    void showEvent(QShowEvent* event) override;
    void hideEvent(QHideEvent* event) override;
    void mouseDoubleClickEvent(QMouseEvent* event) override;

private:
    void updateOutputClient();

    const AppContext& m_ctx;
    ViewerSurface* m_surface = nullptr;
};

} // namespace kk
