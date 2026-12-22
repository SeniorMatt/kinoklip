// SPDX-License-Identifier: GPL-3.0-or-later
// EncoderTuningBox — the choices are the ones x264 and x265 list themselves (--fullhelp);
// HandBrake offers the same set in its Video tab (preset, tune, profile, level, extra options).
#include "ui/deliver/EncoderTuningBox.h"

#include <QCheckBox>
#include <QComboBox>
#include <QFormLayout>
#include <QLabel>
#include <QLineEdit>
#include <QSpinBox>

namespace kk::deliver {

namespace {

QComboBox* combo(const char* name)
{
    auto* box = new QComboBox;
    box->setObjectName(QLatin1String(name));
    box->setMinimumContentsLength(8);
    box->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    return box;
}

QSpinBox* spin(const char* name, int min, int max, const QString& automatic)
{
    auto* box = new QSpinBox;
    box->setObjectName(QLatin1String(name));
    box->setRange(min, max);
    box->setSpecialValueText(automatic);
    box->setKeyboardTracking(false);
    return box;
}

/// Encoder words ("film", "main10", "4.1") are shown as they are; the empty id is @p first.
/// A value only the other codec knows (@p other) is dropped: it was picked before the codec
/// was changed.
void fill(QComboBox* box, const QString& first, const char* words, const QString& current,
    const char* other = "")
{
    box->clear();
    box->addItem(first, QString());
    const QStringList list = QString::fromLatin1(words).split(QLatin1Char(' '));
    for (const QString& word : list)
        box->addItem(word, word);
    // A value from a preset file that is not in the list is kept (the encoder judges it).
    const bool foreign = QString::fromLatin1(other).split(QLatin1Char(' ')).contains(current);
    if (!current.isEmpty() && !list.contains(current) && !foreign)
        box->addItem(current, current);
    box->setCurrentIndex(std::max(0, box->findData(current)));
}

} // namespace

EncoderTuningBox::EncoderTuningBox(QWidget* parent)
    : QWidget(parent)
{
    m_form = new QFormLayout(this);
    m_form->setContentsMargins(0, 0, 0, 0);
    m_form->setRowWrapPolicy(QFormLayout::WrapLongRows);
    m_form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    m_preset = combo("TuningPreset");
    m_tune = combo("TuningTune");
    m_profile = combo("TuningProfile");
    m_level = combo("TuningLevel");
    m_maxRate = spin("TuningMaxRate", 0, 2000000, tr("Automatic"));
    m_maxRate->setSuffix(tr(" kb/s"));
    m_maxRate->setSingleStep(1000);
    m_buffer = spin("TuningBuffer", 0, 2000000, tr("Automatic"));
    m_buffer->setSuffix(tr(" kbit"));
    m_buffer->setSingleStep(1000);
    m_twoPass = new QCheckBox(tr("Two passes"));
    m_twoPass->setObjectName(QStringLiteral("TuningTwoPass"));
    m_twoPass->setToolTip(tr("The picture is rendered twice; the second pass spreads the average "
                             "bit rate better. Needs \"Restrict to\" a bit rate."));
    m_bFrames = spin("TuningBFrames", -1, 16, tr("Automatic"));
    m_refFrames = spin("TuningRefFrames", 0, 16, tr("Automatic"));
    m_extra = new QLineEdit;
    m_extra->setObjectName(QStringLiteral("TuningExtra"));
    m_extra->setPlaceholderText(QStringLiteral("key=value:key=value"));
    m_extra->setToolTip(tr("Passed to x264 or x265 as written. The encoder checks them before "
                           "the render starts."));
    m_message = new QLabel;
    m_message->setObjectName(QStringLiteral("TuningMessage"));
    m_message->setWordWrap(true);
    m_message->setTextFormat(Qt::PlainText);
    m_message->hide();

    m_form->addRow(tr("Preset"), m_preset);
    m_form->addRow(tr("Tune"), m_tune);
    m_form->addRow(tr("Profile"), m_profile);
    m_form->addRow(tr("Level"), m_level);
    m_form->addRow(tr("Maximum bit rate"), m_maxRate);
    m_form->addRow(tr("Buffer size"), m_buffer);
    m_form->addRow(QString(), m_twoPass);
    m_form->addRow(tr("B-frames"), m_bFrames);
    m_form->addRow(tr("Reference frames"), m_refFrames);
    m_form->addRow(tr("Extra parameters"), m_extra);
    m_form->addRow(m_message);

    auto emitChanged = [this] {
        if (!m_filling)
            emit changed();
    };
    for (QComboBox* box : {m_preset, m_tune, m_profile, m_level})
        connect(box, &QComboBox::currentIndexChanged, this, emitChanged);
    for (QSpinBox* box : {m_maxRate, m_buffer, m_bFrames, m_refFrames})
        connect(box, &QSpinBox::valueChanged, this, emitChanged);
    connect(m_twoPass, &QCheckBox::toggled, this, emitChanged);
    connect(m_extra, &QLineEdit::editingFinished, this, emitChanged);
}

EncoderTuning EncoderTuningBox::tuning() const
{
    EncoderTuning t;
    t.preset = m_preset->currentData().toString();
    t.tune = m_tune->currentData().toString();
    t.profile = m_profile->currentData().toString();
    t.level = m_level->currentData().toString();
    t.maxRateKbps = m_maxRate->value();
    t.bufferKbits = m_buffer->value();
    t.twoPass = m_twoPass->isChecked();
    t.bFrames = m_bFrames->value();
    t.refFrames = m_refFrames->value();
    t.extra = m_extra->text().trimmed();
    return t;
}

void EncoderTuningBox::setTuning(const VideoExportSettings& video)
{
    m_filling = true;
    const EncoderTuning& t = video.tuning;
    const bool x265 = video.codec == QLatin1String("hevc");
    m_codec = video.codec;
    fill(m_preset, tr("Automatic"),
        "ultrafast superfast veryfast faster fast medium slow slower veryslow placebo", t.preset);
    const char* tune264 = "film animation grain stillimage psnr ssim fastdecode zerolatency";
    const char* tune265 = "grain animation psnr ssim fastdecode zerolatency";
    const char* profile264 = "baseline main high high10 high422 high444";
    const char* profile265 = "main main10 main422-10 main444-8 main444-10";
    fill(m_tune, tr("None"), x265 ? tune265 : tune264, t.tune, x265 ? tune264 : tune265);
    fill(m_profile, tr("Automatic"), x265 ? profile265 : profile264, t.profile,
        x265 ? profile264 : profile265);
    fill(m_level, tr("Automatic"), "3.0 3.1 4.0 4.1 4.2 5.0 5.1 5.2 6.0 6.1 6.2", t.level);
    m_maxRate->setValue(t.maxRateKbps);
    m_buffer->setValue(t.bufferKbits);
    m_twoPass->setChecked(t.twoPass);
    m_twoPass->setEnabled(video.rateControl == RateControl::Bitrate);
    m_bFrames->setValue(t.bFrames);
    m_refFrames->setValue(t.refFrames);
    if (m_extra->text().trimmed() != t.extra)
        m_extra->setText(t.extra);
    m_filling = false;
}

void EncoderTuningBox::setMessage(const QString& message)
{
    m_message->setText(message);
    m_message->setVisible(!message.isEmpty());
}

} // namespace kk::deliver
