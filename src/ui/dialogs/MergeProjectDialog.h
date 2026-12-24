// SPDX-License-Identifier: GPL-3.0-or-later
// MergeProjectDialog — File > Merge Project Changes: pick the common base and the other person's
// project file, see what theirs brings and choose a side for every conflict (core/ProjectMerge.h).
// The dialog only computes; the caller applies document() as one edit.
#pragma once

#include "core/ProjectMerge.h"

#include <QDialog>

class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QPushButton;
class QTreeWidget;

namespace kk {

class MergeProjectDialog : public QDialog
{
    Q_OBJECT
public:
    /// @p mine is the open project (Project::documentJson(@p projectPath)).
    MergeProjectDialog(QByteArray mine, QString projectPath, QWidget* parent = nullptr);

    void setFiles(const QString& base, const QString& theirs);
    /// The merge with the chosen sides; ok is false until both files were read.
    [[nodiscard]] const merge::Result& result() const { return m_result; }
    void choose(const QString& conflictId, bool theirs);

private:
    void load();
    void run();
    void fill();

    QByteArray m_mine;
    QString m_projectPath;
    QByteArray m_base;
    QByteArray m_theirs;
    merge::Choices m_choices;
    merge::Result m_result;
    QLineEdit* m_baseFile = nullptr;
    QLineEdit* m_theirsFile = nullptr;
    QLabel* m_message = nullptr;
    QTreeWidget* m_conflicts = nullptr;
    QPlainTextEdit* m_changes = nullptr;
    QPushButton* m_merge = nullptr;
};

} // namespace kk
