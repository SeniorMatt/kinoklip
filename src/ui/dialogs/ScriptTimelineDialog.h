// SPDX-License-Identifier: GPL-3.0-or-later
// ScriptTimelineDialog — Media Pool > New Timeline from Script (spec 390): the script (a file or
// pasted text) is matched against the transcripts of the selected clips (core/ScriptMatch.h).
#pragma once

#include <QDialog>
#include <QStringList>

class QCheckBox;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QPushButton;

namespace kk {

class Project;

class ScriptTimelineDialog : public QDialog
{
    Q_OBJECT
public:
    ScriptTimelineDialog(Project* project, const QStringList& mediaIds, QWidget* parent = nullptr);

    /// Reads a .txt, .fountain or .srt file into the text box. False when it cannot be read.
    bool loadScript(const QString& path);
    /// Builds the timeline, adds it to the project and opens it. Returns its uid, 0 when no
    /// line of the script is said in the clips (the status line says so).
    quint64 create();
    /// The selected clips that have no transcript yet.
    [[nodiscard]] QStringList untranscribed() const { return m_untranscribed; }

signals:
    void transcribeRequested(const QStringList& mediaIds);

private:
    void updateButtons();

    Project* m_project;
    QStringList m_mediaIds;
    QStringList m_untranscribed;
    QString m_suffix; ///< of the loaded file; picks the script format
    QLineEdit* m_name = nullptr;
    QPlainTextEdit* m_text = nullptr;
    QCheckBox* m_gaps = nullptr;
    QLabel* m_status = nullptr;
    QPushButton* m_create = nullptr;
};

} // namespace kk
