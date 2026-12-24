// SPDX-License-Identifier: GPL-3.0-or-later
// Data Burn-In: what is drawn over the picture, for the project or one clip (core/BurnIn.h).
// Stays open beside the viewer; every change is applied at once, as one undo step.
#pragma once

#include "core/BurnIn.h"

#include <QDialog>

#include <array>

class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QLineEdit;

namespace kk {

class Project;
class SelectionModel;

class BurnInDialog : public QDialog
{
    Q_OBJECT
public:
    /// @p selection gives the clip of the "Selected clip" scope (may be null).
    BurnInDialog(Project& project, SelectionModel* selection, QWidget* parent = nullptr);

    /// Shows the stored settings of the current scope in the controls.
    void refresh();

private:
    /// The selected clip of the active timeline, 0 = none.
    [[nodiscard]] quint64 clipId() const;
    void apply();

    Project& m_project;
    SelectionModel* m_selection = nullptr;
    bool m_loading = false;
    QComboBox* m_scope = nullptr;
    QCheckBox* m_own = nullptr;
    QWidget* m_body = nullptr;
    std::array<QCheckBox*, kBurnInItems> m_on {};
    std::array<QComboBox*, kBurnInItems> m_place {};
    QLineEdit* m_text = nullptr;
    QLineEdit* m_logo = nullptr;
    QDoubleSpinBox* m_size = nullptr;
    QDoubleSpinBox* m_logoSize = nullptr;
    QDoubleSpinBox* m_opacity = nullptr;
    QDoubleSpinBox* m_background = nullptr;
    QCheckBox* m_stills = nullptr;
};

} // namespace kk
