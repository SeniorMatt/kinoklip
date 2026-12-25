// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/audio/SoundLibraryPanel.h"

#include "core/EditOps.h"
#include "core/MediaPool.h"
#include "core/Project.h"
#include "core/Timeline.h"
#include "media/MediaCache.h"
#include "media/SupportedFormats.h"
#include "media/WaveformData.h"
#include "ui/audio/VoiceOverController.h"
#include "ui/common/AppContext.h"

#include <QAudioOutput>
#include <QCheckBox>
#include <QDir>
#include <QDirIterator>
#include <QFileDialog>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QMediaPlayer>
#include <QMenu>
#include <QMimeData>
#include <QMouseEvent>
#include <QPainter>
#include <QPushButton>
#include <QSettings>
#include <QSignalBlocker>
#include <functional>
#include <QToolButton>
#include <QTreeWidget>
#include <QUrl>
#include <QVBoxLayout>
#include <QtConcurrent/QtConcurrentRun>

#include <algorithm>

namespace kk {

/// The selected sound: its waveform, the sync point (click) and the preview position.
class SoundWaveform : public QWidget
{
public:
    explicit SoundWaveform(QWidget* parent = nullptr)
        : QWidget(parent)
    {
        setMinimumHeight(72);
        setCursor(Qt::PointingHandCursor);
        QObject::connect(&media::MediaCache::instance(), &media::MediaCache::waveformReady, this,
            [this](const QString& path) {
                if (path == m_path)
                    load();
            });
    }

    void setPath(const QString& path, qint64 syncUs)
    {
        m_path = path;
        m_syncUs = syncUs;
        m_positionUs = -1;
        m_data.reset();
        if (!path.isEmpty())
            load();
        update();
    }
    void setPosition(qint64 us)
    {
        m_positionUs = us;
        update();
    }
    std::function<void(qint64)> syncPicked;

protected:
    void paintEvent(QPaintEvent*) override
    {
        QPainter p(this);
        p.fillRect(rect(), palette().base());
        if (!m_data || m_data->minL.isEmpty())
            return;
        const qsizetype blocks = m_data->minL.size();
        const int mid = height() / 2;
        p.setPen(palette().color(QPalette::Text));
        for (int x = 0; x < width(); ++x) {
            const qsizetype a = blocks * x / width();
            const qsizetype b = std::max(a + 1, blocks * (x + 1) / width());
            int lo = 0, hi = 0;
            for (qsizetype i = a; i < b && i < blocks; ++i) {
                lo = std::min<int>(lo, m_data->minL[i]);
                hi = std::max<int>(hi, m_data->maxL[i]);
            }
            p.drawLine(x, mid - hi * mid / 32768, x, mid - lo * mid / 32768);
        }
        const auto mark = [&](qint64 us, const QColor& color) {
            const int x = int(double(us) / durationUs() * width());
            p.fillRect(x, 0, 2, height(), color);
        };
        mark(m_syncUs, palette().color(QPalette::Highlight));
        if (m_positionUs >= 0)
            mark(m_positionUs, Qt::red);
    }
    void mousePressEvent(QMouseEvent* e) override
    {
        if (!m_data || e->button() != Qt::LeftButton)
            return;
        m_syncUs = std::clamp<qint64>(
            qint64(e->position().x() / std::max(1, width()) * durationUs()), 0, qint64(durationUs()));
        if (syncPicked)
            syncPicked(m_syncUs);
        update();
    }

private:
    [[nodiscard]] double durationUs() const
    {
        return m_data ? std::max(1.0, m_data->minL.size() * 1e6 / m_data->peaksPerSecond) : 1.0;
    }
    void load()
    {
        m_data = media::MediaCache::instance().waveform(m_path);
        update();
    }
    QString m_path;
    qint64 m_syncUs = 0;
    qint64 m_positionUs = -1;
    std::shared_ptr<const media::WaveformData> m_data;
};

namespace {

/// A list whose rows drag as files, so they drop on a timeline like files from outside.
class SoundList : public QTreeWidget
{
public:
    using QTreeWidget::QTreeWidget;

protected:
    QMimeData* mimeData(const QList<QTreeWidgetItem*>& items) const override
    {
        auto* data = new QMimeData;
        QList<QUrl> urls;
        for (const QTreeWidgetItem* item : items)
            urls << QUrl::fromLocalFile(item->data(0, Qt::UserRole).toString());
        data->setUrls(urls);
        return data;
    }
    QStringList mimeTypes() const override { return {QStringLiteral("text/uri-list")}; }
};

} // namespace

SoundLibraryPanel::SoundLibraryPanel(AppContext& ctx, QWidget* parent)
    : QWidget(parent)
    , m_ctx(ctx)
{
    setObjectName(QStringLiteral("SoundLibraryPanel"));
    const QSettings settings;
    m_folders = settings.value(QStringLiteral("soundLibrary/folders")).toStringList();
    for (const QString& f : settings.value(QStringLiteral("soundLibrary/favourites")).toStringList())
        m_favourites.insert(f);
    const QVariantMap sync = settings.value(QStringLiteral("soundLibrary/syncPoints")).toMap();
    for (auto it = sync.begin(); it != sync.end(); ++it)
        m_sync.insert(it.key(), it.value().toLongLong());

    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(6, 6, 6, 6);
    auto button = [](QHBoxLayout* row, const char* name, const QString& text, const QString& tip) {
        auto* b = new QPushButton(text);
        b->setObjectName(QLatin1String(name));
        b->setToolTip(tip);
        b->setAutoDefault(false);
        row->addWidget(b);
        return b;
    };
    auto* top = new QHBoxLayout;
    layout->addLayout(top);
    auto* title = new QLabel(tr("Sound Library"));
    top->addWidget(title, 1);
    auto* add = button(top, "SoundAddFolder", tr("Add Folder…"),
        tr("Lists the sounds of a folder and its subfolders. The files stay where they are."));
    connect(add, &QPushButton::clicked, this, [this] {
        const QString folder = QFileDialog::getExistingDirectory(this, tr("Folder of Sounds"));
        if (!folder.isEmpty())
            addFolder(folder);
    });
    auto* remove = button(top, "SoundRemoveFolder", tr("Remove…"),
        tr("Takes a folder out of the library. Nothing is deleted."));
    connect(remove, &QPushButton::clicked, this, [this, remove] {
        QMenu menu(this);
        for (const QString& folder : std::as_const(m_folders))
            menu.addAction(QDir::toNativeSeparators(folder), this,
                [this, folder] { removeFolder(folder); });
        if (!m_folders.isEmpty())
            menu.exec(remove->mapToGlobal(QPoint(0, remove->height())));
    });

    m_search = new QLineEdit;
    m_search->setObjectName(QStringLiteral("SoundSearch"));
    m_search->setPlaceholderText(tr("Search"));
    m_search->setClearButtonEnabled(true);
    m_search->setToolTip(tr("Shows the sounds whose name or folder holds every word typed."));
    layout->addWidget(m_search);
    m_onlyFavourites = new QCheckBox(tr("Favourites only"));
    m_onlyFavourites->setObjectName(QStringLiteral("SoundOnlyFavourites"));
    m_onlyFavourites->setToolTip(tr("Shows only the sounds marked with a star."));
    layout->addWidget(m_onlyFavourites);

    m_list = new SoundList;
    m_list->setObjectName(QStringLiteral("SoundList"));
    m_list->setHeaderHidden(true);
    m_list->setRootIsDecorated(false);
    m_list->setUniformRowHeights(true);
    m_list->setDragEnabled(true);
    m_list->setDragDropMode(QAbstractItemView::DragOnly);
    layout->addWidget(m_list, 1);

    m_wave = new SoundWaveform;
    m_wave->setObjectName(QStringLiteral("SoundWaveform"));
    m_wave->setToolTip(tr("Click to set the sync point: the moment that lands on the playhead."));
    m_wave->syncPicked = [this](qint64 us) { setSyncPointUs(selectedPath(), us); };
    layout->addWidget(m_wave);

    auto* bottom = new QHBoxLayout;
    layout->addLayout(bottom);
    m_play = button(bottom, "SoundPlay", tr("Play"), tr("Plays or stops the selected sound."));
    m_star = button(bottom, "SoundStar", tr("☆"), tr("Marks the sound as a favourite."));
    m_insert = button(bottom, "SoundInsert", tr("Insert"),
        tr("Puts the sound on the timeline with its sync point at the playhead."));
    m_status = new QLabel;
    m_status->setWordWrap(true);
    layout->addWidget(m_status);

    connect(m_search, &QLineEdit::textChanged, this, [this] { filter(); });
    connect(m_onlyFavourites, &QCheckBox::toggled, this, [this] { filter(); });
    connect(m_list, &QTreeWidget::currentItemChanged, this, [this] { selectionChanged(); });
    connect(m_list, &QTreeWidget::itemActivated, this, [this] { insert(selectedPath()); });
    connect(m_play, &QPushButton::clicked, this, [this] { togglePlay(); });
    connect(m_insert, &QPushButton::clicked, this, [this] { insert(selectedPath()); });
    connect(m_star, &QPushButton::clicked, this,
        [this] { setFavourite(selectedPath(), !isFavourite(selectedPath())); });
    selectionChanged();
    rescan();
}

QStringList SoundLibraryPanel::scan(const QStringList& folders)
{
    QStringList filters;
    for (const QString& ext : media::SupportedFormats::extensions(media::MediaCategory::Audio))
        filters << QStringLiteral("*.") + ext;
    QStringList files;
    for (const QString& folder : folders) {
        QDirIterator it(folder, filters, QDir::Files, QDirIterator::Subdirectories);
        while (it.hasNext() && files.size() < kMaxFiles)
            files << it.next();
    }
    files.removeDuplicates();
    std::sort(files.begin(), files.end(), [](const QString& a, const QString& b) {
        return QFileInfo(a).fileName().localeAwareCompare(QFileInfo(b).fileName()) < 0;
    });
    return files;
}

void SoundLibraryPanel::rescan()
{
    const int generation = ++m_scan;
    if (!m_folders.isEmpty())
        m_status->setText(tr("Reading the folders…"));
    auto* watcher = new QFutureWatcher<QStringList>(this);
    connect(watcher, &QFutureWatcher<QStringList>::finished, this, [this, watcher, generation] {
        if (generation == m_scan) {
            m_files = watcher->result();
            m_status->setText(m_folders.isEmpty() ? tr("Add a folder of sounds to start.")
                                                  : QString());
            filter();
        }
        watcher->deleteLater();
    });
    watcher->setFuture(QtConcurrent::run(&SoundLibraryPanel::scan, m_folders));
}

void SoundLibraryPanel::addFolder(const QString& folder)
{
    if (folder.isEmpty() || m_folders.contains(folder))
        return;
    m_folders << folder;
    save();
    rescan();
}

void SoundLibraryPanel::removeFolder(const QString& folder)
{
    if (!m_folders.removeAll(folder))
        return;
    save();
    rescan();
}

QStringList SoundLibraryPanel::folders() const
{
    return m_folders;
}

void SoundLibraryPanel::setFavourite(const QString& path, bool on)
{
    if (path.isEmpty())
        return;
    if (on)
        m_favourites.insert(path);
    else
        m_favourites.remove(path);
    save();
    filter();
}

void SoundLibraryPanel::setSyncPointUs(const QString& path, qint64 us)
{
    if (path.isEmpty())
        return;
    if (us > 0)
        m_sync.insert(path, us);
    else
        m_sync.remove(path);
    save();
}

void SoundLibraryPanel::save() const
{
    QSettings settings;
    settings.setValue(QStringLiteral("soundLibrary/folders"), m_folders);
    QStringList favourites(m_favourites.begin(), m_favourites.end());
    favourites.sort();
    settings.setValue(QStringLiteral("soundLibrary/favourites"), favourites);
    QVariantMap sync;
    for (auto it = m_sync.begin(); it != m_sync.end(); ++it)
        sync.insert(it.key(), it.value());
    settings.setValue(QStringLiteral("soundLibrary/syncPoints"), sync);
}

void SoundLibraryPanel::filter()
{
    const QString selected = selectedPath();
    const QStringList words = m_search->text().split(QLatin1Char(' '), Qt::SkipEmptyParts);
    const bool only = m_onlyFavourites->isChecked();
    QStringList files = m_files;
    if (only) { // favourites stay listed when their folder is taken out
        files = QStringList(m_favourites.begin(), m_favourites.end());
        files.sort();
    }
    const QSignalBlocker block(m_list);
    m_list->clear();
    QList<QTreeWidgetItem*> items;
    QTreeWidgetItem* current = nullptr;
    for (const QString& path : std::as_const(files)) {
        const QFileInfo info(path);
        const QString where = info.dir().dirName() + QLatin1Char('/') + info.fileName();
        if (!std::all_of(words.begin(), words.end(),
                [&](const QString& w) { return where.contains(w, Qt::CaseInsensitive); }))
            continue;
        auto* item = new QTreeWidgetItem(
            {(isFavourite(path) ? QStringLiteral("★ ") : QString()) + info.fileName()});
        item->setData(0, Qt::UserRole, path);
        item->setToolTip(0, QDir::toNativeSeparators(path));
        items << item;
        if (path == selected)
            current = item;
    }
    m_list->addTopLevelItems(items);
    if (current)
        m_list->setCurrentItem(current);
    selectionChanged();
}

QStringList SoundLibraryPanel::listed() const
{
    QStringList out;
    for (int i = 0; i < m_list->topLevelItemCount(); ++i)
        out << m_list->topLevelItem(i)->data(0, Qt::UserRole).toString();
    return out;
}

QString SoundLibraryPanel::selectedPath() const
{
    const QTreeWidgetItem* item = m_list->currentItem();
    return item ? item->data(0, Qt::UserRole).toString() : QString();
}

void SoundLibraryPanel::select(const QString& path)
{
    for (int i = 0; i < m_list->topLevelItemCount(); ++i) {
        if (m_list->topLevelItem(i)->data(0, Qt::UserRole).toString() == path)
            m_list->setCurrentItem(m_list->topLevelItem(i));
    }
}

void SoundLibraryPanel::selectionChanged()
{
    const QString path = selectedPath();
    if (m_player)
        m_player->stop();
    m_wave->setPath(path, syncPointUs(path));
    m_play->setEnabled(!path.isEmpty());
    m_insert->setEnabled(!path.isEmpty());
    m_star->setEnabled(!path.isEmpty());
    m_star->setText(isFavourite(path) ? tr("★") : tr("☆"));
}

void SoundLibraryPanel::togglePlay()
{
    const QString path = selectedPath();
    if (path.isEmpty() || qEnvironmentVariableIntValue("KK_NO_AUDIO") != 0)
        return;
    if (!m_player) {
        m_player = new QMediaPlayer(this);
        m_output = new QAudioOutput(this);
        m_player->setAudioOutput(m_output);
        connect(m_player, &QMediaPlayer::positionChanged, this,
            [this](qint64 ms) { m_wave->setPosition(ms * 1000); });
        connect(m_player, &QMediaPlayer::playbackStateChanged, this,
            [this](QMediaPlayer::PlaybackState state) {
                m_play->setText(state == QMediaPlayer::PlayingState ? tr("Stop") : tr("Play"));
            });
    }
    if (m_player->playbackState() == QMediaPlayer::PlayingState) {
        m_player->stop();
        return;
    }
    m_player->setSource(QUrl::fromLocalFile(path));
    m_player->play();
}

bool SoundLibraryPanel::insert(const QString& path)
{
    if (path.isEmpty() || !QFileInfo::exists(path))
        return false;
    Project* project = m_ctx.project;
    MediaPool* pool = project->mediaPool();
    project->beginEdit(tr("Insert Sound"));
    QString id;
    for (const MediaItem& item : pool->items()) {
        if (item.path == path)
            id = item.id;
    }
    if (id.isEmpty()) {
        QString binId;
        for (const Bin& b : pool->bins()) {
            if (b.name == QLatin1String("Sound Library") && b.parentId.isEmpty())
                binId = b.id;
        }
        if (binId.isEmpty())
            binId = pool->addBin(QStringLiteral("Sound Library"));
        id = project->importMedia({path}, binId).importedIds.value(0);
    }
    const MediaItem* item = pool->item(id);
    if (!item || item->info.durationUs <= 0) {
        project->cancelEdit();
        m_status->setText(tr("This file cannot be read as a sound."));
        return false;
    }
    const Rational fps = project->timeline()->data().fps;
    int64_t skipUs = std::clamp<int64_t>(syncPointUs(path), 0, item->info.durationUs - 1);
    int64_t start = project->timeline()->playhead() - usToFrames(skipUs, fps);
    skipUs = 0;
    if (start < 0) { // the head before the timeline's start is left off
        skipUs = framesToUs(-start, fps);
        start = 0;
    }
    ClipData clip;
    clip.kind = ClipKind::Media;
    clip.mediaId = id;
    clip.name = item->name;
    clip.start = start;
    clip.sourceInUs = skipUs;
    clip.sourceDurationUs = item->info.durationUs;
    clip.duration = std::max<int64_t>(1, usToFrames(item->info.durationUs - skipUs, fps));
    TimelineData& data = project->timeline()->mutableData();
    const auto hasRoom = [&](const TrackData& t) {
        return !t.locked && std::none_of(t.clips.begin(), t.clips.end(), [&](const ClipData& c) {
            return c.start < clip.start + clip.duration && clip.start < c.start + c.duration;
        });
    };
    int index = -1;
    const quint64 armed = m_ctx.voiceOver ? m_ctx.voiceOver->armedTrackId() : 0;
    for (size_t i = 0; i < data.audioTracks.size(); ++i) {
        const TrackData& t = data.audioTracks[i];
        if (armed && t.id == armed && !t.locked) {
            index = int(i);
            break;
        }
        if (index < 0 && hasRoom(t))
            index = int(i);
    }
    if (index < 0)
        index = editops::addTrack(data, TrackType::Audio);
    editops::overwriteClip(data, TrackRef {TrackType::Audio, index}, clip);
    project->endEdit();
    m_status->clear();
    return true;
}

} // namespace kk
