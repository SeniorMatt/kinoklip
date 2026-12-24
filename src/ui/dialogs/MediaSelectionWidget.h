// SPDX-License-Identifier: GPL-3.0-or-later
// MediaSelectionWidget — the "which media, which part of them" choices shared by Export Project
// Archive, the single-file project and Media Management (spec 378).
#pragma once

#include "pack/MediaSelection.h"

#include <QWidget>

class QCheckBox;
class QSpinBox;

namespace kk {

class MediaSelectionWidget : public QWidget
{
    Q_OBJECT

public:
    /// Object names of the controls start with @p prefix ("archive" -> "archiveUsedOnly",
    /// "archiveTrim", "archiveHandles").
    explicit MediaSelectionWidget(const QString& prefix, QWidget* parent = nullptr);

    [[nodiscard]] pack::SelectionOptions options() const;

private:
    QCheckBox* m_usedOnly = nullptr;
    QCheckBox* m_trim = nullptr;
    QSpinBox* m_handles = nullptr;
};

} // namespace kk
