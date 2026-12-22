// SPDX-License-Identifier: GPL-3.0-or-later
// FillerDialog — Remove Fillers of the Transcript panel: the list of filler words (editable, kept
// per language) and every place they were found, each with a tick box. Nothing is cut until the
// user presses Remove.
#pragma once

#include "core/Rational.h"
#include "core/TranscriptEdit.h"

#include <QDialog>

class QLineEdit;
class QListWidget;
class QPushButton;

namespace kk {

class FillerDialog : public QDialog
{
    Q_OBJECT
public:
    FillerDialog(QVector<textedit::Token> tokens, Rational fps, const QString& language,
        QWidget* parent = nullptr);

    /// The ticked matches (token index ranges).
    [[nodiscard]] QVector<std::pair<int, int>> chosenRuns() const;
    [[nodiscard]] QListWidget* matches() const { return m_list; }
    [[nodiscard]] QLineEdit* words() const { return m_words; }

    /// The stored list for @p language (the default one before the first change).
    [[nodiscard]] static QStringList fillers(const QString& language);

public slots:
    void accept() override;

private:
    void rematch();
    [[nodiscard]] QStringList entered() const;

    QVector<textedit::Token> m_tokens;
    QVector<std::pair<int, int>> m_runs;
    Rational m_fps;
    QString m_language;
    QLineEdit* m_words = nullptr;
    QListWidget* m_list = nullptr;
    QPushButton* m_remove = nullptr;
};

} // namespace kk
