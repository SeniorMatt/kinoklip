// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/online/OnlineResourcesPanel.h"

#include "core/Preferences.h"
#include "online/OnlineTransfer.h"
#include "ui/common/ActionRegistry.h"
#include "ui/common/AppContext.h"
#include "ui/common/DragMime.h"
#include "ui/common/Metrics.h"
#include "ui/common/PanelInfo.h"
#include "ui/online/OnlineImport.h"

#include <QAction>
#include <QAudioOutput>
#include <QBuffer>
#include <QComboBox>
#include <QEvent>
#include <QHBoxLayout>
#include <QIcon>
#include <QImageReader>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMediaPlayer>
#include <QMimeData>
#include <QPainter>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QSettings>
#include <QSvgRenderer>
#include <QTabBar>
#include <QTemporaryDir>
#include <QTimer>
#include <QVBoxLayout>
#include <QVideoFrame>
#include <QVideoSink>

namespace kk {

using online::Kind;
using online::Provider;
using online::Result;
using online::Transfer;

namespace {

constexpr int kThumbWidth = 120;
constexpr int kThumbHeight = 80;
constexpr int kParallelThumbs = 4;
constexpr qint64 kMaxImageBytes = 6 * 1024 * 1024;
constexpr qint64 kMaxPreviewBytes = 80 * 1024 * 1024;
constexpr int kRequested = Qt::UserRole; ///< item data: thumbnail asked for

/// The list of results; a drag carries the result itself, to be downloaded where it is dropped.
class ResultList final : public QListWidget
{
public:
    using QListWidget::QListWidget;
    std::function<QByteArray(int row)> payload;

protected:
    [[nodiscard]] QStringList mimeTypes() const override
    {
        return {QLatin1String(mime::OnlineResult)};
    }
    [[nodiscard]] QMimeData* mimeData(const QList<QListWidgetItem*>& items) const override
    {
        if (items.isEmpty() || !payload)
            return nullptr;
        auto* data = new QMimeData;
        data->setData(QLatin1String(mime::OnlineResult), payload(row(items.first())));
        return data;
    }
};

/// @p image on a grey checkerboard, so that white and black logos without a background both show.
QImage onChecks(const QImage& image)
{
    if (image.isNull() || !image.hasAlphaChannel())
        return image;
    constexpr int kCheck = 8;
    QImage out(image.size(), QImage::Format_RGB32);
    QPainter painter(&out);
    for (int y = 0; y < out.height(); y += kCheck)
        for (int x = 0; x < out.width(); x += kCheck)
            painter.fillRect(x, y, kCheck, kCheck,
                (x + y) / kCheck % 2 ? QColor(0x7a, 0x7a, 0x7a) : QColor(0x88, 0x88, 0x88));
    painter.drawImage(0, 0, image);
    return out;
}

/// Draws a server's SVG; a null image for anything else.
QImage drawSvg(const QByteArray& data, QSize bound)
{
    if (!data.left(1024).contains("<svg"))
        return {};
    QSvgRenderer renderer(data);
    const QSize size = renderer.defaultSize();
    if (!renderer.isValid() || size.isEmpty())
        return {};
    constexpr int kMargin = 6;
    QImage image(bound, QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::transparent);
    QRectF area(QPointF(), QSizeF(size).scaled(bound - QSize(2 * kMargin, 2 * kMargin), Qt::KeepAspectRatio));
    area.moveCenter(QRectF(image.rect()).center());
    QPainter painter(&image);
    painter.setRenderHint(QPainter::Antialiasing);
    renderer.render(&painter, area);
    return image;
}

/// Decodes a server's picture without trusting its size.
QImage decode(const QByteArray& data, QSize bound)
{
    if (const QImage svg = drawSvg(data, bound); !svg.isNull())
        return onChecks(svg);
    QBuffer buffer;
    buffer.setData(data);
    buffer.open(QIODevice::ReadOnly);
    QImageReader reader(&buffer);
    const QSize size = reader.size();
    if (!size.isValid() || size.width() > 8192 || size.height() > 8192)
        return {};
    reader.setScaledSize(size.scaled(bound, Qt::KeepAspectRatio));
    return onChecks(reader.read());
}

QLabel* textLabel()
{
    auto* label = new QLabel;
    label->setTextFormat(Qt::PlainText);
    label->setWordWrap(true);
    label->setMinimumWidth(0);
    return label;
}

QString duration(qint64 ms)
{
    const qint64 s = (ms + 500) / 1000;
    return QStringLiteral("%1:%2").arg(s / 60).arg(s % 60, 2, 10, QLatin1Char('0'));
}

} // namespace

OnlineResourcesPanel::OnlineResourcesPanel(AppContext& ctx, QWidget* parent)
    : PanelFrame(tr("Online Resources"), parent)
    , m_ctx(ctx)
{
    setObjectName(QStringLiteral("OnlineResourcesPanel"));
    setPanelKey(QStringLiteral("online_resources")); // in-app help: panel:online_resources
    setPanelInfo(this, tr("Online Resources"),
        tr("Searches free video, photos, audio and SVG icons and shows each result's author and "
           "licence; import a result or drag it onto the media pool or the timeline."));

    auto* body = new QWidget;
    auto* layout = new QVBoxLayout(body);
    layout->setContentsMargins(metrics::kSpaceS, metrics::kSpaceS, metrics::kSpaceS, metrics::kSpaceS);
    layout->setSpacing(metrics::kSpaceXs);

    auto* searchRow = new QHBoxLayout;
    m_search = new QLineEdit;
    m_search->setObjectName(QStringLiteral("OnlineSearch"));
    m_search->setPlaceholderText(tr("Search free media"));
    m_search->setClearButtonEnabled(true);
    m_search->setMaxLength(200);
    setSearchField(m_search);
    auto* go = new QPushButton(tr("Search"));
    go->setObjectName(QStringLiteral("OnlineSearchButton"));
    go->setAutoDefault(false);
    searchRow->addWidget(m_search, 1);
    searchRow->addWidget(go);
    layout->addLayout(searchRow);
    connect(m_search, &QLineEdit::returnPressed, this, &OnlineResourcesPanel::search);
    connect(go, &QPushButton::clicked, this, &OnlineResourcesPanel::search);

    m_tabs = new QTabBar;
    m_tabs->setObjectName(QStringLiteral("OnlineTabs"));
    m_tabs->setExpanding(false);
    m_tabs->setDrawBase(false);
    m_tabs->addTab(tr("Video"));
    m_tabs->addTab(tr("Photos"));
    m_tabs->addTab(tr("Audio"));
    m_tabs->addTab(tr("SVG"));
    m_tabs->setTabToolTip(int(Kind::Vector), tr("Icons, logos and drawings that stay sharp at any size"));
    layout->addWidget(m_tabs);

    auto combo = [](const char* name) {
        auto* box = new QComboBox;
        box->setObjectName(QLatin1String(name));
        box->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
        box->setMinimumContentsLength(5);
        return box;
    };
    m_service = combo("OnlineService");
    m_service->setToolTip(tr("The service that is searched."));
    layout->addWidget(m_service);
    m_filterRow = new QWidget;
    auto* filterLayout = new QHBoxLayout(m_filterRow);
    filterLayout->setContentsMargins(0, 0, 0, 0);
    for (const char* name : {"OnlineFilter1", "OnlineFilter2", "OnlineFilter3"}) {
        m_filters << combo(name);
        filterLayout->addWidget(m_filters.last(), 1);
        connect(m_filters.last(), &QComboBox::activated, this, &OnlineResourcesPanel::criteriaChanged);
    }
    layout->addWidget(m_filterRow);

    m_notice = textLabel();
    m_notice->setObjectName(QStringLiteral("OnlineNotice"));
    layout->addWidget(m_notice);
    m_addKey = new QPushButton(tr("Open Preferences"));
    m_addKey->setObjectName(QStringLiteral("OnlineAddKey"));
    m_addKey->setAutoDefault(false);
    layout->addWidget(m_addKey, 0, Qt::AlignLeft);
    connect(m_addKey, &QPushButton::clicked, this, [this] {
        if (m_ctx.actions && m_ctx.actions->contains(QStringLiteral("edit.preferences")))
            m_ctx.actions->action(QStringLiteral("edit.preferences"))->trigger();
        updateNotice();
    });

    m_status = textLabel();
    m_status->setObjectName(QStringLiteral("OnlineStatus"));
    m_status->hide();
    layout->addWidget(m_status);

    auto* list = new ResultList;
    m_list = list;
    list->payload = [this](int row) {
        return row >= 0 && row < m_results.size() ? m_results.at(row).toJson() : QByteArray();
    };
    m_list->setObjectName(QStringLiteral("OnlineResults"));
    m_list->setViewMode(QListView::IconMode);
    m_list->setIconSize(QSize(kThumbWidth, kThumbHeight));
    m_list->setGridSize(QSize(kThumbWidth + 12, kThumbHeight + 30));
    m_list->setResizeMode(QListView::Adjust);
    m_list->setMovement(QListView::Static);
    m_list->setTextElideMode(Qt::ElideRight);
    m_list->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    m_list->setDragDropMode(QAbstractItemView::DragOnly);
    m_list->setMinimumHeight(kThumbHeight + 40);
    m_list->viewport()->installEventFilter(this);
    layout->addWidget(m_list, 1);
    connect(m_list, &QListWidget::currentRowChanged, this, [this] { showDetails(); });
    connect(m_list, &QListWidget::itemDoubleClicked, this, [this] { importSelected(); });
    connect(m_list->verticalScrollBar(), &QScrollBar::valueChanged, this,
        &OnlineResourcesPanel::loadThumbnails);

    m_more = new QPushButton(tr("Load More"));
    m_more->setObjectName(QStringLiteral("OnlineMore"));
    m_more->setAutoDefault(false);
    m_more->hide();
    layout->addWidget(m_more);
    connect(m_more, &QPushButton::clicked, this, [this] { fetch(m_query.page + 1); });

    m_details = new QWidget;
    auto* details = new QVBoxLayout(m_details);
    details->setContentsMargins(0, 0, 0, 0);
    details->setSpacing(metrics::kSpaceXs);
    m_picture = new QLabel;
    m_picture->setObjectName(QStringLiteral("OnlinePreview"));
    m_picture->setAlignment(Qt::AlignCenter);
    m_picture->setMinimumWidth(0);
    m_picture->setFixedHeight(120);
    details->addWidget(m_picture);
    m_text = textLabel();
    m_text->setObjectName(QStringLiteral("OnlineDetails"));
    details->addWidget(m_text);
    m_warning = textLabel();
    m_warning->setObjectName(QStringLiteral("OnlineWarning"));
    details->addWidget(m_warning);
    m_link = new QLabel;
    m_link->setObjectName(QStringLiteral("OnlineSourceLink"));
    m_link->setTextFormat(Qt::RichText);
    m_link->setOpenExternalLinks(true);
    m_link->setWordWrap(true);
    details->addWidget(m_link);
    auto* buttons = new QHBoxLayout;
    m_play = new QPushButton(tr("Play"));
    m_play->setObjectName(QStringLiteral("OnlinePlay"));
    m_import = new QPushButton(tr("Import"));
    m_import->setObjectName(QStringLiteral("OnlineImport"));
    auto* credits = new QPushButton(tr("Copy Credits"));
    credits->setObjectName(QStringLiteral("OnlineCopyCredits"));
    for (QPushButton* b : {m_play, m_import, credits}) {
        b->setAutoDefault(false);
        buttons->addWidget(b);
    }
    buttons->addStretch(1);
    details->addLayout(buttons);
    m_details->hide();
    layout->addWidget(m_details);
    connect(m_play, &QPushButton::clicked, this, &OnlineResourcesPanel::playPreview);
    connect(m_import, &QPushButton::clicked, this, &OnlineResourcesPanel::importSelected);
    connect(credits, &QPushButton::clicked, this, [this] { online::copyCredits(m_ctx, window()); });

    // A short column (small window, several panels) scrolls instead of squeezing.
    auto* scroll = new QScrollArea;
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidgetResizable(true);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    scroll->setWidget(body);
    setContentWidget(scroll);

    fillServices();
    connect(m_tabs, &QTabBar::currentChanged, this, [this] {
        fillServices();
        criteriaChanged();
    });
    connect(m_service, &QComboBox::activated, this, [this] {
        m_chosenService.insert(int(kind()), m_service->currentData().toString());
        fillFilters();
        criteriaChanged();
    });
}

OnlineResourcesPanel::~OnlineResourcesPanel()
{
    stopPreview();
}

const Provider* OnlineResourcesPanel::service() const
{
    return online::provider(m_service->currentData().toString());
}

Kind OnlineResourcesPanel::kind() const
{
    return Kind(std::max(0, m_tabs->currentIndex()));
}

void OnlineResourcesPanel::fillServices()
{
    // The SVG tab starts with Iconify, its first service, not with the one of the tab before.
    const QString wanted = m_chosenService.value(int(kind()),
        kind() == Kind::Vector ? QString() : m_service->currentData().toString());
    m_service->clear();
    for (const Provider* p : online::providers())
        if (p->kinds().contains(kind()))
            m_service->addItem(p->name(), p->id());
    m_service->setCurrentIndex(std::max(0, m_service->findData(wanted)));
    fillFilters();
}

void OnlineResourcesPanel::fillFilters()
{
    const Provider* p = service();
    const QVector<online::Filter> filters = p ? p->filters(kind()) : QVector<online::Filter>();
    for (int i = 0; i < m_filters.size(); ++i) {
        QComboBox* box = m_filters.at(i);
        box->clear();
        box->setVisible(i < filters.size());
        if (i >= filters.size())
            continue;
        const online::Filter& f = filters.at(i);
        box->setProperty("filterId", f.id);
        box->setToolTip(f.label);
        for (const auto& [value, label] : f.options)
            box->addItem(!value.isEmpty() ? label
                    : f.unset.isEmpty() ? tr("%1: Any").arg(f.label)
                                        : f.unset,
                value);
    }
    updateNotice();
}

/// Says who will receive the words (until they have once), and asks for a missing key.
void OnlineResourcesPanel::updateNotice()
{
    const Provider* p = service();
    if (!p)
        return;
    const bool noKey = p->needsKey()
        && QSettings().value(QLatin1String(prefs::kPexelsKey)).toString().trimmed().isEmpty();
    const bool told = QSettings().value(QStringLiteral("online/told/") + p->id()).toBool();
    if (noKey)
        m_notice->setText(tr("%1 needs your own free key. Add it in Preferences.").arg(p->name()));
    else if (!told)
        m_notice->setText(tr("Your search words are sent to %1.").arg(p->name()));
    m_notice->setVisible(noKey || !told);
    m_addKey->setVisible(noKey);
}

/// Tab, service or filter changed. A search is repeated only for a service that already got
/// these words; nothing goes to another one without a new Search.
void OnlineResourcesPanel::criteriaChanged()
{
    const Provider* p = service();
    const bool again = p && !m_searchedService.isEmpty() && m_searchedService == p->id();
    clearResults();
    updateNotice();
    if (again)
        search();
}

void OnlineResourcesPanel::clearResults()
{
    stopPreview();
    delete m_searching;
    delete m_thumbOwner;
    m_thumbsRunning = 0;
    m_results.clear();
    m_list->clear();
    m_details->hide();
    m_more->hide();
    m_status->hide();
}

void OnlineResourcesPanel::search()
{
    const Provider* p = service();
    const QString words = m_search->text().simplified();
    if (!p || words.isEmpty())
        return;
    clearResults();
    m_query = {};
    m_query.kind = kind();
    m_query.text = words;
    const int count = int(p->filters(kind()).size());
    for (int i = 0; i < count && i < m_filters.size(); ++i)
        m_query.filters.insert(m_filters.at(i)->property("filterId").toString(),
            m_filters.at(i)->currentData().toString());
    fetch(1);
}

void OnlineResourcesPanel::fetch(int page, int attempt)
{
    const Provider* p = service();
    if (!p)
        return;
    const QString key = QSettings().value(QLatin1String(prefs::kPexelsKey)).toString().trimmed();
    if (p->needsKey() && key.isEmpty()) {
        updateNotice();
        return;
    }
    updateNotice(); // hides the sentence from the second search on
    delete m_searching;
    m_attempt = attempt;
    m_query.page = page;
    m_searchedService = p->id();
    QSettings().setValue(QStringLiteral("online/told/") + p->id(), true);
    auto* transfer = new Transfer(*p, this);
    m_searching = transfer;
    if (p->needsKey())
        transfer->setKey(key);
    connect(transfer, &Transfer::finished, this, &OnlineResourcesPanel::onSearchFinished);
    m_status->setText(tr("Searching %1…").arg(p->name()));
    m_status->show();
    m_more->setEnabled(false);
    transfer->get(p->searchUrl(m_query));
}

void OnlineResourcesPanel::onSearchFinished(const QString& error)
{
    auto* transfer = static_cast<Transfer*>(m_searching.data());
    const Provider* p = online::provider(m_searchedService);
    if (!transfer || !p)
        return;
    transfer->deleteLater();
    m_searching = nullptr;
    m_more->setEnabled(true);
    online::SearchPage page;
    // An error answer often explains itself better than the status code.
    if (error.isEmpty())
        page = p->parse(transfer->data(), m_query);
    else
        page.error = error;
    // Wikimedia's search is overloaded now and then and works again a second later: ask again after
    // 1, 2, 4 and 8 seconds while the panel says it is searching. A new search stops this.
    constexpr int kAttempts = 5;
    if (page.busy && m_attempt + 1 < kAttempts) {
        auto* pause = new QTimer(this);
        pause->setSingleShot(true);
        connect(pause, &QTimer::timeout, this, [this, pause] {
            m_searching = nullptr;
            pause->deleteLater();
            fetch(m_query.page, m_attempt + 1);
        });
        m_searching = pause;
        m_more->setEnabled(false);
        pause->start(1000 << m_attempt);
        return;
    }
    if (!page.error.isEmpty()) {
        m_status->setText(page.error);
        m_status->show();
        m_query.page = std::max(1, m_query.page - 1);
        return;
    }
    for (const Result& r : std::as_const(page.results))
        addResult(r);
    m_more->setVisible(page.hasMore && !page.results.isEmpty());
    // Pexels asks for a prominent link wherever its results are shown.
    m_link->clear();
    if (p->needsKey())
        m_status->setText(tr("Photos and videos provided by Pexels: %1")
                              .arg(p->homepage().toString()));
    else
        m_status->setText(tr("Results from %1").arg(p->name()));
    if (m_results.isEmpty())
        m_status->setText(tr("Nothing found."));
    m_status->show();
    QTimer::singleShot(0, this, &OnlineResourcesPanel::loadThumbnails);
}

void OnlineResourcesPanel::addResult(const Result& result)
{
    m_results.append(result);
    const QString type = result.kind == Kind::Audio ? QStringLiteral("audio-x-generic")
        : result.kind == Kind::Video                ? QStringLiteral("video-x-generic")
                                                    : QStringLiteral("image-x-generic");
    const QString title = result.title.isEmpty() ? tr("Untitled") : result.title;
    auto* item = new QListWidgetItem(QIcon::fromTheme(type),
        result.durationMs > 0 ? duration(result.durationMs) + QLatin1Char(' ') + title : title);
    // A full cell from the start: the thumbnail arrives after the item is laid out.
    item->setSizeHint(m_list->gridSize());
    // Tooltips are rich text when they look like it: keep the server's words plain.
    item->setToolTip(QStringLiteral("%1\n%2\n%3")
                         .arg(title, result.author, result.licence)
                         .toHtmlEscaped()
                         .replace(QLatin1Char('\n'), QLatin1String("<br>")));
    m_list->addItem(item);
}

void OnlineResourcesPanel::loadThumbnails()
{
    const Provider* p = online::provider(m_searchedService);
    if (!p || !isVisible())
        return;
    if (!m_thumbOwner)
        m_thumbOwner = new QObject(this);
    const QRect seen = m_list->viewport()->rect().adjusted(0, -kThumbHeight, 0, kThumbHeight);
    for (int row = 0; row < m_list->count() && m_thumbsRunning < kParallelThumbs; ++row) {
        QListWidgetItem* item = m_list->item(row);
        if (item->data(kRequested).toBool() || m_results.at(row).thumbUrl.isEmpty()
            || !seen.intersects(m_list->visualItemRect(item)))
            continue;
        item->setData(kRequested, true);
        ++m_thumbsRunning;
        auto* transfer = new Transfer(*p, m_thumbOwner);
        transfer->setMaxBytes(kMaxImageBytes);
        connect(transfer, &Transfer::finished, this, [this, transfer, row](const QString& error) {
            --m_thumbsRunning;
            transfer->deleteLater();
            const QImage image = error.isEmpty()
                ? decode(transfer->data(), QSize(kThumbWidth, kThumbHeight))
                : QImage();
            if (!image.isNull() && row < m_list->count())
                m_list->item(row)->setIcon(QPixmap::fromImage(image));
            loadThumbnails();
        });
        transfer->get(m_results.at(row).thumbUrl);
    }
}

const Result* OnlineResourcesPanel::selected() const
{
    const int row = m_list->currentRow();
    return row >= 0 && row < m_results.size() ? &m_results.at(row) : nullptr;
}

void OnlineResourcesPanel::showDetails()
{
    stopPreview();
    const Result* r = selected();
    m_details->setVisible(r != nullptr);
    if (!r)
        return;
    QStringList lines {r->title.isEmpty() ? tr("Untitled") : r->title,
        tr("Author: %1").arg(r->author.isEmpty() ? tr("unknown") : r->author),
        tr("Licence: %1").arg(r->licence.isEmpty() ? tr("not stated") : r->licence)};
    if (r->width > 0 && r->height > 0)
        lines << QStringLiteral("%1 × %2").arg(r->width).arg(r->height);
    m_text->setText(lines.join(QLatin1Char('\n')));
    const QStringList warnings = online::licenceWarnings(r->credit(QDateTime::currentDateTimeUtc()));
    m_warning->setText(warnings.join(QLatin1Char('\n')));
    m_warning->setVisible(!warnings.isEmpty());
    const Provider* p = online::provider(r->provider);
    m_link->setText(r->sourceUrl.isEmpty()
            ? QString()
            : QStringLiteral("<a href=\"%1\">%2</a>")
                  .arg(r->sourceUrl.toString(QUrl::FullyEncoded).toHtmlEscaped(),
                      tr("Source page on %1").arg(p ? p->name() : QString()).toHtmlEscaped()));
    m_link->setToolTip(r->sourceUrl.host());
    const bool still = r->kind == Kind::Photo || r->kind == Kind::Vector;
    m_play->setVisible(!still && !r->previewUrl.isEmpty());
    m_play->setEnabled(true);
    m_play->setText(tr("Play"));

    // The larger picture (the thumbnail of a video or a sound).
    m_picture->clear();
    const QUrl url = still && !r->previewUrl.isEmpty() ? r->previewUrl : r->thumbUrl;
    m_picture->setVisible(!url.isEmpty());
    if (url.isEmpty() || !p)
        return;
    auto* transfer = new Transfer(*p, this);
    m_previewing = transfer;
    transfer->setMaxBytes(kMaxImageBytes);
    connect(transfer, &Transfer::finished, this, [this, transfer](const QString& error) {
        transfer->deleteLater();
        const QImage image = error.isEmpty()
            ? decode(transfer->data(), QSize(std::max(120, m_picture->width()), m_picture->height()))
            : QImage();
        if (!image.isNull())
            m_picture->setPixmap(QPixmap::fromImage(image));
    });
    transfer->get(url);
}

/// Downloads the small rendition and plays it from the file: the player never goes online, so
/// the allow-list and the cookie rules hold for previews too.
void OnlineResourcesPanel::playPreview()
{
    const Result* r = selected();
    if (!r)
        return;
    if (m_player && m_player->playbackState() == QMediaPlayer::PlayingState) {
        m_player->stop();
        m_play->setText(tr("Play"));
        return;
    }
    const Provider* p = online::provider(r->provider);
    if (!p)
        return;
    stopPreview();
    m_previewDir = std::make_unique<QTemporaryDir>();
    if (!m_previewDir->isValid())
        return;
    const QString suffix = online::mediaExtension(r->previewUrl.fileName().section(QLatin1Char('.'), -1));
    const QString path
        = m_previewDir->filePath(QStringLiteral("preview.") + (suffix.isEmpty() ? r->extension : suffix));
    auto* transfer = new Transfer(*p, this);
    m_previewing = transfer;
    transfer->setMaxBytes(kMaxPreviewBytes);
    m_play->setEnabled(false);
    m_play->setText(tr("Loading…"));
    const bool video = r->kind == Kind::Video;
    connect(transfer, &Transfer::finished, this, [this, transfer, path, video](const QString& error) {
        transfer->deleteLater();
        m_play->setEnabled(true);
        if (!error.isEmpty()) {
            m_play->setText(tr("Play"));
            m_status->setText(error);
            m_status->show();
            return;
        }
        if (!m_player) {
            m_player = new QMediaPlayer(this);
            m_audio = new QAudioOutput(this);
            m_player->setAudioOutput(m_audio);
            m_sink = new QVideoSink(this);
            connect(m_sink, &QVideoSink::videoFrameChanged, this, [this](const QVideoFrame& frame) {
                const QImage image = frame.toImage();
                if (!image.isNull())
                    m_picture->setPixmap(QPixmap::fromImage(
                        image.scaled(m_picture->size(), Qt::KeepAspectRatio)));
            });
            connect(m_player, &QMediaPlayer::playbackStateChanged, this,
                [this](QMediaPlayer::PlaybackState state) {
                    m_play->setText(state == QMediaPlayer::PlayingState ? tr("Stop") : tr("Play"));
                });
        }
        m_player->setVideoSink(m_sink);
        if (video)
            m_picture->show();
        m_player->setSource(QUrl::fromLocalFile(path));
        m_player->play();
    });
    transfer->download(r->previewUrl, path);
}

void OnlineResourcesPanel::stopPreview()
{
    delete m_previewing;
    if (m_player) {
        m_player->stop();
        m_player->setSource(QUrl());
    }
    m_previewDir.reset();
}

void OnlineResourcesPanel::importSelected()
{
    if (const Result* r = selected())
        online::importResult(m_ctx, *r, this);
}

void OnlineResourcesPanel::showEvent(QShowEvent* event)
{
    PanelFrame::showEvent(event);
    updateNotice(); // a key may have been added meanwhile
    QTimer::singleShot(0, this, &OnlineResourcesPanel::loadThumbnails);
}

void OnlineResourcesPanel::hideEvent(QHideEvent* event)
{
    stopPreview();
    PanelFrame::hideEvent(event);
}

bool OnlineResourcesPanel::eventFilter(QObject* watched, QEvent* event)
{
    if (watched == m_list->viewport() && event->type() == QEvent::Resize)
        QTimer::singleShot(0, this, &OnlineResourcesPanel::loadThumbnails);
    return PanelFrame::eventFilter(watched, event);
}

} // namespace kk
