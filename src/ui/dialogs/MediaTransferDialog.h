// SPDX-License-Identifier: GPL-3.0-or-later
// MediaTransferDialog — File > Media Management: which media (entire project, timelines, the
// clips selected in the media pool), what to do with them (copy, move, transcode), all of them
// or only the used part, where to, and the size before and after.
#pragma once

#include "export/MediaTransfer.h"

#include <QDialog>
#include <QStringList>

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QListWidget;
class QPushButton;
class QRadioButton;

namespace kk {

class MediaSelectionWidget;

class MediaTransferDialog : public QDialog
{
    Q_OBJECT

public:
    /// @p json the project document, @p selected the ids selected in the media pool.
    MediaTransferDialog(const QByteArray& json, const QString& baseDir,
        const QStringList& selected, QWidget* parent = nullptr);

    [[nodiscard]] transfer::Options options() const;

private:
    void refresh();

    QByteArray m_json;
    QString m_baseDir;
    QStringList m_selected;
    QRadioButton* m_project = nullptr;
    QRadioButton* m_timelines = nullptr;
    QRadioButton* m_clips = nullptr;
    QListWidget* m_list = nullptr;
    QComboBox* m_action = nullptr;
    QComboBox* m_format = nullptr;
    MediaSelectionWidget* m_selection = nullptr;
    QCheckBox* m_relink = nullptr;
    QLineEdit* m_folder = nullptr;
    QLabel* m_size = nullptr;
    QLabel* m_undo = nullptr;
    QPushButton* m_start = nullptr;
};

} // namespace kk
