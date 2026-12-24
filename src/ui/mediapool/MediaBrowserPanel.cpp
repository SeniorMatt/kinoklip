// SPDX-License-Identifier: GPL-3.0-or-later
// MediaBrowserPanel implementation.
#include "ui/mediapool/MediaBrowserPanel.h"

#include "ui/common/AppContext.h"
#include "ui/common/FolderImport.h"
#include "ui/common/SmoothWheelScroller.h"
#include "ui/common/Icons.h"
#include "platform/FileManager.h"
#include "ui/common/MediaImport.h"
#include "ui/common/PanelInfo.h"
#include "ui/common/PanelSplitter.h"
#include "ui/common/SchemeColors.h"
#include "ui/common/StyleTokens.h"
#include "ui/common/UiFonts.h"
#include "media/MediaCache.h"
#include "core/MediaPool.h"
#include "core/Project.h"
#include "ui/dialogs/CloneToolDialog.h"

#include <algorithm>
#include <QApplication>
#include <QActionGroup>
#include <QButtonGroup>
#include <QLineEdit>
#include <QListView>
#include <QPainter>
#include <QSlider>
#include <QStackedWidget>
#include <QStyledItemDelegate>
#include <QToolButton>
#include <cmath>
#include <functional>
#include <QDir>
#include <QFileInfo>
#include <QFileSystemModel>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QMenu>
#include <QMouseEvent>
#include <QPushButton>
#include <QSortFilterProxyModel>
#include <QSplitter>
#include <QStandardPaths>
#include <QTreeView>
#include <QVBoxLayout>

namespace kk {

namespace {
constexpr int kNameColumnWidth = 190;
constexpr int kMinPoster = 64;
constexpr int kMaxPoster = 240;
constexpr int kDefaultPoster = 112; ///< Resolve 21: 112 x 63 px thumbnails
constexpr int kSizeColumn = 1;
constexpr int kTypeColumn = 2;
constexpr int kDateColumn = 3;

/// Hides directories from the file list. QFileSystemModel keeps nodes for the ancestors of
/// every path it has seen (e.g. the working directory) even with a Files-only filter.
class FilesOnlyProxy final : public QSortFilterProxyModel
{
public:
    using QSortFilterProxyModel::QSortFilterProxyModel;

protected:
    bool filterAcceptsRow(int row, const QModelIndex& parent) const override
    {
        const auto* fs = static_cast<const QFileSystemModel*>(sourceModel());
        const QModelIndex index = fs->index(row, 0, parent);
        // Keep the ancestors of the listed folder (they hold the rows), hide other folders.
        if (!fs->isDir(index))
            return m_search.isEmpty() || fs->fileName(index).contains(m_search, Qt::CaseInsensitive);
        return m_folder.startsWith(fs->filePath(index));
    }

public:
    QString m_folder; ///< folder being listed
    QString m_search; ///< only file names containing this text
};
/// A header button that draws one of two generic glyphs the icon set has no name for: a panel
/// with a side column, or a sort (descending bars with an arrow).
class GlyphButton final : public QToolButton
{
public:
    enum class Glyph { Sidebar, Sort };
    GlyphButton(Glyph glyph, QWidget* parent = nullptr)
        : QToolButton(parent)
        , m_glyph(glyph)
    {
        setAutoRaise(true);
        setFocusPolicy(Qt::NoFocus);
        setFixedSize(26, 22);
    }

protected:
    void paintEvent(QPaintEvent* event) override
    {
        QToolButton::paintEvent(event); // hover / checked background
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        QColor ink = palette().color(
            isEnabled() ? QPalette::Active : QPalette::Disabled, QPalette::ButtonText);
        QPen pen(ink, 1.3);
        p.setPen(pen);
        const QPointF c = QRectF(rect()).center();
        if (m_glyph == Glyph::Sidebar) {
            const QRectF box(c.x() - 8, c.y() - 7, 16, 14);
            p.drawRoundedRect(box, 1.5, 1.5);
            p.drawLine(QPointF(box.left() + 5, box.top()), QPointF(box.left() + 5, box.bottom()));
            p.fillRect(QRectF(box.left() + 1, box.top() + 1, 4, box.height() - 2), ink);
        } else {
            for (int i = 0; i < 3; ++i) {
                const qreal y = c.y() - 5 + i * 5;
                p.drawLine(QPointF(c.x() - 9, y), QPointF(c.x() - 9 + 11 - i * 3, y));
            }
            p.drawLine(QPointF(c.x() + 7, c.y() - 6), QPointF(c.x() + 7, c.y() + 6));
            p.drawLine(QPointF(c.x() + 7, c.y() + 6), QPointF(c.x() + 4, c.y() + 3));
            p.drawLine(QPointF(c.x() + 7, c.y() + 6), QPointF(c.x() + 10, c.y() + 3));
        }
    }

private:
    Glyph m_glyph;
};

/// Rows of the folder list and the clip list: 27 px high as in Resolve 21.
class RowDelegate final : public QStyledItemDelegate
{
public:
    using QStyledItemDelegate::QStyledItemDelegate;
    QSize sizeHint(const QStyleOptionViewItem& option, const QModelIndex& index) const override
    {
        QSize size = QStyledItemDelegate::sizeHint(option, index);
        if (style::resolveLook())
            size.setHeight(27);
        return size;
    }
};

/// Thumbnail tiles of the clip browser: a poster with a thin frame (accent when the file is
/// already in the media pool) and the file name centred below.
class ClipTileDelegate final : public QStyledItemDelegate
{
public:
    ClipTileDelegate(QFileSystemModel* files, QSortFilterProxyModel* proxy,
        std::function<bool(const QString&)> inPool, QObject* parent)
        : QStyledItemDelegate(parent)
        , m_files(files)
        , m_proxy(proxy)
        , m_inPool(std::move(inPool))
    {
    }

    void setPosterWidth(int width) { m_posterWidth = width; }
    [[nodiscard]] int posterWidth() const { return m_posterWidth; }
    [[nodiscard]] int posterHeight() const { return m_posterWidth * 9 / 16; }
    [[nodiscard]] QSize cellSize() const
    {
        return {m_posterWidth + 2 * kSidePad, posterHeight() + kTopPad + kNameArea};
    }

    QSize sizeHint(const QStyleOptionViewItem&, const QModelIndex&) const override
    {
        return cellSize();
    }

    void paint(QPainter* p, const QStyleOptionViewItem& option, const QModelIndex& index) const override
    {
        const QString path = m_files->filePath(m_proxy->mapToSource(index));
        const QRect cell = option.rect;
        const QRect poster(cell.left() + kSidePad, cell.top() + kTopPad, m_posterWidth, posterHeight());
        const bool selected = option.state & QStyle::State_Selected;
        const QPalette& pal = option.palette;
        p->save();
        // The accent of the application: the view's own palette is dimmed in the Resolve look
        // (its Highlight is a darker panel colour, fine for rows, invisible on a tile).
        // The Resolve look's own Highlight is a grey-violet: a light frame stands out on the dark panel.
        const QColor accent = style::resolveLook() ? QColor(0xe6, 0xe6, 0xee)
                                                   : QApplication::palette().color(QPalette::Highlight);
        if (selected) {
            // Like the Media Pool's tiles: a soft fill over the whole cell, the frame below.
            QColor bg = accent;
            bg.setAlphaF(style::resolveLook() ? 0.18f : 0.25f);
            p->setRenderHint(QPainter::Antialiasing);
            p->setPen(Qt::NoPen);
            p->setBrush(bg);
            p->drawRoundedRect(QRectF(cell).adjusted(1, 1, -1, -1), 4, 4);
        }
        p->fillRect(poster, QColor(Qt::black));
        // The 2 px frame is part of the 112 x 63 px tile; the picture sits inside it.
        const QRect inner = poster.adjusted(2, 2, -2, -2);
        QImage image = media::MediaCache::instance().posterFrame(path, posterHeight() * 2);
        if (!image.isNull()) {
            const QSize fit = image.size().scaled(inner.size(), Qt::KeepAspectRatio);
            QRect target(QPoint(), fit);
            target.moveCenter(inner.center());
            p->setRenderHint(QPainter::SmoothPixmapTransform);
            p->drawImage(target, image);
        } else if (isAudioFile(path)) {
            // No picture: a dark tile with a waveform, in the positive colour.
            p->fillRect(inner, pal.color(QPalette::Base).darker(115));
            p->setPen(QPen(schemeColors().positive, 2));
            const qreal mid = inner.center().y();
            for (int x = poster.left() + 6; x < poster.right() - 6; x += 4) {
                const qreal h = 4 + 5 * std::abs(std::sin(x * 0.45));
                p->drawLine(QPointF(x, mid - h), QPointF(x, mid + h));
            }
        }
        // Frame: 2 px, the accent while the clip is in the pool, a dark line otherwise.
        QColor frame = pal.color(QPalette::Dark);
        if (m_inPool && m_inPool(path))
            frame = style::resolveLook() ? QColor(0xfa, 0x5b, 0x4a) : schemeColors().negative;
        if (selected)
            frame = accent;
        p->setPen(QPen(frame, 2, Qt::SolidLine, Qt::SquareCap, Qt::MiterJoin));
        p->setBrush(Qt::NoBrush);
        p->drawRoundedRect(QRectF(poster).adjusted(1, 1, -1, -1), 2, 2);
        // Name.
        p->setFont(uifonts::font(uifonts::Role::Small));
        // The label is on the soft fill, not on the solid highlight: the normal text colour reads on it.
        p->setPen(pal.color(QPalette::Text));
        const QRect nameRect(cell.left() + 2, poster.bottom() + 8, cell.width() - 4, 18);
        const QString name = p->fontMetrics().elidedText(
            index.data(Qt::DisplayRole).toString(), Qt::ElideMiddle, nameRect.width());
        p->drawText(nameRect, Qt::AlignHCenter | Qt::AlignTop, name);
        p->restore();
    }

    static constexpr int kSidePad = 21; ///< cell edge to poster edge: pitch = poster + 42
    static constexpr int kTopPad = 8;
    static constexpr int kNameArea = 37;

private:
    static bool isAudioFile(const QString& path)
    {
        static const QStringList ext {QStringLiteral("wav"), QStringLiteral("mp3"),
            QStringLiteral("flac"), QStringLiteral("aac"), QStringLiteral("m4a"),
            QStringLiteral("ogg"), QStringLiteral("opus"), QStringLiteral("aif"),
            QStringLiteral("aiff")};
        return ext.contains(QFileInfo(path).suffix().toLower());
    }

    QFileSystemModel* m_files;
    QSortFilterProxyModel* m_proxy;
    std::function<bool(const QString&)> m_inPool;
    int m_posterWidth = 112;
};

} // namespace

MediaBrowserPanel::MediaBrowserPanel(AppContext& ctx, QWidget* parent)
    : PanelFrame(tr("Media Storage"), parent)
    , m_ctx(ctx)
{
    setPanelInfo(this, tr("Media Storage"),
        tr("Browses the folders of this computer and adds media files to the media pool."));
    setObjectName(QStringLiteral("MediaBrowserPanel"));

    // ---- Header: the title bar carries the whole toolbar of the browser ----
    auto* sidebar = new GlyphButton(GlyphButton::Glyph::Sidebar);
    sidebar->setToolTip(tr("Show or hide the folder list"));
    m_back = new QToolButton;
    m_back->setText(QStringLiteral("‹"));
    m_back->setToolTip(tr("Back"));
    m_forward = new QToolButton;
    m_forward->setText(QStringLiteral("›"));
    m_forward->setToolTip(tr("Forward"));
    for (QToolButton* b : {m_back, m_forward}) {
        b->setAutoRaise(true);
        b->setFocusPolicy(Qt::NoFocus);
        b->setFixedSize(20, 22);
        b->setFont(uifonts::font(uifonts::Role::Title)); // 16 px: the chevrons read as arrows
    }
    auto separator = [] {
        auto* line = new QFrame;
        line->setFrameShape(QFrame::VLine);
        line->setFixedHeight(22);
        return line;
    };
    addTitleBarLeadingWidget(sidebar);
    addTitleBarLeadingWidget(separator());
    addTitleBarLeadingWidget(m_back);
    addTitleBarLeadingWidget(m_forward);
    addTitleBarLeadingWidget(separator());

    m_zoom = new QSlider(Qt::Horizontal);
    m_zoom->setObjectName(QStringLiteral("ClipBrowserZoom"));
    m_zoom->setRange(kMinPoster, kMaxPoster);
    m_zoom->setValue(kDefaultPoster);
    m_zoom->setFixedWidth(112);
    m_zoom->setToolTip(tr("Thumbnail size"));
    addTitleBarWidget(m_zoom);

    auto* sort = new GlyphButton(GlyphButton::Glyph::Sort);
    sort->setObjectName(QStringLiteral("ClipBrowserSort"));
    sort->setToolTip(tr("Sort by"));
    sort->setPopupMode(QToolButton::InstantPopup);
    sort->setStyleSheet(QStringLiteral("QToolButton::menu-indicator{image:none;}"));
    auto* sortMenu = new QMenu(sort);
    auto* sortGroup = new QActionGroup(sortMenu);
    const struct { const char* label; int column; } sorts[] = {
        {QT_TR_NOOP("Name"), 0}, {QT_TR_NOOP("Size"), kSizeColumn}, {QT_TR_NOOP("Date Modified"), kDateColumn}};
    for (const auto& entry : sorts) {
        QAction* a = sortMenu->addAction(tr(entry.label));
        a->setCheckable(true);
        a->setChecked(entry.column == 0);
        sortGroup->addAction(a);
        connect(a, &QAction::triggered, this, [this, column = entry.column] {
            m_list->sortByColumn(column, m_list->header()->sortIndicatorOrder());
        });
    }
    sortMenu->addSeparator();
    QAction* descending = sortMenu->addAction(tr("Descending"));
    descending->setCheckable(true);
    connect(descending, &QAction::toggled, this, [this](bool on) {
        m_list->sortByColumn(m_list->header()->sortIndicatorSection(),
            on ? Qt::DescendingOrder : Qt::AscendingOrder);
    });
    sort->setMenu(sortMenu);
    addTitleBarWidget(separator());
    addTitleBarWidget(sort);

    m_gridButton = new QToolButton;
    m_gridButton->setIcon(icon(QStringLiteral("grid_view")));
    m_gridButton->setToolTip(tr("Thumbnail view"));
    m_listButton = new QToolButton;
    m_listButton->setIcon(icon(QStringLiteral("list_view")));
    m_listButton->setToolTip(tr("List view"));
    for (QToolButton* b : {m_gridButton, m_listButton}) {
        b->setAutoRaise(true);
        b->setCheckable(true);
        b->setFocusPolicy(Qt::NoFocus);
        b->setFixedSize(26, 22);
        addTitleBarWidget(b);
    }
    m_gridButton->setChecked(true);
    auto* viewGroup = new QButtonGroup(this);
    viewGroup->setExclusive(true);
    viewGroup->addButton(m_gridButton, 0);
    viewGroup->addButton(m_listButton, 1);

    auto* searchButton = new QToolButton;
    searchButton->setIcon(icon(QStringLiteral("search")));
    searchButton->setToolTip(tr("Search"));
    searchButton->setAutoRaise(true);
    searchButton->setCheckable(true);
    searchButton->setFocusPolicy(Qt::NoFocus);
    searchButton->setFixedSize(26, 22);
    addTitleBarWidget(searchButton);

    // "..." menu: where the removed buttons went (Add to Media Pool, Clone Tool) and the places.
    auto* more = new QToolButton;
    more->setObjectName(QStringLiteral("ClipBrowserOptions"));
    more->setText(QStringLiteral("…"));
    more->setToolTip(tr("Media Storage options"));
    more->setAutoRaise(true);
    more->setFocusPolicy(Qt::NoFocus);
    more->setPopupMode(QToolButton::InstantPopup);
    more->setStyleSheet(QStringLiteral("QToolButton::menu-indicator{image:none;}"));
    auto* moreMenu = new QMenu(more);
    m_add = moreMenu->addAction(icon(QStringLiteral("import")), tr("Add to Media Pool"));
    m_clone = moreMenu->addAction(icon(QStringLiteral("folder")), tr("Clone Tool"));
    m_clone->setObjectName(QStringLiteral("cloneToolButton"));
    moreMenu->addSeparator();
    struct Place
    {
        QStandardPaths::StandardLocation location;
        const char* label;
    };
    const Place places[] = {
        {QStandardPaths::HomeLocation, QT_TR_NOOP("Home")},
        {QStandardPaths::MoviesLocation, QT_TR_NOOP("Videos")},
        {QStandardPaths::PicturesLocation, QT_TR_NOOP("Pictures")},
        {QStandardPaths::MusicLocation, QT_TR_NOOP("Music")},
        {QStandardPaths::DesktopLocation, QT_TR_NOOP("Desktop")},
    };
    QStringList seen;
    for (const Place& place : places) {
        const QString path = QStandardPaths::writableLocation(place.location);
        if (path.isEmpty() || !QDir(path).exists() || seen.contains(path))
            continue;
        seen.append(path);
        moreMenu->addAction(icon(QStringLiteral("folder")), tr(place.label), this,
            [this, path] { setRootPath(path); });
    }
    moreMenu->addAction(icon(QStringLiteral("folder")), tr("File System"), this,
        [this] { setRootPath(QDir::rootPath()); });
    more->setMenu(moreMenu);
    // The same action as a visible button, so adding clips does not hide in the "..." menu.
    auto* addButton = new QToolButton;
    addButton->setObjectName(QStringLiteral("ClipBrowserAdd"));
    addButton->setDefaultAction(m_add);
    addButton->setToolButtonStyle(Qt::ToolButtonIconOnly);
    addButton->setAutoRaise(true);
    addButton->setFocusPolicy(Qt::NoFocus);
    addButton->setFixedSize(26, 22);
    addTitleBarWidget(addButton);
    addTitleBarWidget(more);

    auto* content = new QWidget;
    auto* layout = new QHBoxLayout(content);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);

    // ---- Folder tree ----
    m_dirs = new QFileSystemModel(this);
    m_dirs->setFilter(QDir::AllDirs | QDir::NoDotAndDotDot | QDir::Drives);
    m_dirs->setReadOnly(true);
    m_tree = new QTreeView;
    m_tree->setObjectName(QStringLiteral("ClipBrowserFolders"));
    m_tree->setModel(m_dirs);
    m_tree->setHeaderHidden(true);
    m_tree->setFrameShape(QFrame::NoFrame);
    m_tree->setUniformRowHeights(true);
    for (int column = 1; column < m_dirs->columnCount(); ++column)
        m_tree->hideColumn(column);
    m_tree->setContextMenuPolicy(Qt::CustomContextMenu);
    m_tree->setItemDelegate(new RowDelegate(m_tree));

    // ---- Media files of the selected folder ----
    m_files = new QFileSystemModel(this);
    m_files->setFilter(QDir::Files | QDir::NoDotAndDotDot);
    m_files->setReadOnly(true);
    m_files->setNameFilters(mediaFileNamePatterns());
    m_files->setNameFilterDisables(false); // hide, rather than grey out, non-media files
    m_filesProxy = new FilesOnlyProxy(this);
    m_filesProxy->setSourceModel(m_files);
    m_filesProxy->setSortCaseSensitivity(Qt::CaseInsensitive);
    m_list = new QTreeView;
    m_list->setObjectName(QStringLiteral("ClipBrowserList"));
    m_list->setModel(m_filesProxy);
    m_list->setRootIsDecorated(false);
    m_list->setUniformRowHeights(true);
    m_list->setFrameShape(QFrame::NoFrame);
    m_list->setSelectionMode(QAbstractItemView::ExtendedSelection);
    m_list->setSortingEnabled(true);
    m_list->sortByColumn(0, Qt::AscendingOrder);
    m_list->setContextMenuPolicy(Qt::CustomContextMenu);
    m_list->setDragEnabled(true); // drag the files into the Media Pool
    m_list->setDragDropMode(QAbstractItemView::DragOnly);
    m_list->setItemDelegate(new RowDelegate(m_list));
    m_list->hideColumn(kTypeColumn);
    m_list->header()->resizeSection(0, kNameColumnWidth);
    m_list->header()->setSectionResizeMode(kSizeColumn, QHeaderView::ResizeToContents);
    m_list->header()->setSectionResizeMode(kDateColumn, QHeaderView::ResizeToContents);

    // Thumbnail view of the same files and selection.
    m_thumbs = new QListView;
    m_thumbs->setObjectName(QStringLiteral("ClipBrowserThumbnails"));
    m_thumbs->setModel(m_filesProxy);
    m_thumbs->setSelectionModel(m_list->selectionModel());
    m_thumbs->setViewMode(QListView::IconMode);
    m_thumbs->setMovement(QListView::Static);
    m_thumbs->setResizeMode(QListView::Adjust);
    m_thumbs->setUniformItemSizes(true);
    m_thumbs->setSpacing(0);
    m_thumbs->setWrapping(true);
    m_thumbs->setFrameShape(QFrame::NoFrame);
    m_thumbs->setSelectionMode(QAbstractItemView::ExtendedSelection);
    m_thumbs->setContextMenuPolicy(Qt::CustomContextMenu);
    m_thumbs->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_thumbs->setDragEnabled(true); // drag the files into the Media Pool
    m_thumbs->setDragDropMode(QAbstractItemView::DragOnly);
    m_thumbs->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    new SmoothWheelScroller(
        m_thumbs, [this] { return std::max(1, m_thumbs->gridSize().height()); }, 0.4);
    m_list->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    new SmoothWheelScroller(
        m_list, [this] { return std::max(1, m_list->sizeHintForRow(0)); }, 3.0);
    auto* tiles = new ClipTileDelegate(
        m_files, m_filesProxy,
        [this](const QString& path) {
            return m_ctx.project && m_ctx.project->mediaPool()->itemByPath(path) != nullptr;
        },
        m_thumbs);
    m_tiles = tiles;
    m_thumbs->setItemDelegate(tiles);
    applyPosterWidth(kDefaultPoster);
    connect(&media::MediaCache::instance(), &media::MediaCache::posterFrameReady, m_thumbs,
        [this] { m_thumbs->viewport()->update(); });
    connect(m_zoom, &QSlider::valueChanged, this, [this](int width) { applyPosterWidth(width); });

    // The thumbnails sit 8 px under the header and 18 px in from the folder list (a margin
    // around the view, so the tiles' own cell padding stays the pitch).
    auto* thumbHost = new QWidget;
    auto* thumbLayout = new QVBoxLayout(thumbHost);
    thumbLayout->setContentsMargins(18, 8, 0, 0);
    thumbLayout->setSpacing(0);
    m_search = new QLineEdit;
    m_search->setPlaceholderText(tr("Search"));
    m_search->setClearButtonEnabled(true);
    m_search->hide();
    thumbLayout->addWidget(m_thumbs, 1);

    auto* right = new QWidget;
    auto* rightLayout = new QVBoxLayout(right);
    rightLayout->setContentsMargins(0, 0, 0, 0);
    rightLayout->setSpacing(0);
    m_stack = new QStackedWidget;
    m_stack->addWidget(thumbHost);
    m_stack->addWidget(m_list);
    rightLayout->addWidget(m_search);
    rightLayout->addWidget(m_stack, 1);

    m_split = new PanelSplitter(Qt::Horizontal);
    m_split->setChildrenCollapsible(false);
    m_split->setHandleWidth(1);
    m_split->addWidget(m_tree);
    m_split->addWidget(right);
    m_split->setStretchFactor(1, 1);
    m_split->setSizes({250, 500});
    layout->addWidget(m_split, 1);
    setContentWidget(content);

    connect(sidebar, &QToolButton::clicked, m_tree, [this] { m_tree->setVisible(!m_tree->isVisible()); });
    connect(m_back, &QToolButton::clicked, this, [this] { navigateHistory(-1); });
    connect(m_forward, &QToolButton::clicked, this, [this] { navigateHistory(1); });
    connect(viewGroup, &QButtonGroup::idClicked, m_stack, &QStackedWidget::setCurrentIndex);
    connect(searchButton, &QToolButton::toggled, this, [this](bool on) {
        m_search->setVisible(on);
        if (on)
            m_search->setFocus();
        else
            m_search->clear();
    });
    connect(m_search, &QLineEdit::textChanged, this, [this](const QString& text) {
        static_cast<FilesOnlyProxy*>(m_filesProxy)->m_search = text;
        m_filesProxy->invalidate();
    });
    connect(m_tree->selectionModel(), &QItemSelectionModel::currentChanged, this,
        [this](const QModelIndex& index) {
            if (index.isValid())
                showFolder(m_dirs->filePath(index));
        });
    connect(m_list->selectionModel(), &QItemSelectionModel::selectionChanged, this,
        &MediaBrowserPanel::updateButton);
    connect(m_list->selectionModel(), &QItemSelectionModel::currentChanged, this,
        [this](const QModelIndex& index) {
            if (index.isValid())
                emit fileSelected(m_files->filePath(m_filesProxy->mapToSource(index)));
        });
    connect(m_list, &QTreeView::doubleClicked, this, [this] { addSelectedToMediaPool(); });
    connect(m_thumbs, &QListView::doubleClicked, this, [this] { addSelectedToMediaPool(); });
    connect(m_add, &QAction::triggered, this, [this] { addSelectedToMediaPool(); });
    connect(m_clone, &QAction::triggered, this, [this] { openCloneTool(m_folder); });
    auto fileMenu = [this](QWidget* view, const QPoint& pos) {
        if (selectedFiles().isEmpty())
            return;
        QMenu menu(this);
        menu.addAction(icon(QStringLiteral("import")), tr("Add to Media Pool"), this,
            [this] { addSelectedToMediaPool(); });
        menu.addAction(tr("Show in File Manager"), this,
            [this] { platform::showInFileManager(selectedFiles().value(0)); });
        menu.exec(static_cast<QAbstractScrollArea*>(view)->viewport()->mapToGlobal(pos));
    };
    connect(m_list, &QWidget::customContextMenuRequested, this,
        [fileMenu, this](const QPoint& pos) { fileMenu(m_list, pos); });
    connect(m_thumbs, &QWidget::customContextMenuRequested, this,
        [fileMenu, this](const QPoint& pos) { fileMenu(m_thumbs, pos); });

    connect(m_tree, &QWidget::customContextMenuRequested, this, [this](const QPoint& pos) {
        const QModelIndex index = m_tree->indexAt(pos);
        if (!index.isValid())
            return;
        const QString folder = m_dirs->filePath(index);
        QMenu menu(this);
        menu.addAction(icon(QStringLiteral("import")), tr("Add Folder into Media Pool"), this,
            [this, folder] { addFolderToMediaPool(folder, false); });
        menu.addAction(icon(QStringLiteral("folder")),
            tr("Add Folder and Subfolders into Media Pool (Create Bins)"), this,
            [this, folder] { addFolderToMediaPool(folder, true); });
        menu.addAction(icon(QStringLiteral("folder")), tr("Clone Folder..."), this,
            [this, folder] { openCloneTool(folder); });
        menu.exec(m_tree->viewport()->mapToGlobal(pos));
    });

    applyViewColors();
    qApp->installEventFilter(this); // mouse back / forward anywhere over the panel
    setRootPath(QDir::homePath());
    updateButton();
}

void MediaBrowserPanel::applyViewColors()
{
    // Resolve 21 draws its lists and the clip browser on the panel colour itself and marks the
    // current row darker, not lighter; the Kinoklip theme does the same for these views.
    if (!style::resolveLook())
        return;
    QPalette pal = QApplication::palette();
    const QColor window = pal.color(QPalette::Window);
    pal.setColor(QPalette::Base, window);
    pal.setColor(QPalette::AlternateBase, window);
    pal.setColor(QPalette::Highlight, window.darker(165));
    pal.setColor(QPalette::HighlightedText, pal.color(QPalette::Text));
    for (QWidget* view : {static_cast<QWidget*>(m_tree), static_cast<QWidget*>(m_list),
             static_cast<QWidget*>(m_thumbs)})
        view->setPalette(pal);
}

void MediaBrowserPanel::changeEvent(QEvent* event)
{
    PanelFrame::changeEvent(event);
    if (event->type() == QEvent::StyleChange || event->type() == QEvent::ApplicationPaletteChange)
        applyViewColors();
}

void MediaBrowserPanel::applyPosterWidth(int width)
{
    auto* tiles = static_cast<ClipTileDelegate*>(m_tiles);
    tiles->setPosterWidth(width);
    m_thumbs->setGridSize(tiles->cellSize());
    m_thumbs->doItemsLayout();
}

void MediaBrowserPanel::setRootPath(const QString& path)
{
    m_tree->setRootIndex(m_dirs->setRootPath(path));
    showFolder(path);
}

void MediaBrowserPanel::showFolder(const QString& path)
{
    if (path == m_folder)
        return;
    m_folder = path;
    if (!m_navigating) {
        m_history.resize(m_historyPos + 1); // a new folder drops the forward entries
        m_history.append(path);
        m_historyPos = int(m_history.size()) - 1;
    }
    static_cast<FilesOnlyProxy*>(m_filesProxy)->m_folder = path;
    const QModelIndex root = m_files->setRootPath(path);
    m_filesProxy->invalidate();
    m_list->setRootIndex(m_filesProxy->mapFromSource(root));
    m_list->clearSelection();
    m_thumbs->setRootIndex(m_list->rootIndex());
    setTitle(QFileInfo(path).fileName().isEmpty() ? path : QFileInfo(path).fileName());
    updateButton();
}

void MediaBrowserPanel::navigateHistory(int direction)
{
    const int pos = m_historyPos + direction;
    if (pos < 0 || pos >= m_history.size())
        return;
    m_navigating = true;
    m_historyPos = pos;
    const QString path = m_history.at(pos);
    const QModelIndex index = m_dirs->index(path);
    if (index.isValid())
        m_tree->setCurrentIndex(index); // showFolder() runs from the selection change
    showFolder(path);
    m_navigating = false;
    updateButton();
}

void MediaBrowserPanel::resizeEvent(QResizeEvent* event)
{
    PanelFrame::resizeEvent(event);
    // In a narrow panel the size slider gives way, so the title row's buttons never overlap.
    m_zoom->setVisible(width() >= 400);
}

bool MediaBrowserPanel::eventFilter(QObject* watched, QEvent* event)
{
    // The mouse back / forward buttons over the browser step through the folders shown.
    if ((event->type() == QEvent::MouseButtonPress || event->type() == QEvent::MouseButtonDblClick
            || event->type() == QEvent::MouseButtonRelease)
        && watched->isWidgetType() && isVisible()) {
        const auto* mouse = static_cast<QMouseEvent*>(event);
        const auto* w = static_cast<const QWidget*>(watched);
        if ((mouse->button() == Qt::BackButton || mouse->button() == Qt::ForwardButton)
            && (w == this || isAncestorOf(w))) {
            if (event->type() != QEvent::MouseButtonRelease)
                navigateHistory(mouse->button() == Qt::BackButton ? -1 : 1);
            return true;
        }
    }
    return PanelFrame::eventFilter(watched, event);
}

QModelIndexList MediaBrowserPanel::selectedRows() const
{
    // Not QItemSelectionModel::selectedRows(): that needs every column of a row selected, which
    // only the list view does; the thumbnail view selects the first column only.
    QModelIndexList rows;
    for (const QModelIndex& index : m_list->selectionModel()->selectedIndexes()) {
        if (index.column() == 0)
            rows.append(index);
    }
    return rows;
}

QStringList MediaBrowserPanel::selectedFiles() const
{
    QStringList paths;
    for (const QModelIndex& proxyIndex : selectedRows()) {
        const QModelIndex index = m_filesProxy->mapToSource(proxyIndex);
        if (!m_files->isDir(index))
            paths.append(m_files->filePath(index));
    }
    return paths;
}

QStringList MediaBrowserPanel::addSelectedToMediaPool()
{
    return importMediaWithFeedback(m_ctx, selectedFiles(), this);
}

QStringList MediaBrowserPanel::addFolderToMediaPool(const QString& path, bool withSubfolders)
{
    FolderImportOptions options;
    options.includeSubfolders = withSubfolders;
    options.createBins = withSubfolders; // the folder's own files go straight into Master
    return importMediaFoldersWithFeedback(m_ctx, {path}, options, this);
}

void MediaBrowserPanel::updateButton()
{
    const int count = int(selectedRows().size());
    m_add->setEnabled(count > 0);
    m_add->setText(
        count > 1 ? tr("Add %1 Files to Media Pool").arg(count) : tr("Add to Media Pool"));
    m_back->setEnabled(m_historyPos > 0);
    m_forward->setEnabled(m_historyPos + 1 < m_history.size());
}

} // namespace kk

namespace kk {

void MediaBrowserPanel::openCloneTool(const QString& sourceFolder)
{
    if (!m_cloneDialog)
        m_cloneDialog = new CloneToolDialog(window());
    if (!sourceFolder.isEmpty() && QFileInfo(sourceFolder).isDir())
        m_cloneDialog->addSource(sourceFolder);
    m_cloneDialog->show();
    m_cloneDialog->raise();
    m_cloneDialog->activateWindow();
}

} // namespace kk
