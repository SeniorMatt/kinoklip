// SPDX-License-Identifier: GPL-3.0-or-later
// ClipAttributesDialog implementation and the apply / edit helpers.
#include "ui/dialogs/ClipAttributesDialog.h"

#include "media/ImageSequence.h"
#include "media/RawDevelop.h"
#include "ui/common/CameraRawForm.h"
#include "ui/inspector/AiFrameStatus.h"
#include "ui/dialogs/ProjectSettingsDialog.h"

#include "core/EditOps.h"
#include "core/ColorManagement.h"
#include "core/MediaPool.h"
#include "core/Plural.h"
#include "core/Project.h"
#include "core/SelectionModel.h"
#include "core/Timeline.h"
#include "ui/common/AppContext.h"
#include "ui/common/DialogSizing.h"
#include "ui/common/MediaImport.h"
#include "ui/common/TimecodeFormat.h"

#include <algorithm>

#include <QButtonGroup>
#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QPoint>
#include <QRadioButton>
#include <QTabWidget>
#include <QVBoxLayout>

namespace kk {

namespace {

/// Pixel aspect ratios offered besides "Auto" (the file's own): common NLE presets.
struct ParPreset
{
    const char* label;
    Rational value;
};
const ParPreset kParPresets[] = {
    {QT_TRANSLATE_NOOP("kk::ClipAttributesDialog", "Square"), {1, 1}},
    {QT_TRANSLATE_NOOP("kk::ClipAttributesDialog", "4:3 Standard Definition (NTSC)"), {10, 11}},
    {QT_TRANSLATE_NOOP("kk::ClipAttributesDialog", "16:9 Standard Definition (NTSC)"), {40, 33}},
    {QT_TRANSLATE_NOOP("kk::ClipAttributesDialog", "4:3 Standard Definition (PAL)"), {12, 11}},
    {QT_TRANSLATE_NOOP("kk::ClipAttributesDialog", "16:9 Standard Definition (PAL)"), {16, 11}},
    {QT_TRANSLATE_NOOP("kk::ClipAttributesDialog", "Anamorphic 1.33x"), {4, 3}},
    {QT_TRANSLATE_NOOP("kk::ClipAttributesDialog", "Anamorphic 1.5x"), {3, 2}},
    {QT_TRANSLATE_NOOP("kk::ClipAttributesDialog", "Anamorphic 1.8x"), {9, 5}},
    {QT_TRANSLATE_NOOP("kk::ClipAttributesDialog", "Anamorphic 2x"), {2, 1}},
};

/// Item data of a pixel aspect combo entry: num * kParScale + den (0 = Auto).
constexpr int kParScale = 100000;

int parKey(Rational r)
{
    return r.isValid() ? r.num * kParScale + r.den : 0;
}

Rational parFromKey(int key)
{
    return key > 0 ? Rational {key / kParScale, key % kParScale} : Rational {0, 1};
}

QString ratioText(Rational r)
{
    return QStringLiteral("%1").arg(r.toDouble(), 0, 'f', 4);
}

} // namespace

ClipAttributesDialog::ClipAttributesDialog(const MediaItem& item, int count, QWidget* parent)
    : QDialog(parent)
    , m_initial(item.attributes)
{
    setObjectName(QStringLiteral("ClipAttributesDialog"));
    setWindowTitle(count > 1 ? tr("Clip Attributes (%1 clips)").arg(count) : tr("Clip Attributes"));
    const media::MediaInfo& info = item.info;
    m_channels = info.audioChannels;
    m_tcRate = info.frameRate.isValid() ? info.frameRate : Rational {25, 1};

    m_tabs = new QTabWidget;
    m_tabs->addTab(buildVideoTab(item), tr("Video"));
    m_tabs->addTab(buildAudioTab(item), tr("Audio"));
    m_tabs->addTab(buildTimecodeTab(item), tr("Timecode"));
    if ((media::isRawPath(item.path)
                              && (media::ImageSequence::isSequencePath(item.path)
                                  || item.attributes.cameraRaw.decode == RawDecode::Clip))) {
        m_cameraRaw = new CameraRawForm;
        m_cameraRaw->setSettings(item.attributes.cameraRaw);
        m_tabs->addTab(m_cameraRaw, tr("Camera Raw"));
    }
    if (!info.hasVideo) {
        m_tabs->setTabEnabled(0, false);
        m_tabs->setTabToolTip(0, tr("The media has no video"));
        m_tabs->setCurrentIndex(1);
    }
    if (!info.hasAudio) {
        m_tabs->setTabEnabled(1, false);
        m_tabs->setTabToolTip(1, tr("The media has no audio"));
    }

    auto* name = new QLabel(item.name);
    name->setObjectName(QStringLiteral("ClipAttributesName"));
    // Where the media is: stored in a single-file project or a linked file.
    auto* location = new QLabel(tr("Location: %1").arg(mediaLocationText(item.path)));
    location->setObjectName(QStringLiteral("ClipAttributesLocation"));
    location->setEnabled(false); // dim, like a form note
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    auto* layout = new QVBoxLayout(this);
    layout->addWidget(name);
    layout->addWidget(location);
    layout->addWidget(m_tabs);
    layout->addWidget(buttons);
    dialogsizing::fit(this);
}

QWidget* ClipAttributesDialog::buildVideoTab(const MediaItem& item)
{
    const media::MediaInfo& info = item.info;
    const ClipAttributes& a = item.attributes;
    auto* page = new QWidget;
    auto* form = new QFormLayout(page);

    // Pixel aspect ratio: Auto shows the file's own value.
    m_par = new QComboBox;
    m_par->setObjectName(QStringLiteral("PixelAspect"));
    const Rational fileSar
        = info.sampleAspectRatio.isValid() ? info.sampleAspectRatio : Rational {1, 1};
    m_par->addItem(tr("Auto (file: %1)").arg(ratioText(fileSar)), 0);
    for (const ParPreset& p : kParPresets) {
        m_par->addItem(
            QStringLiteral("%1 (%2)").arg(tr(p.label), ratioText(p.value)), parKey(p.value));
    }
    if (a.pixelAspect.isValid() && m_par->findData(parKey(a.pixelAspect)) < 0)
        m_par->addItem(tr("Custom (%1)").arg(ratioText(a.pixelAspect)), parKey(a.pixelAspect));
    m_par->setCurrentIndex(std::max(0, m_par->findData(parKey(a.pixelAspect))));
    m_par->setToolTip(tr("How wide one pixel is. With proxy media the original's shape is used "
                         "(proxies have square pixels)."));
    form->addRow(tr("Pixel aspect ratio:"), m_par);

    // Data levels.
    auto* levels = new QWidget;
    auto* levelsRow = new QHBoxLayout(levels);
    levelsRow->setContentsMargins(0, 0, 0, 0);
    m_levels = new QButtonGroup(this);
    const std::pair<DataLevels, QString> levelChoices[] = {{DataLevels::Auto, tr("Auto")},
        {DataLevels::Video, tr("Video")}, {DataLevels::Full, tr("Full")}};
    for (const auto& [value, label] : levelChoices) {
        auto* b = new QRadioButton(label);
        b->setObjectName(QStringLiteral("Levels_") + dataLevelsToString(value));
        b->setChecked(a.levels == value);
        m_levels->addButton(b, int(value));
        levelsRow->addWidget(b);
    }
    levelsRow->addStretch();
    levels->setToolTip(tr("Video: 16 - 235 is black to white (most cameras). Full: 0 - 255. "
                          "Applied by the GPU renderer (not in the software fallback)."));
    form->addRow(tr("Data levels:"), levels);

    // Field order and deinterlacing.
    m_fieldOrder = new QComboBox;
    m_fieldOrder->setObjectName(QStringLiteral("FieldOrder"));
    m_fieldOrder->addItem(tr("Auto (upper field first)"), int(FieldOrder::Auto));
    m_fieldOrder->addItem(tr("Progressive"), int(FieldOrder::Progressive));
    m_fieldOrder->addItem(tr("Upper field first"), int(FieldOrder::UpperFirst));
    m_fieldOrder->addItem(tr("Lower field first"), int(FieldOrder::LowerFirst));
    m_fieldOrder->setCurrentIndex(std::max(0, m_fieldOrder->findData(int(a.fieldOrder))));
    form->addRow(tr("Field dominance:"), m_fieldOrder);
    m_deinterlace = new QCheckBox(tr("Enable deinterlacing"));
    m_deinterlace->setObjectName(QStringLiteral("Deinterlace"));
    m_deinterlace->setChecked(a.deinterlace);
    m_deinterlace->setToolTip(tr("Shows the first field only, interpolating the lines of the "
                                 "other one (no combing on motion; half the vertical detail). "
                                 "GPU renderer only."));
    form->addRow(QString(), m_deinterlace);
    const auto syncDeinterlace = [this] {
        const bool progressive
            = FieldOrder(m_fieldOrder->currentData().toInt()) == FieldOrder::Progressive;
        m_deinterlace->setEnabled(!progressive);
    };
    connect(m_fieldOrder, &QComboBox::currentIndexChanged, this, syncDeinterlace);
    syncDeinterlace();

    // Rotation on top of the file's own.
    m_rotation = new QComboBox;
    m_rotation->setObjectName(QStringLiteral("Rotation"));
    for (const int deg : {0, 90, 180, 270})
        m_rotation->addItem(deg == 0 ? tr("None") : tr("%1 degrees clockwise").arg(deg), deg);
    m_rotation->setCurrentIndex(std::max(0, m_rotation->findData(normalizedRotation(a.rotation))));
    if (info.rotation != 0)
        m_rotation->setToolTip(
            tr("Added to the file's own rotation (%1 degrees).").arg(info.rotation));
    form->addRow(tr("Rotation:"), m_rotation);
    m_colorSpace = new QComboBox;
    m_colorSpace->setObjectName(QStringLiteral("InputColorSpace"));
    m_colorSpace->addItem(media::isRawPath(item.path) ? tr("Automatic (sRGB, from Camera Raw)")
                                                      : tr("Automatic (from the file)"),
        QString());
    for (const cm::ColorSpace& space : cm::colorSpaces())
        m_colorSpace->addItem(cm::colorSpaceName(space), QString::fromLatin1(space.id));
    m_colorSpace->setCurrentIndex(std::max(0, m_colorSpace->findData(a.inputColorSpace)));
    m_colorSpace->setToolTip(tr("What the file was recorded in. Used when the project's color "
                                "science is Color managed (Project Settings > Color "
                                "Management)."));
    form->addRow(tr("Input color space:"), m_colorSpace);

    // Video frame rate: the file's frames are played at this rate (60 fps file as 24 fps).
    m_frameRate = new QComboBox;
    m_frameRate->setObjectName(QStringLiteral("VideoFrameRate"));
    m_frameRate->addItem(
        info.frameRate.isValid()
            ? tr("Auto (file: %1 fps)").arg(QString::number(info.frameRate.toDouble(), 'g', 5))
            : tr("Auto"),
        QVariant::fromValue(QPoint(0, 1)));
    auto addRate = [this](Rational r) {
        m_frameRate->addItem(
            tr("%1 fps").arg(QString::number(r.toDouble(), 'g', 5)), QVariant(QPoint(r.num, r.den)));
    };
    for (const Rational& r : ProjectSettingsDialog::frameRates())
        addRate(r);
    if (a.frameRate.isValid() && m_frameRate->findData(QPoint(a.frameRate.num, a.frameRate.den)) < 0)
        addRate(a.frameRate);
    m_frameRate->setCurrentIndex(
        std::max(0, m_frameRate->findData(QPoint(a.frameRate.num > 0 ? a.frameRate.num : 0,
                        a.frameRate.num > 0 ? a.frameRate.den : 1))));
    m_frameRate->setEnabled(info.hasVideo && !info.isStillImage);
    m_frameRate->setToolTip(tr("Plays the file's frames at this rate: a 60 fps file at 24 fps "
                               "runs 2.5 times slower and is 2.5 times longer. Applies to clips "
                               "added after the change."));
    form->addRow(tr("Video frame rate:"), m_frameRate);

    // Alpha mode.
    m_alphaMode = new QComboBox;
    m_alphaMode->setObjectName(QStringLiteral("AlphaMode"));
    m_alphaMode->addItem(tr("Auto"), int(AlphaMode::Auto));
    m_alphaMode->addItem(tr("Premultiplied"), int(AlphaMode::Premultiplied));
    m_alphaMode->addItem(tr("Straight"), int(AlphaMode::Straight));
    m_alphaMode->addItem(tr("None"), int(AlphaMode::None));
    m_alphaMode->setCurrentIndex(std::max(0, m_alphaMode->findData(int(a.alphaMode))));
    m_alphaMode->setToolTip(tr("How the file's alpha channel is read. Premultiplied: the colour "
                               "already includes the alpha. Straight: it does not. None: the "
                               "picture is opaque. GPU renderer only."));
    form->addRow(tr("Alpha mode:"), m_alphaMode);
    // Super Scale (spec 383): an AI model enlarges small clips.
    m_superScale = new QComboBox;
    m_superScale->setObjectName(QStringLiteral("SuperScale"));
    m_superScale->addItem(tr("None"), 0);
    m_superScale->addItem(tr("Auto"), kSuperScaleAuto);
    for (const int times : {2, 3, 4})
        m_superScale->addItem(tr("%1x").arg(times), times);
    m_superScale->setCurrentIndex(std::max(0, m_superScale->findData(a.superScale)));
    m_superScale->setToolTip(tr("AI tool: a model on this computer enlarges a small clip and "
                                "rebuilds detail. Auto enlarges as much as the timeline needs."));
    form->addRow(tr("Super Scale (AI):"), m_superScale);
    m_sharpness = new QComboBox;
    m_sharpness->setObjectName(QStringLiteral("SuperScaleSharpness"));
    m_sharpness->addItem(tr("Low"), 0);
    m_sharpness->addItem(tr("Medium"), 1);
    m_sharpness->addItem(tr("High"), 2);
    m_sharpness->setCurrentIndex(std::max(0, m_sharpness->findData(a.superScaleSharpness)));
    m_sharpness->setToolTip(tr("How much the edges of the enlarged picture are sharpened."));
    form->addRow(tr("Sharpness:"), m_sharpness);
    auto* scaleStatus = new AiFrameStatus(aiframes::FrameModel::SuperScale);
    form->addRow(QString(), scaleStatus);
    const auto syncScale = [this, scaleStatus] {
        const bool on = m_superScale->currentData().toInt() != 0;
        m_sharpness->setEnabled(on);
        scaleStatus->setVisible(on);
        if (isVisible())
            adjustSize(); // the note below needs its room
    };
    connect(m_superScale, &QComboBox::currentIndexChanged, this, syncScale);
    syncScale();

    return page;
}

void ClipAttributesDialog::fillChannels(QComboBox* box, bool withMix)
{
    box->clear();
    for (int c = 0; c < std::max(m_channels, 1); ++c)
        box->addItem(tr("Channel %1").arg(c + 1), c);
    if (withMix)
        box->addItem(tr("All channels (mix)"), kMixAllChannels);
    box->addItem(tr("Mute"), kMutedChannel);
}

QWidget* ClipAttributesDialog::buildAudioTab(const MediaItem& item)
{
    const ClipAttributes& a = item.attributes;
    auto* page = new QWidget;
    auto* form = new QFormLayout(page);
    auto* source = new QLabel(m_channels > 0
            ? plural(m_channels, tr("%n source channel"), tr("%n source channels"))
            : tr("No audio channels"));
    form->addRow(tr("Source:"), source);

    // Files with several audio tracks (OBS: game, mic, Discord): which ones new edits bring in,
    // one clip per ticked track.
    const media::MediaInfo& info = item.info;
    if (info.audioTrackCount() > 1) {
        auto* tracks = new QWidget;
        auto* column = new QVBoxLayout(tracks);
        column->setContentsMargins(0, 0, 0, 0);
        for (int t = 0; t < info.audioTrackCount(); ++t) {
            QString text = tr("Track %1").arg(t + 1);
            if (t < info.audioStreams.size()) {
                const media::AudioStreamInfo& s = info.audioStreams[t];
                QStringList parts {s.codec, tr("%1 ch").arg(s.channels)};
                if (!s.title.isEmpty())
                    parts.prepend(s.title);
                text += QStringLiteral(": ") + parts.join(QStringLiteral(", "));
            }
            auto* box = new QCheckBox(text);
            box->setObjectName(QStringLiteral("AudioTrack%1").arg(t + 1));
            box->setChecked(audioTrackUsed(a, t));
            box->setToolTip(tr("Edits that bring this file in (insert, overwrite, append, drag "
                               "and drop) make one audio clip for each ticked track. Clips "
                               "already on the timeline keep their track."));
            connect(box, &QCheckBox::toggled, this, [this, box](bool on) {
                if (on)
                    return;
                // At least one track stays in use.
                const bool any = std::any_of(m_audioTrackBoxes.cbegin(), m_audioTrackBoxes.cend(),
                    [](const QCheckBox* b) { return b->isChecked(); });
                if (!any)
                    box->setChecked(true);
            });
            column->addWidget(box);
            m_audioTrackBoxes.append(box);
        }
        form->addRow(tr("Audio tracks:"), tracks);
    }

    m_format = new QComboBox;
    m_format->setObjectName(QStringLiteral("ChannelFormat"));
    m_format->addItem(tr("Default (as in the file)"), int(ChannelFormat::Auto));
    m_format->addItem(tr("Stereo (choose the channels)"), int(ChannelFormat::Stereo));
    m_format->addItem(tr("Mono (one channel on both sides)"), int(ChannelFormat::Mono));
    m_format->setCurrentIndex(std::max(0, m_format->findData(int(a.channelFormat))));
    form->addRow(tr("Format:"), m_format);

    m_left = new QComboBox;
    m_left->setObjectName(QStringLiteral("LeftChannel"));
    m_right = new QComboBox;
    m_right->setObjectName(QStringLiteral("RightChannel"));
    m_leftLabel = new QLabel(tr("Left:"));
    m_rightLabel = new QLabel(tr("Right:"));
    form->addRow(m_leftLabel, m_left);
    form->addRow(m_rightLabel, m_right);
    m_swap = new QPushButton(tr("Swap Left and Right"));
    m_swap->setObjectName(QStringLiteral("SwapChannels"));
    form->addRow(QString(), m_swap);

    fillChannels(m_left, a.channelFormat == ChannelFormat::Mono);
    fillChannels(m_right, false);
    m_left->setCurrentIndex(std::max(0, m_left->findData(a.left)));
    m_right->setCurrentIndex(std::max(0, m_right->findData(m_channels > 1 ? a.right : 0)));

    connect(m_format, &QComboBox::currentIndexChanged, this, [this] {
        // Mono offers the mix of all channels for its one source.
        const QVariant left = m_left->currentData();
        fillChannels(m_left, ChannelFormat(m_format->currentData().toInt()) == ChannelFormat::Mono);
        m_left->setCurrentIndex(std::max(0, m_left->findData(left)));
        updateAudioEnabled();
    });
    connect(m_swap, &QPushButton::clicked, this, [this] {
        const QVariant l = m_left->currentData();
        const QVariant r = m_right->currentData();
        m_left->setCurrentIndex(std::max(0, m_left->findData(r)));
        m_right->setCurrentIndex(std::max(0, m_right->findData(l)));
    });
    updateAudioEnabled();
    return page;
}

void ClipAttributesDialog::updateAudioEnabled()
{
    const auto format = ChannelFormat(m_format->currentData().toInt());
    const bool custom = format != ChannelFormat::Auto;
    m_left->setEnabled(custom);
    m_leftLabel->setEnabled(custom);
    m_leftLabel->setText(format == ChannelFormat::Mono ? tr("Channel:") : tr("Left:"));
    const bool stereo = format == ChannelFormat::Stereo;
    m_right->setEnabled(stereo);
    m_rightLabel->setEnabled(stereo);
    m_swap->setEnabled(stereo);
    const QString why = custom ? QString() : tr("Choose Stereo or Mono to route the channels");
    m_left->setToolTip(why);
    m_right->setToolTip(stereo ? QString() : tr("Only used by the Stereo format"));
}

QWidget* ClipAttributesDialog::buildTimecodeTab(const MediaItem& item)
{
    const ClipAttributes& a = item.attributes;
    auto* page = new QWidget;
    auto* form = new QFormLayout(page);
    m_overrideTc = new QCheckBox(tr("Use this start timecode"));
    m_overrideTc->setObjectName(QStringLiteral("OverrideTimecode"));
    m_overrideTc->setChecked(a.overrideTimecode);
    m_timecode = new QLineEdit(timecode::format(a.startTimecodeFrames, m_tcRate));
    m_timecode->setObjectName(QStringLiteral("StartTimecode"));
    m_timecode->setEnabled(a.overrideTimecode);
    m_timecode->setToolTip(tr("Shown in the source viewer for frame 0 of the media (%1 fps).")
                               .arg(m_tcRate.toDouble(), 0, 'f', 3));
    connect(m_overrideTc, &QCheckBox::toggled, m_timecode, &QWidget::setEnabled);
    form->addRow(QString(), m_overrideTc);
    form->addRow(tr("Start timecode:"), m_timecode);
    return page;
}

ClipAttributes ClipAttributesDialog::result() const
{
    ClipAttributes a = m_initial;
    a.pixelAspect = parFromKey(m_par->currentData().toInt());
    a.levels = DataLevels(std::max(0, m_levels->checkedId()));
    a.fieldOrder = FieldOrder(m_fieldOrder->currentData().toInt());
    a.deinterlace = m_deinterlace->isChecked();
    a.superScale = m_superScale->currentData().toInt();
    a.superScaleSharpness = m_sharpness->currentData().toInt();
    a.rotation = m_rotation->currentData().toInt();
    a.inputColorSpace = m_colorSpace->currentData().toString();
    const QPoint rate = m_frameRate->currentData().toPoint();
    a.frameRate = rate.x() > 0 ? Rational {rate.x(), rate.y()} : Rational {0, 1};
    a.alphaMode = AlphaMode(m_alphaMode->currentData().toInt());
    a.channelFormat = ChannelFormat(m_format->currentData().toInt());
    if (a.channelFormat == ChannelFormat::Auto) {
        a.left = 0;
        a.right = 1;
    } else {
        a.left = m_left->currentData().toInt();
        a.right = a.channelFormat == ChannelFormat::Stereo ? m_right->currentData().toInt() : 1;
    }
    a.audioTracks = 0; // all
    if (!m_audioTrackBoxes.isEmpty()) {
        quint64 mask = 0;
        bool all = true;
        for (int t = 0; t < m_audioTrackBoxes.size() && t < 64; ++t) {
            if (m_audioTrackBoxes[t]->isChecked())
                mask |= quint64(1) << t;
            else
                all = false;
        }
        a.audioTracks = all ? 0 : mask;
    }
    if (m_cameraRaw)
        a.cameraRaw = m_cameraRaw->settings();
    a.overrideTimecode = m_overrideTc->isChecked();
    if (a.overrideTimecode) {
        if (const auto f = timecode::parse(m_timecode->text(), m_tcRate))
            a.startTimecodeFrames = std::max<int64_t>(0, *f);
    } else {
        a.startTimecodeFrames = 0;
    }
    return a;
}

namespace clipattributes {

QStringList editableItems(const Project& project, const QStringList& ids)
{
    QStringList out;
    for (const QString& id : ids) {
        const MediaItem* item = project.mediaPool()->item(id);
        if (item && item->kind == MediaItemKind::File && !out.contains(id))
            out.append(id);
    }
    return out;
}

QStringList timelineTargets(const AppContext& ctx)
{
    QStringList ids;
    if (!ctx.project || !ctx.selection)
        return ids;
    const TimelineData& data = ctx.project->timeline()->data();
    for (const quint64 clipId : ctx.selection->clips()) {
        const ClipData* clip = editops::clipById(data, clipId);
        if (clip && clip->kind == ClipKind::Media && !ids.contains(clip->mediaId))
            ids.append(clip->mediaId);
    }
    return editableItems(*ctx.project, ids);
}

QVector<quint64> timelineClips(const AppContext& ctx)
{
    QVector<quint64> out;
    if (!ctx.project || !ctx.selection)
        return out;
    const TimelineData& data = ctx.project->timeline()->data();
    // Linked partners too: selecting the video half still reroutes its audio.
    for (const quint64 selected : ctx.selection->clips()) {
        for (const quint64 clipId : editops::linkedClips(data, selected)) {
            const ClipData* clip = editops::clipById(data, clipId);
            if (clip && clip->kind == ClipKind::Media && !out.contains(clipId)
                && !editableItems(*ctx.project, {clip->mediaId}).isEmpty())
                out.append(clipId);
        }
    }
    return out;
}

bool apply(Project& project, const QStringList& ids, const ClipAttributes& attributes)
{
    const QStringList items = editableItems(project, ids);
    if (items.isEmpty())
        return false;
    bool changed = false;
    project.beginEdit(QObject::tr("Clip Attributes"));
    for (const QString& id : items) {
        const MediaItem* item = project.mediaPool()->item(id);
        if (item && !(item->attributes == attributes)) {
            project.mediaPool()->setItemAttributes(id, attributes);
            changed = true;
        }
    }
    if (changed)
        project.endEdit();
    else
        project.cancelEdit();
    return changed;
}

bool setInputColorSpace(Project& project, const QStringList& ids, const QString& space)
{
    const QStringList items = editableItems(project, ids);
    bool changed = false;
    project.beginEdit(QObject::tr("Input Color Space"));
    for (const QString& id : items) {
        const MediaItem* item = project.mediaPool()->item(id);
        if (item && item->attributes.inputColorSpace != space) {
            ClipAttributes a = item->attributes;
            a.inputColorSpace = space;
            project.mediaPool()->setItemAttributes(id, a);
            changed = true;
        }
    }
    if (changed)
        project.endEdit();
    else
        project.cancelEdit();
    return changed;
}

bool setInputLut(Project& project, const QStringList& ids, const QString& path)
{
    const QStringList items = editableItems(project, ids);
    if (items.isEmpty())
        return false;
    bool changed = false;
    project.beginEdit(QObject::tr("Input LUT"));
    for (const QString& id : items) {
        const MediaItem* item = project.mediaPool()->item(id);
        if (item && item->attributes.inputLut != path) {
            ClipAttributes a = item->attributes;
            a.inputLut = path;
            project.mediaPool()->setItemAttributes(id, a);
            changed = true;
        }
    }
    if (changed)
        project.endEdit();
    else
        project.cancelEdit();
    return changed;
}

bool applyToClips(Project& project, const QVector<quint64>& clipIds, const ClipAttributes& result,
    bool audioChanged)
{
    const AudioMapping mapping = audioMappingOf(result);
    bool changed = false;
    project.beginEdit(QObject::tr("Clip Attributes"));
    // Everything but the routing belongs to the media pool item.
    QStringList seen;
    for (const quint64 clipId : clipIds) {
        const ClipData* clip = editops::clipById(project.timeline()->data(), clipId);
        if (!clip || seen.contains(clip->mediaId))
            continue;
        seen.append(clip->mediaId);
        const MediaItem* item = project.mediaPool()->item(clip->mediaId);
        if (!item || item->kind != MediaItemKind::File)
            continue;
        const ClipAttributes wanted = withAudioMapping(result, audioMappingOf(item->attributes));
        if (!(item->attributes == wanted)) {
            project.mediaPool()->setItemAttributes(clip->mediaId, wanted);
            changed = true;
        }
    }
    if (audioChanged) {
        TimelineData& data = project.timeline()->mutableData();
        for (const quint64 clipId : clipIds) {
            ClipData* clip = editops::clipById(data, clipId);
            if (clip && clip->kind == ClipKind::Media && clip->audioMapping != mapping) {
                clip->audioMapping = mapping;
                changed = true;
            }
        }
    }
    if (changed)
        project.endEdit();
    else
        project.cancelEdit();
    return changed;
}

bool editClips(Project& project, const QVector<quint64>& clipIds, QWidget* parent)
{
    const ClipData* first = nullptr;
    for (const quint64 clipId : clipIds) {
        first = editops::clipById(project.timeline()->data(), clipId);
        if (first)
            break;
    }
    if (!first)
        return false;
    const MediaItem* source = project.mediaPool()->item(first->mediaId);
    if (!source || source->kind != MediaItemKind::File)
        return false;
    // The dialog shows the clip's own routing (its override, else the item's).
    MediaItem shown = *source;
    shown.attributes = withAudioMapping(shown.attributes,
        first->audioMapping.value_or(audioMappingOf(source->attributes)));
    const AudioMapping before = audioMappingOf(shown.attributes);
    ClipAttributesDialog dialog(shown, int(clipIds.size()), parent);
    if (dialog.exec() != QDialog::Accepted)
        return false;
    const ClipAttributes result = dialog.result();
    return applyToClips(project, clipIds, result, audioMappingOf(result) != before);
}

bool edit(Project& project, const QStringList& ids, QWidget* parent)
{
    const QStringList items = editableItems(project, ids);
    if (items.isEmpty())
        return false;
    ClipAttributesDialog dialog(
        *project.mediaPool()->item(items.front()), int(items.size()), parent);
    if (dialog.exec() != QDialog::Accepted)
        return false;
    return apply(project, items, dialog.result());
}

} // namespace clipattributes

} // namespace kk
