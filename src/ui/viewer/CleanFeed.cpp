// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/viewer/CleanFeed.h"

#include "core/Project.h"
#include "core/Timeline.h"
#include "playback/PlaybackEngine.h"
#include "ui/common/ActionRegistry.h"
#include "ui/common/AppContext.h"
#include "ui/viewer/ViewerSurface.h"

#include <QScreen>
#include <QShortcut>
#include <QVBoxLayout>
#include <QWindow>

namespace kk {

CleanFeed::CleanFeed(const AppContext& ctx, QWidget* mainWindow)
    : QWidget(mainWindow, Qt::Window | Qt::FramelessWindowHint)
    , m_ctx(ctx)
{
    setObjectName(QStringLiteral("CleanFeed"));
    setWindowTitle(tr("Video Clean Feed"));
    setAttribute(Qt::WA_ShowWithoutActivating);
    setCursor(Qt::BlankCursor);
    QPalette black = palette();
    black.setColor(QPalette::Window, Qt::black);
    setPalette(black);
    setAutoFillBackground(true);

    m_surface = ViewerSurface::create(this);
    QWidget* picture = m_surface->widget();
    picture->setFocusPolicy(Qt::NoFocus);
    picture->setAttribute(Qt::WA_TransparentForMouseEvents);
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->addWidget(picture);

    // The desktop may give the window the keyboard all the same: every command works here too.
    if (m_ctx.actions)
        addActions(m_ctx.actions->actions());
    connect(new QShortcut(QKeySequence(Qt::Key_Escape), this), &QShortcut::activated, this, &QWidget::close);

    const auto aspect = [this] {
        const TimelineData& data = m_ctx.project->timeline()->data();
        m_surface->setAspect(QSize(data.width, data.height));
        updateOutputClient();
    };
    connect(m_ctx.project->timeline(), &Timeline::changed, this, aspect);
    aspect();
    if (m_ctx.playback) {
        connect(m_ctx.playback, &PlaybackEngine::frameReady, this, [this](const RenderedFramePtr& frame) {
            if (isVisible() && frame)
                m_surface->setRenderedFrame(frame);
        });
    }
}

CleanFeed::~CleanFeed()
{
    if (m_ctx.playback)
        m_ctx.playback->removeOutputClient(this);
}

void CleanFeed::showOn(QScreen* screen)
{
    if (!screen)
        return;
    // A Wayland desktop moves a full-screen window to another screen only when it opens there.
    if (isVisible())
        hide();
    setScreen(screen);
    setGeometry(screen->geometry());
    showFullScreen();
}

void CleanFeed::updateOutputClient()
{
    if (!m_ctx.playback)
        return;
    if (!isVisible()) {
        m_ctx.playback->removeOutputClient(this);
        return;
    }
    const QSizeF picture = QSizeF(m_surface->pictureRect().size()) * m_surface->widget()->devicePixelRatioF();
    m_ctx.playback->setOutputClient(this, picture.toSize(), m_surface->canDrawTextures());
}

void CleanFeed::resizeEvent(QResizeEvent* event)
{
    QWidget::resizeEvent(event);
    updateOutputClient();
}

void CleanFeed::showEvent(QShowEvent* event)
{
    QWidget::showEvent(event);
    updateOutputClient();
    if (m_ctx.playback && m_ctx.playback->currentFrame())
        m_surface->setRenderedFrame(m_ctx.playback->currentFrame());
}

void CleanFeed::hideEvent(QHideEvent* event)
{
    QWidget::hideEvent(event);
    updateOutputClient();
}

void CleanFeed::mouseDoubleClickEvent(QMouseEvent*)
{
    close();
}

} // namespace kk
