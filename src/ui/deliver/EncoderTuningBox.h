// SPDX-License-Identifier: GPL-3.0-or-later
// EncoderTuningBox — Deliver > Video > Advanced: the x264 / x265 controls (spec 345).
#pragma once

#include "export/ExportSettings.h"

#include <QWidget>

class QCheckBox;
class QComboBox;
class QFormLayout;
class QLabel;
class QLineEdit;
class QSpinBox;

namespace kk::deliver {

class EncoderTuningBox : public QWidget
{
    Q_OBJECT
public:
    explicit EncoderTuningBox(QWidget* parent = nullptr);

    [[nodiscard]] EncoderTuning tuning() const;
    /// Shows @p video's tuning, with the choices of its codec. Does not emit changed().
    void setTuning(const VideoExportSettings& video);
    /// The encoder's answer to the settings; empty hides the line.
    void setMessage(const QString& message);

signals:
    void changed();

private:
    QString m_codec;
    bool m_filling = false;
    QFormLayout* m_form = nullptr;
    QComboBox* m_preset = nullptr;
    QComboBox* m_tune = nullptr;
    QComboBox* m_profile = nullptr;
    QComboBox* m_level = nullptr;
    QSpinBox* m_maxRate = nullptr;
    QSpinBox* m_buffer = nullptr;
    QCheckBox* m_twoPass = nullptr;
    QSpinBox* m_bFrames = nullptr;
    QSpinBox* m_refFrames = nullptr;
    QLineEdit* m_extra = nullptr;
    QLabel* m_message = nullptr;
};

} // namespace kk::deliver
