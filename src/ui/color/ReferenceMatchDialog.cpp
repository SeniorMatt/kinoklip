// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/color/ReferenceMatchDialog.h"

#include "core/GradeGallery.h"
#include "core/MediaPool.h"
#include "core/Project.h"
#include "media/VideoDecoder.h"
#include "render/ReferenceMatch.h"
#include "ui/color/ColorBrowsers.h"
#include "ui/color/ColorFrameSource.h"
#include "ui/color/ColorPalettes.h"
#include "ui/color/ColorSession.h"
#include "ui/color/ShotMatch.h"

#include <QApplication>
#include <QComboBox>
#include <QCryptographicHash>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QImageReader>
#include <QLabel>
#include <QMessageBox>
#include <QPushButton>
#include <QSaveFile>
#include <QSlider>
#include <QVBoxLayout>

#include <algorithm>

namespace kk {

namespace {

constexpr int kStillRole = Qt::UserRole; // gallery widget id
constexpr int kPathRole = Qt::UserRole + 1; // media file
/// The frames of a video the colours are taken from.
constexpr int kVideoFrames = 5;

QString nodeLabel()
{
    return ReferenceMatchDialog::tr("Reference Match");
}

/// Some frames of @p path: a picture as it is, a video spread over its length.
QVector<QImage> picturesOf(const QString& path, int count)
{
    const QSize limit(shotmatch::kFrameWidth, shotmatch::kFrameWidth);
    QImageReader reader(path);
    reader.setAutoTransform(true);
    if (reader.canRead() && !reader.supportsAnimation()) {
        const QSize size = reader.size();
        if (size.width() > limit.width() || size.height() > limit.height())
            reader.setScaledSize(size.scaled(limit, Qt::KeepAspectRatio));
        const QImage image = reader.read();
        if (!image.isNull())
            return {image};
    }
    media::VideoDecoder decoder;
    if (!decoder.open(path))
        return {};
    const int64_t length = decoder.info().durationUs;
    if (length <= 0)
        count = 1;
    QVector<QImage> out;
    for (int i = 0; i < count; ++i) {
        const QImage image = decoder.frameAt(length * (2 * i + 1) / (2 * count), limit);
        if (!image.isNull())
            out.append(image);
    }
    return out;
}

bool writeFile(const QString& path, const QByteArray& data, QString* error)
{
    QSaveFile file(path);
    if (file.open(QIODevice::WriteOnly) && file.write(data) == data.size() && file.commit())
        return true;
    if (error)
        *error = file.errorString();
    return false;
}

void fail(QString* error, const QString& why)
{
    if (error)
        *error = why;
}

} // namespace

ReferenceMatchDialog::ReferenceMatchDialog(ColorSession* session, Project* project,
    ColorFrameSource* frames, quint64 stillId, QWidget* parent)
    : QDialog(parent)
    , m_session(session)
    , m_project(project)
    , m_frames(frames)
{
    setObjectName(QStringLiteral("ReferenceMatchDialog"));
    setWindowTitle(tr("Match Reference"));
    auto* layout = new QVBoxLayout(this);
    auto* info = new QLabel(tr("Gives the current clip the colors of a reference picture."), this);
    info->setWordWrap(true);
    layout->addWidget(info);

    auto* row = new QHBoxLayout;
    row->addWidget(new QLabel(tr("Reference"), this));
    m_reference = new QComboBox(this);
    m_reference->setObjectName(QStringLiteral("ReferenceMatchSource"));
    m_reference->setMinimumContentsLength(28);
    m_reference->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    row->addWidget(m_reference, 1);
    auto* browse = new QPushButton(tr("Browse…"), this);
    browse->setAutoDefault(false);
    row->addWidget(browse);
    layout->addLayout(row);

    m_preview = new QLabel(this);
    m_preview->setAlignment(Qt::AlignCenter);
    m_preview->setFixedSize(420, 236);
    layout->addWidget(m_preview, 0, Qt::AlignHCenter);

    auto* strength = new QHBoxLayout;
    strength->addWidget(new QLabel(tr("Strength"), this));
    m_strength = new QSlider(Qt::Horizontal, this);
    m_strength->setObjectName(QStringLiteral("ReferenceMatchStrength"));
    m_strength->setRange(0, 100);
    m_strength->setValue(100);
    strength->addWidget(m_strength, 1);
    auto* percent = new QLabel(tr("%1 %").arg(100), this);
    strength->addWidget(percent);
    layout->addLayout(strength);
    connect(m_strength, &QSlider::valueChanged, this,
        [percent](int v) { percent->setText(tr("%1 %").arg(v)); });

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close, this);
    auto* applyButton = buttons->addButton(tr("Apply to Clip"), QDialogButtonBox::AcceptRole);
    applyButton->setObjectName(QStringLiteral("ReferenceMatchApply"));
    auto* exportButton = buttons->addButton(tr("Export LUT…"), QDialogButtonBox::ActionRole);
    exportButton->setObjectName(QStringLiteral("ReferenceMatchExport"));
    layout->addWidget(buttons);

    // Gallery stills (both galleries), then the pictures and videos of the media pool.
    const auto addStills = [this](const GradeGallery* gallery, quint64 bit) {
        for (const GalleryStill& s : gallery->stills()) {
            if (s.image.isNull())
                continue;
            m_reference->addItem(tr("Still %1").arg(s.name));
            m_reference->setItemData(m_reference->count() - 1, s.id | bit, kStillRole);
        }
    };
    addStills(m_project->gallery(), 0);
    addStills(m_project->powerGrades()->gallery(), ColorGallery::kPowerGradeBit);
    for (const MediaItem& item : m_project->mediaPool()->items()) {
        if (item.isTimeline() || !item.info.hasVideo || item.path.isEmpty())
            continue;
        m_reference->addItem(item.name);
        m_reference->setItemData(m_reference->count() - 1, item.path, kPathRole);
    }
    if (stillId) {
        const int index = m_reference->findData(stillId, kStillRole);
        if (index >= 0)
            m_reference->setCurrentIndex(index);
    }

    const auto update = [this, applyButton, exportButton] {
        const bool ready = m_reference->currentIndex() >= 0 && m_session && m_session->hasGrade();
        applyButton->setEnabled(ready);
        exportButton->setEnabled(ready);
        showPreview();
    };
    connect(m_reference, &QComboBox::currentIndexChanged, this, update);
    update();
    connect(browse, &QPushButton::clicked, this, [this] {
        const QString path = QFileDialog::getOpenFileName(this, tr("Reference Picture"), {},
            tr("Pictures and videos (*.png *.jpg *.jpeg *.tif *.tiff *.bmp *.webp *.mp4 *.mov "
               "*.mkv *.webm);;All files (*)"));
        if (!path.isEmpty())
            addFile(path);
    });
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    connect(applyButton, &QPushButton::clicked, this, [this] {
        QString error;
        if (apply(&error))
            accept();
        else
            QMessageBox::warning(this, windowTitle(), error);
    });
    connect(exportButton, &QPushButton::clicked, this, [this] {
        const QString path = QFileDialog::getSaveFileName(this, tr("Export LUT"),
            LutBrowser::defaultFolder() + QStringLiteral("/reference.cube"), tr("Cube LUT (*.cube)"));
        QString error;
        if (!path.isEmpty() && !exportLut(path, &error))
            QMessageBox::warning(this, windowTitle(), error);
    });
}

void ReferenceMatchDialog::addFile(const QString& path)
{
    int index = m_reference->findData(path, kPathRole);
    if (index < 0) {
        m_reference->addItem(QFileInfo(path).fileName());
        index = m_reference->count() - 1;
        m_reference->setItemData(index, path, kPathRole);
    }
    m_reference->setCurrentIndex(index);
}

void ReferenceMatchDialog::showPreview()
{
    QImage image;
    const quint64 id = m_reference->currentData(kStillRole).toULongLong();
    const QString path = m_reference->currentData(kPathRole).toString();
    if (id) {
        const GradeGallery* gallery = (id & ColorGallery::kPowerGradeBit)
            ? m_project->powerGrades()->gallery()
            : m_project->gallery();
        if (const GalleryStill* s = gallery->still(id & ~ColorGallery::kPowerGradeBit))
            image = s->image;
    } else if (!path.isEmpty()) {
        const QVector<QImage> pictures = picturesOf(path, 1);
        if (!pictures.isEmpty())
            image = pictures.first();
    }
    if (image.isNull())
        m_preview->setText(tr("No picture"));
    else
        m_preview->setPixmap(QPixmap::fromImage(
            image.scaled(m_preview->size(), Qt::KeepAspectRatio, Qt::SmoothTransformation)));
}

std::vector<colormatch::Rgb> ReferenceMatchDialog::referenceSamples() const
{
    std::vector<colormatch::Rgb> samples;
    const quint64 id = m_reference->currentData(kStillRole).toULongLong();
    const QString path = m_reference->currentData(kPathRole).toString();
    if (id) {
        const GradeGallery* gallery = (id & ColorGallery::kPowerGradeBit)
            ? m_project->powerGrades()->gallery()
            : m_project->gallery();
        if (const GalleryStill* s = gallery->still(id & ~ColorGallery::kPowerGradeBit))
            colormatch::addFrame(s->image, samples);
    } else if (!path.isEmpty()) {
        for (const QImage& picture : picturesOf(path, kVideoFrames))
            colormatch::addFrame(picture, samples);
    }
    return samples;
}

QVector<float> ReferenceMatchDialog::table(QString* error)
{
    const auto data = m_project->timelineData(m_project->activeTimelineUid());
    if (!m_session || !m_session->hasGrade() || !m_frames || !data || data->width <= 0
        || data->height <= 0) {
        fail(error, tr("Put the playhead on a clip first."));
        return {};
    }
    const std::vector<colormatch::Rgb> reference = referenceSamples();
    if (reference.size() < refmatch::kMinSamples) {
        fail(error, tr("The reference picture cannot be read or has too little to judge."));
        return {};
    }
    const QSize size(shotmatch::kFrameWidth,
        std::max(1, shotmatch::kFrameWidth * data->height / data->width));
    std::vector<colormatch::Rgb> clip;
    QApplication::setOverrideCursor(Qt::WaitCursor);
    shotmatch::sampleClip(*data, m_session->clipId(), nodeLabel(),
        [this, size](std::shared_ptr<const TimelineData> timeline, int64_t frame) {
            return m_frames->renderNow(std::move(timeline), frame, size);
        },
        clip);
    const QVector<float> result = refmatch::build(clip, reference);
    QApplication::restoreOverrideCursor();
    if (result.isEmpty())
        fail(error, tr("The clip's picture has too little to judge."));
    return result;
}

bool ReferenceMatchDialog::exportLut(const QString& path, QString* error)
{
    const QVector<float> lut = table(error);
    return !lut.isEmpty()
        && writeFile(path,
            refmatch::toCube(lut, m_strength->value() / 100.0, m_reference->currentText()), error);
}

bool ReferenceMatchDialog::apply(QString* error)
{
    const QVector<float> lut = table(error);
    if (lut.isEmpty())
        return false;
    // The node's LUT is the whole match; its Key Output Gain is the strength. The name carries
    // a hash of the table, so an earlier match (undo, another clip) keeps its own file.
    const QByteArray cube = refmatch::toCube(lut, 1.0, m_reference->currentText());
    const QString folder = LutBrowser::defaultFolder() + QStringLiteral("/Reference Match");
    QDir().mkpath(folder);
    const QString path = folder + QStringLiteral("/match-")
        + QString::fromLatin1(
            QCryptographicHash::hash(cube, QCryptographicHash::Sha1).toHex().left(10))
        + QStringLiteral(".cube");
    if (!writeFile(path, cube, error))
        return false;
    const quint64 uid = m_project->activeTimelineUid();
    const quint64 clip = m_session->clipId();
    const ClipGrade before = m_project->clipGrade(uid, clip);
    ClipGrade grade = before;
    shotmatch::removeLastNode(grade, nodeLabel());
    if (grade.isEmpty())
        gradeops::initialize(grade);
    GradeNode* n = grade.node(gradeops::addSerialNode(grade, grade.output));
    if (!n) {
        fail(error, tr("The node could not be added."));
        return false;
    }
    n->label = nodeLabel();
    n->lutPath = path;
    n->params.setBase(gradekeys::Mix, m_strength->value() / 100.0);
    // The same match again changes nothing, which is fine.
    if (grade != before && m_project->setClipGrades(uid, {clip}, grade, nodeLabel()) != 1) {
        fail(error, tr("The clip cannot be changed (is its track locked?)."));
        return false;
    }
    return true;
}

} // namespace kk
