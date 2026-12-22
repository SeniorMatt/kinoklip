// SPDX-License-Identifier: GPL-3.0-or-later
// MediaPage layout and panel toggles.
#include "app/pages/MediaPage.h"

#include "ui/common/PopOut.h"
#include "ui/common/AppContext.h"
#include "ui/common/PanelSplitter.h"
#include "ui/common/StyleTokens.h"
#include "ui/common/TimelineCommandSuspension.h"
#include "core/MediaPool.h"
#include "core/Project.h"
#include "ui/mediapool/EmbeddedAudioPanel.h"
#include "ui/mediapool/MediaBrowserPanel.h"
#include "ui/mediapool/MediaPoolPanel.h"
#include "ui/mediapool/MetadataPanel.h"
#include "ui/online/OnlineResourcesPanel.h"
#include "ui/viewer/ViewerPanel.h"

#include <QSettings>
#include <QSplitter>
#include <QStackedWidget>
#include <QVBoxLayout>

namespace kk {

MediaPage::MediaPage(AppContext& ctx, QWidget* parent)
    : Page(parent)
    , m_ctx(ctx)
{
    m_browser = new MediaBrowserPanel(ctx);
    m_viewer = new ViewerPanel(ViewerPanel::Mode::Source, ctx);
    m_metadata = new MetadataPanel(ctx);
    m_mediaPool = new MediaPoolPanel(ctx);
    // Online Resources takes the media storage browser's place while it is shown.
    m_online = new OnlineResourcesPanel(ctx);
    m_source = new QStackedWidget;
    m_source->addWidget(m_browser);
    m_source->addWidget(m_online);

    if (style::resolveLook()) {
        buildResolveLayout();
    } else {
        m_topRow = new PanelSplitter(Qt::Horizontal);
        m_topRow->setChildrenCollapsible(false);
        m_topRow->addWidget(m_source);
        m_topRow->addWidget(m_viewer);
        m_topRow->addWidget(m_metadata);
        m_topRow->setStretchFactor(1, 1);
        // The browser's title row needs about 390 px on a 1366 px wide screen.
        setDefaultSizes(m_topRow, {560, 940, 420}, 1);

        m_main = new PanelSplitter(Qt::Vertical);
        m_main->setChildrenCollapsible(false);
        m_main->addWidget(m_topRow);
        m_main->addWidget(m_mediaPool);
        m_main->setStretchFactor(0, 1);
        setDefaultSizes(m_main, {600, 360}, 0);
        auto* layout = new QVBoxLayout(this);
        layout->setContentsMargins(0, 0, 0, 0);
        layout->addWidget(m_main);
    }

    addPopOut(QStringLiteral("mediaPool"), m_mediaPool, tr("Media Pool"), ctx.actions);
    addPopOut(QStringLiteral("viewer"), m_viewer, tr("Viewer"), ctx.actions);
    addPopOut(QStringLiteral("metadata"), m_metadata, tr("Metadata"), ctx.actions);

    // The metadata panel follows the media pool selection (one item or batch editing).
    m_metadata->attach(m_mediaPool);
    // Embedded Audio: the channels of the clip in the source viewer.
    if (m_audio) {
        connect(m_mediaPool, &MediaPoolPanel::currentMediaChanged, m_audio,
            [this](const QString& id) {
                const MediaItem* item
                    = id.isEmpty() ? nullptr : m_ctx.project->mediaPool()->item(id);
                m_audio->setChannelCount(item && item->info.hasAudio ? item->info.audioChannels : 0);
            });
    }
    // Live Media Preview: the pointer over a thumbnail shows that clip in the viewer.
    m_mediaPool->showLivePreviewIn(m_viewer);
    connect(
        m_mediaPool, &MediaPoolPanel::currentMediaChanged, m_viewer, &ViewerPanel::setSourceMedia);
    // Double-click (or Open in Source Viewer): the clip in the viewer, which takes the
    // transport keys (Space, J / K / L, I / O), as on the Edit page (spec 33.33).
    connect(m_mediaPool, &MediaPoolPanel::openInSourceViewer, this, [this](const QString& id) {
        m_viewer->setSourceMedia(id);
        m_viewer->activate();
        m_viewer->setFocus();
    });

    // No timeline here: the Edit page timeline's commands are off while the page is shown
    // (spec 42b.26). The media pool's own commands in the Clip menu stay; the source viewer
    // takes I / O and the other mark keys itself while it has focus.
    new TimelineCommandSuspension(this, ctx.actions,
        {QStringLiteral("clip.attributes"), QStringLiteral("mediapool.new_multicam"),
            QStringLiteral("mediapool.new_fusion_composition"), QStringLiteral("mediapool.new_fusion_clip"),
            QStringLiteral("mediapool.sync_waveform"), QStringLiteral("mediapool.sync_timecode"),
            QStringLiteral("mediapool.sync_in_points")});
}

/// The Resolve 21 arrangement (1920 x 1080): the storage browser and the viewer over the media
/// pool at the left (1500 px), the embedded audio meters over the metadata at the right, 24 px
/// headers and the page looks of the panels.
void MediaPage::buildResolveLayout()
{
    m_mediaPool->setMediaPageLook(true);
    constexpr int kHeaderHeight = 24;
    m_browser->setTitleHeightOverride(kHeaderHeight);
    m_viewer->mergeToolRowIntoTitle(kHeaderHeight);
    m_metadata->setTitleHeightOverride(kHeaderHeight);
    m_audio = new EmbeddedAudioPanel;
    m_audio->setTitleHeightOverride(kHeaderHeight);

    m_topRow = new PanelSplitter(Qt::Horizontal);
    m_topRow->setChildrenCollapsible(false);
    m_topRow->addWidget(m_source);
    m_topRow->addWidget(m_viewer);
    m_topRow->setStretchFactor(1, 1);
    setDefaultSizes(m_topRow, {750, 750}, 1);

    m_main = new PanelSplitter(Qt::Vertical);
    m_main->setChildrenCollapsible(false);
    m_main->addWidget(m_topRow);
    m_main->addWidget(m_mediaPool);
    m_main->setStretchFactor(0, 1);
    setDefaultSizes(m_main, {489, 487}, 0);

    m_right = new PanelSplitter(Qt::Vertical);
    m_right->setChildrenCollapsible(false);
    m_right->addWidget(m_audio);
    m_right->addWidget(m_metadata);
    setDefaultSizes(m_right, {489, 487}, 1);

    m_columns = new PanelSplitter(Qt::Horizontal);
    m_columns->setChildrenCollapsible(false);
    m_columns->addWidget(m_main);
    m_columns->addWidget(m_right);
    m_columns->setStretchFactor(0, 1);
    setDefaultSizes(m_columns, {1500, 420}, 0);

    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->addWidget(m_columns);
}

QWidget* MediaPage::panel(PanelId id) const
{
    switch (id) {
    case PanelId::MediaPool:
        return m_mediaPool;
    case PanelId::Metadata:
        return m_metadata;
    case PanelId::OnlineResources:
        return m_online;
    default:
        return nullptr;
    }
}

bool MediaPage::hasPanel(PanelId id) const
{
    return panel(id) != nullptr;
}

void MediaPage::setPanelVisible(PanelId id, bool visible)
{
    QWidget* w = panel(id);
    if (!w || w->isHidden() == !visible)
        return;
    if (id == PanelId::OnlineResources)
        m_source->setCurrentWidget(visible ? w : m_browser);
    else
        w->setVisible(visible);
    emit panelVisibilityChanged(id, visible);
}

bool MediaPage::isPanelVisible(PanelId id) const
{
    const QWidget* w = panel(id);
    return w && !w->isHidden();
}

void MediaPage::saveLayout(QSettings& settings) const
{
    if (m_columns) { // the Resolve look arrangement keeps its own keys
        saveSplitter(settings, QStringLiteral("leftTop"), m_topRow);
        saveSplitter(settings, QStringLiteral("leftColumn"), m_main);
        saveSplitter(settings, QStringLiteral("rightColumn"), m_right);
        saveSplitter(settings, QStringLiteral("columns"), m_columns);
    } else {
        saveSplitter(settings, QStringLiteral("topRow"), m_topRow);
        saveSplitter(settings, QStringLiteral("main"), m_main);
    }
    m_browser->saveSplitterSizes(settings, QStringLiteral("browserPanel/"));
    m_mediaPool->saveSplitterSizes(settings, QStringLiteral("mediaPoolPanel/"));
    for (PanelId id : {PanelId::MediaPool, PanelId::Metadata, PanelId::OnlineResources})
        settings.setValue(QStringLiteral("visible/") + panelIdToString(id), isPanelVisible(id));
}

void MediaPage::restoreLayout(const QSettings& settings)
{
    if (m_columns) {
        restoreSplitter(settings, QStringLiteral("leftTop"), m_topRow);
        restoreSplitter(settings, QStringLiteral("leftColumn"), m_main);
        restoreSplitter(settings, QStringLiteral("rightColumn"), m_right);
        restoreSplitter(settings, QStringLiteral("columns"), m_columns);
    } else {
        restoreSplitter(settings, QStringLiteral("topRow"), m_topRow);
        restoreSplitter(settings, QStringLiteral("main"), m_main);
    }
    m_browser->restoreSplitterSizes(settings, QStringLiteral("browserPanel/"));
    m_mediaPool->restoreSplitterSizes(settings, QStringLiteral("mediaPoolPanel/"));
    for (PanelId id : {PanelId::MediaPool, PanelId::Metadata, PanelId::OnlineResources}) {
        const QString key = QStringLiteral("visible/") + panelIdToString(id);
        if (settings.contains(key))
            setPanelVisible(id, settings.value(key).toBool());
    }
}

} // namespace kk
