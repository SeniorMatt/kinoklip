// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/cut/SyncBinView.h"

#include "ui/common/AppContext.h"
#include "core/MediaPool.h"
#include "core/Project.h"
#include "core/Timeline.h"
#include "media/MediaCache.h"

#include <QTimer>

namespace kk {

namespace {
constexpr int kPictureHeight = 72;
constexpr int kRefreshDelayMs = 150; ///< one refresh for a run of playhead moves
} // namespace

SyncBinView::SyncBinView(AppContext& ctx, TimelineController* controller, QWidget* parent)
    : QListWidget(parent)
    , m_ctx(ctx)
    , m_controller(controller)
    , m_delay(new QTimer(this))
{
    setObjectName(QStringLiteral("SyncBinView"));
    setViewMode(QListView::IconMode);
    setResizeMode(QListView::Adjust);
    setMovement(QListView::Static);
    setWordWrap(true);
    setSpacing(6);
    setIconSize(QSize(kPictureHeight * 16 / 9, kPictureHeight));
    m_delay->setSingleShot(true);
    m_delay->setInterval(kRefreshDelayMs);
    connect(m_delay, &QTimer::timeout, this, &SyncBinView::refresh);
    connect(ctx.project->timeline(), &Timeline::changed, this, &SyncBinView::scheduleRefresh);
    connect(ctx.project->timeline(), &Timeline::playheadChanged, this,
        &SyncBinView::scheduleRefresh);
    connect(&media::MediaCache::instance(), &media::MediaCache::thumbnailReady, this,
        &SyncBinView::refreshPictures);
    connect(this, &QListWidget::itemDoubleClicked, this, [this](QListWidgetItem* tile) {
        const Timeline* timeline = m_ctx.project->timeline();
        const quint64 clip = multicam::multicamClipAt(
            timeline->data(), timeline->playhead(), m_ctx.project->timelineLookup());
        const int i = row(tile);
        if (clip && i >= 0 && i < m_shots.size())
            m_controller->switchMulticamAngle(
                clip, m_shots[i].angle, m_controller->multicamTarget());
    });
}

void SyncBinView::scheduleRefresh()
{
    // Not restarted while it runs: during playback the tiles still follow.
    if (isVisible() && !m_delay->isActive())
        m_delay->start();
}

void SyncBinView::showEvent(QShowEvent* event)
{
    QListWidget::showEvent(event);
    refresh();
}

void SyncBinView::refresh()
{
    const int selected = currentRow();
    const Timeline* timeline = m_ctx.project->timeline();
    m_shots = multicam::syncedShots(
        timeline->data(), timeline->playhead(), m_ctx.project->timelineLookup());
    // The tiles are kept so the pictures do not flash while the playhead moves.
    while (count() > m_shots.size())
        delete takeItem(count() - 1);
    for (int i = 0; i < m_shots.size(); ++i) {
        if (i >= count())
            addItem(new QListWidgetItem);
        item(i)->setText(m_shots[i].name);
    }
    if (selected >= 0 && selected < count())
        setCurrentRow(selected);
    refreshPictures();
}

void SyncBinView::refreshPictures()
{
    if (!isVisible())
        return;
    for (int i = 0; i < count() && i < m_shots.size(); ++i) {
        const MediaItem* media = m_ctx.project->mediaPool()->item(m_shots[i].mediaId);
        if (!media)
            continue;
        const QImage picture = media::MediaCache::instance().thumbnail(
            media->path, m_shots[i].inUs, kPictureHeight);
        if (!picture.isNull())
            item(i)->setIcon(QIcon(QPixmap::fromImage(picture)));
    }
}

QVector<SourceSelection> SyncBinView::material() const
{
    const int i = currentRow();
    if (i < 0 || i >= m_shots.size())
        return {};
    SourceSelection selection;
    selection.mediaId = m_shots[i].mediaId;
    selection.inUs = m_shots[i].inUs;
    selection.outUs = m_shots[i].outUs;
    return {selection};
}

} // namespace kk
