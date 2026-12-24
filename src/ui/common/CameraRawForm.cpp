// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/common/CameraRawForm.h"

#include "media/RawDevelop.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QSpinBox>

namespace kk {

CameraRawForm::CameraRawForm(QWidget* parent)
    : QWidget(parent)
{
    setObjectName(QStringLiteral("CameraRawForm"));
    auto* row = new QHBoxLayout(this);
    row->setSpacing(16);
    auto* left = new QFormLayout;
    auto* right = new QFormLayout;
    row->addLayout(left);
    row->addLayout(right);
    row->addStretch(1);

    auto combo = [this](const char* name, const QStringList& items, const QString& tip) {
        auto* box = new QComboBox;
        box->setObjectName(QLatin1String(name));
        box->addItems(items);
        box->setToolTip(tip);
        connect(box, &QComboBox::activated, this, &CameraRawForm::read);
        return box;
    };
    auto number = [this](const char* name, int lo, int hi, int step, const QString& tip) {
        auto* box = new QSpinBox;
        box->setObjectName(QLatin1String(name));
        box->setRange(lo, hi);
        box->setSingleStep(step);
        box->setKeyboardTracking(false);
        box->setToolTip(tip);
        connect(box, &QSpinBox::valueChanged, this, &CameraRawForm::read);
        return box;
    };

    m_decode = combo("RawDecode", {tr("Camera Metadata"), tr("Clip")},
        tr("Camera Metadata: as the camera wrote it. Clip: the settings below."));
    left->addRow(tr("Decode using:"), m_decode);
    m_whiteBalance = combo("RawWhiteBalance",
        {tr("As Shot"), tr("Daylight"), tr("Cloudy"), tr("Shade"), tr("Tungsten"),
            tr("Fluorescent"), tr("Flash"), tr("Custom")},
        tr("The light the white balance corrects for."));
    left->addRow(tr("White balance:"), m_whiteBalance);
    m_temperature = number("RawTemperature", 2000, 25000, 100, tr("Colour temperature in kelvin."));
    left->addRow(tr("Color temp:"), m_temperature);
    m_tint = number("RawTint", -150, 150, 1, tr("Negative is greener, positive more magenta."));
    left->addRow(tr("Tint:"), m_tint);
    m_quality = combo("RawQuality", {tr("Automatic"), tr("Full"), tr("Half for playback")},
        tr("Automatic: a frame sequence plays at half size and is full size when paused and "
           "exported; a photo is half size."));
    left->addRow(tr("Decode quality:"), m_quality);

    m_exposure = new QDoubleSpinBox;
    m_exposure->setObjectName(QStringLiteral("RawExposure"));
    m_exposure->setRange(-5.0, 5.0);
    m_exposure->setSingleStep(0.1);
    m_exposure->setKeyboardTracking(false);
    m_exposure->setToolTip(tr("Exposure in stops."));
    connect(m_exposure, &QDoubleSpinBox::valueChanged, this, &CameraRawForm::read);
    right->addRow(tr("Exposure:"), m_exposure);
    m_highlights = number("RawHighlights", -100, 100, 5, tr("Darkens or brightens the bright parts."));
    right->addRow(tr("Highlights:"), m_highlights);
    m_shadows = number("RawShadows", -100, 100, 5, tr("Darkens or brightens the dark parts."));
    right->addRow(tr("Shadows:"), m_shadows);
    m_sharpness = number("RawSharpness", 0, 100, 5, tr("Sharpening. 0 is off."));
    right->addRow(tr("Sharpness:"), m_sharpness);
    m_recovery = new QCheckBox(tr("Highlight recovery"));
    m_recovery->setObjectName(QStringLiteral("RawHighlightRecovery"));
    m_recovery->setToolTip(tr("Rebuilds highlights where only some colour channels clipped and "
                              "keeps what is brighter than white for the grade."));
    connect(m_recovery, &QCheckBox::clicked, this, &CameraRawForm::read);
    right->addRow(QString(), m_recovery);
    showValues();
}

void CameraRawForm::setCompact()
{
    layout()->setContentsMargins(0, 0, 0, 0);
    static_cast<QHBoxLayout*>(layout())->setSpacing(8);
    for (QFormLayout* form : findChildren<QFormLayout*>()) {
        form->setContentsMargins(0, 0, 0, 0);
        form->setVerticalSpacing(1);
        form->setHorizontalSpacing(4);
    }
    for (QComboBox* box : findChildren<QComboBox*>()) {
        box->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
        box->setMinimumContentsLength(14); // "Camera Metadata" in full
        box->setMaximumHeight(22);
    }
    for (QAbstractSpinBox* box : findChildren<QAbstractSpinBox*>()) {
        box->setButtonSymbols(QAbstractSpinBox::NoButtons); // wheel and keys still step
        box->setMaximumHeight(22);
        box->setMaximumWidth(64);
    }
}

void CameraRawForm::setSettings(const CameraRaw& settings)
{
    m_settings = settings;
    showValues();
}

void CameraRawForm::read()
{
    if (m_showing)
        return;
    CameraRaw r = m_settings;
    r.decode = RawDecode(m_decode->currentIndex());
    const auto white = RawWhiteBalance(m_whiteBalance->currentIndex());
    const auto shown = media::rawPresetWhite(m_settings);
    if (sender() == m_temperature || sender() == m_tint) {
        r.whiteBalance = RawWhiteBalance::Custom;
        r.temperature = sender() == m_temperature ? m_temperature->value() : shown[0];
        r.tint = sender() == m_tint ? m_tint->value() : shown[1];
    } else {
        r.whiteBalance = white;
        // Custom starts from the values on show.
        if (white == RawWhiteBalance::Custom && m_settings.whiteBalance != white) {
            r.temperature = shown[0];
            r.tint = shown[1];
        }
    }
    r.exposure = m_exposure->value();
    r.highlights = m_highlights->value();
    r.shadows = m_shadows->value();
    r.highlightRecovery = m_recovery->isChecked();
    r.sharpness = m_sharpness->value();
    r.quality = RawQuality(m_quality->currentIndex());
    if (r == m_settings)
        return;
    m_settings = r;
    showValues();
    Q_EMIT changed(r);
}

void CameraRawForm::showValues()
{
    m_showing = true;
    const CameraRaw& r = m_settings;
    m_decode->setCurrentIndex(int(r.decode));
    m_whiteBalance->setCurrentIndex(int(r.whiteBalance));
    const auto white = media::rawPresetWhite(r);
    m_temperature->setValue(white[0]);
    m_tint->setValue(white[1]);
    m_exposure->setValue(r.exposure);
    m_highlights->setValue(r.highlights);
    m_shadows->setValue(r.shadows);
    m_recovery->setChecked(r.highlightRecovery);
    m_sharpness->setValue(r.sharpness);
    m_quality->setCurrentIndex(int(r.quality));
    const bool clip = r.decode == RawDecode::Clip;
    for (QWidget* w : std::initializer_list<QWidget*> {m_whiteBalance, m_temperature, m_tint,
             m_exposure, m_highlights, m_shadows, m_recovery, m_sharpness})
        w->setEnabled(clip);
    m_showing = false;
}

} // namespace kk
