// SPDX-License-Identifier: GPL-3.0-or-later
// CameraRawForm — the Camera Raw settings as controls, shared by the Color page's Camera Raw
// palette and Clip Attributes.
#pragma once

#include "core/ClipAttributes.h"

#include <QWidget>

class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QSpinBox;

namespace kk {

class CameraRawForm : public QWidget
{
    Q_OBJECT
public:
    explicit CameraRawForm(QWidget* parent = nullptr);

    /// Low, narrow rows for the Color page palette, which is small on a 1366x768 screen.
    void setCompact();

    /// Shows @p settings without emitting changed().
    void setSettings(const CameraRaw& settings);
    [[nodiscard]] CameraRaw settings() const { return m_settings; }

Q_SIGNALS:
    /// The user changed a control.
    void changed(const kk::CameraRaw& settings);

private:
    void read();
    void showValues();

    CameraRaw m_settings;
    bool m_showing = false;
    QComboBox* m_decode = nullptr;
    QComboBox* m_whiteBalance = nullptr;
    QSpinBox* m_temperature = nullptr;
    QSpinBox* m_tint = nullptr;
    QDoubleSpinBox* m_exposure = nullptr;
    QSpinBox* m_highlights = nullptr;
    QSpinBox* m_shadows = nullptr;
    QCheckBox* m_recovery = nullptr;
    QSpinBox* m_sharpness = nullptr;
    QComboBox* m_quality = nullptr;
};

} // namespace kk
