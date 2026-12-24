// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/dialogs/SceneCutDialog.h"

#include "core/MediaPool.h"
#include "core/Project.h"
#include "media/MediaCache.h"
#include "media/SceneDetect.h"
#include "ui/common/TimecodeFormat.h"

#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QProgressBar>
#include <QPushButton>
#include <QThread>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>

namespace kk {

namespace {
constexpr int kPictureHeight = 54;
constexpr int kStartRole = Qt::UserRole; ///< media µs of the shot's first frame
} // namespace

SceneCutDialog::SceneCutDialog(Project& project, const QString& mediaId, QWidget* parent)
    : QDialog(parent)
    , m_project(project)
{
    if (const MediaItem* item = project.mediaPool()->item(mediaId))
        m_item = *item;
    m_fps = m_item.info.frameRate.isValid() ? m_item.info.frameRate : Rational {25, 1};
    setObjectName(QStringLiteral("SceneCutDialog"));
    setWindowTitle(tr("Detect Scene Cuts: %1").arg(m_item.name));

    auto* layout = new QVBoxLayout(this);
    auto* top = new QHBoxLayout;
    auto* label = new QLabel(tr("Sensitivity (a lower number finds more cuts):"), this);
    label->setWordWrap(true);
    top->addWidget(label, 1);
    m_threshold = new QDoubleSpinBox(this);
    m_threshold->setRange(0.05, 0.95);
    m_threshold->setSingleStep(0.05);
    m_threshold->setValue(media::scenedetect::kDefaultThreshold);
    label->setBuddy(m_threshold);
    top->addWidget(m_threshold);
    m_detect = new QPushButton(tr("Detect"), this);
    m_detect->setObjectName(QStringLiteral("sceneDetect"));
    top->addWidget(m_detect);
    layout->addLayout(top);

    auto* busy = new QHBoxLayout;
    m_progress = new QProgressBar(this);
    m_progress->setRange(0, 100);
    busy->addWidget(m_progress, 1);
    m_cancel = new QPushButton(tr("Stop"), this);
    m_cancel->setObjectName(QStringLiteral("sceneStop"));
    busy->addWidget(m_cancel);
    layout->addLayout(busy);
    m_progress->hide();
    m_cancel->hide();

    m_count = new QLabel(this);
    layout->addWidget(m_count);
    m_list = new QListWidget(this);
    m_list->setObjectName(QStringLiteral("sceneList"));
    m_list->setIconSize(QSize(kPictureHeight * 16 / 9, kPictureHeight));
    m_list->setUniformItemSizes(true);
    layout->addWidget(m_list, 1);

    auto* edit = new QHBoxLayout;
    m_entry = new QLineEdit(this);
    m_entry->setObjectName(QStringLiteral("sceneTimecode"));
    m_entry->setPlaceholderText(tr("Timecode of a new cut"));
    edit->addWidget(m_entry, 1);
    auto* add = new QPushButton(tr("Add Cut"), this);
    add->setObjectName(QStringLiteral("sceneAdd"));
    edit->addWidget(add);
    auto* remove = new QPushButton(tr("Remove Cut"), this);
    remove->setObjectName(QStringLiteral("sceneRemove"));
    edit->addWidget(remove);
    layout->addLayout(edit);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Cancel, this);
    auto* here = buttons->addButton(tr("Add Subclips"), QDialogButtonBox::AcceptRole);
    auto* bin = buttons->addButton(tr("Add to a New Bin"), QDialogButtonBox::AcceptRole);
    here->setObjectName(QStringLiteral("sceneSubclips"));
    bin->setObjectName(QStringLiteral("sceneBin"));
    layout->addWidget(buttons);
    // Return in the timecode field adds a cut, it does not press a button.
    for (QPushButton* b : findChildren<QPushButton*>()) {
        b->setAutoDefault(false);
        b->setDefault(false);
    }

    const auto addTyped = [this] {
        // Counted from the start of the clip shown, like the list.
        const auto frames = timecode::parse(m_entry->text(), m_fps);
        if (frames && addCutUs(m_item.startUs() + framesToUs(*frames, m_fps)))
            m_entry->clear();
    };
    connect(add, &QPushButton::clicked, this, addTyped);
    connect(m_entry, &QLineEdit::returnPressed, this, addTyped);
    connect(remove, &QPushButton::clicked, this, [this] {
        if (const QListWidgetItem* row = m_list->currentItem())
            removeCutUs(row->data(kStartRole).toLongLong());
    });
    connect(m_detect, &QPushButton::clicked, this, &SceneCutDialog::detect);
    connect(m_cancel, &QPushButton::clicked, this, &SceneCutDialog::cancelDetection);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    connect(here, &QPushButton::clicked, this, [this] {
        createSubclips(false);
        accept();
    });
    connect(bin, &QPushButton::clicked, this, [this] {
        createSubclips(true);
        accept();
    });
    connect(&media::MediaCache::instance(), &media::MediaCache::thumbnailReady, this,
        &SceneCutDialog::refreshPictures);
    rebuildList();
    resize(520, 560);
}

SceneCutDialog::~SceneCutDialog()
{
    stopWorker();
}

void SceneCutDialog::setCutsUs(QVector<int64_t> cuts)
{
    std::sort(cuts.begin(), cuts.end());
    cuts.erase(std::unique(cuts.begin(), cuts.end()), cuts.end());
    cuts.removeIf(
        [this](int64_t us) { return us <= m_item.startUs() || us >= m_item.endUs(); });
    m_cuts = std::move(cuts);
    rebuildList();
}

bool SceneCutDialog::addCutUs(int64_t us)
{
    if (us <= m_item.startUs() || us >= m_item.endUs() || m_cuts.contains(us))
        return false;
    QVector<int64_t> cuts = m_cuts;
    cuts.append(us);
    setCutsUs(std::move(cuts));
    return true;
}

void SceneCutDialog::removeCutUs(int64_t us)
{
    if (m_cuts.removeOne(us))
        rebuildList();
}

void SceneCutDialog::rebuildList()
{
    const int current = m_list->currentRow();
    m_list->clear();
    QVector<int64_t> starts {m_item.startUs()};
    starts += m_cuts;
    for (qsizetype i = 0; i < starts.size(); ++i) {
        const int64_t end = i + 1 < starts.size() ? starts[i + 1] : m_item.endUs();
        auto* row = new QListWidgetItem(
            tr("Scene %1: %2, %3 long")
                .arg(i + 1)
                .arg(timecode::format(usToFrames(starts[i] - m_item.startUs(), m_fps), m_fps),
                    timecode::format(usToFrames(end - starts[i], m_fps), m_fps)),
            m_list);
        row->setData(kStartRole, qint64(starts[i]));
    }
    m_list->setCurrentRow(std::min(current, int(m_list->count()) - 1));
    m_count->setText(tr("Scenes: %1").arg(starts.size()));
    refreshPictures();
}

void SceneCutDialog::refreshPictures()
{
    for (int i = 0; i < m_list->count(); ++i) {
        QListWidgetItem* row = m_list->item(i);
        if (!row->icon().isNull())
            continue;
        const QImage picture = media::MediaCache::instance().thumbnail(
            m_item.path,
            row->data(kStartRole).toLongLong() + 250'000, // past the thumbnail time snapping
            kPictureHeight);
        if (!picture.isNull())
            row->setIcon(QIcon(QPixmap::fromImage(picture)));
    }
}

void SceneCutDialog::detect()
{
    stopWorker();
    m_stop = std::make_shared<std::atomic_bool>(false);
    m_percent = std::make_shared<std::atomic_int>(0);
    auto found = std::make_shared<QVector<int64_t>>();
    const auto stop = m_stop;
    const auto percent = m_percent;
    const QString path = m_item.path;
    const int64_t from = m_item.startUs();
    const int64_t to = m_item.endUs();
    const double threshold = m_threshold->value();
    m_worker = QThread::create([=] {
        *found = media::scenedetect::detectCuts(
            path, from, to, threshold, [stop] { return stop->load(); },
            [percent](double p) { percent->store(int(p * 100)); });
    });
    auto* poll = new QTimer(this);
    connect(poll, &QTimer::timeout, this, [this, percent] { m_progress->setValue(*percent); });
    poll->start(100);
    connect(m_worker, &QThread::finished, this, [this, found, stop, poll] {
        poll->deleteLater();
        m_worker->deleteLater();
        m_worker = nullptr;
        m_progress->hide();
        m_cancel->hide();
        m_detect->setEnabled(true);
        if (!stop->load()) // stopped: the list stays as it was
            setCutsUs(*found);
    });
    m_progress->setValue(0);
    m_progress->show();
    m_cancel->show();
    m_detect->setEnabled(false);
    m_worker->start();
}

void SceneCutDialog::cancelDetection()
{
    if (m_stop)
        m_stop->store(true);
}

void SceneCutDialog::stopWorker()
{
    if (!m_worker)
        return;
    cancelDetection();
    m_worker->disconnect(this);
    m_worker->wait();
    delete m_worker;
    m_worker = nullptr;
}

QStringList SceneCutDialog::createSubclips(bool ownBin)
{
    QStringList ids;
    const MediaItem* item = m_project.mediaPool()->item(m_item.id);
    if (!item)
        return ids;
    const QString name = item->name;
    const QString parentBin = item->binId;
    m_project.beginEdit(tr("Detect Scene Cuts"));
    std::optional<QString> binId;
    if (ownBin)
        binId = m_project.mediaPool()->addBin(tr("%1 Scenes").arg(name), parentBin);
    QVector<int64_t> starts {m_item.startUs()};
    starts += m_cuts;
    for (qsizetype i = 0; i < starts.size(); ++i) {
        const int64_t end = i + 1 < starts.size() ? starts[i + 1] : m_item.endUs();
        const QString id = m_project.makeSubclip(
            m_item.id, starts[i], end, tr("%1 Scene %2").arg(name).arg(i + 1), binId);
        if (!id.isEmpty())
            ids.append(id);
    }
    m_project.endEdit();
    return ids;
}

} // namespace kk
