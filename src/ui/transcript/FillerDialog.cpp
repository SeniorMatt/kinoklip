// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/transcript/FillerDialog.h"

#include "ui/common/DialogSizing.h"

#include <QDialogButtonBox>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPushButton>
#include <QRegularExpression>
#include <QSettings>
#include <QVBoxLayout>

namespace kk {

namespace {
QString settingsKey(const QString& language)
{
    return QStringLiteral("transcript/fillers_")
        + (language.isEmpty() ? QStringLiteral("en") : language.left(3));
}
} // namespace

QStringList FillerDialog::fillers(const QString& language)
{
    const QSettings settings;
    const QString key = settingsKey(language);
    return settings.contains(key) ? settings.value(key).toStringList()
                                  : textedit::defaultFillers(language);
}

FillerDialog::FillerDialog(QVector<textedit::Token> tokens, Rational fps, const QString& language,
    QWidget* parent)
    : QDialog(parent)
    , m_tokens(std::move(tokens))
    , m_fps(fps)
    , m_language(language)
{
    setObjectName(QStringLiteral("FillerDialog"));
    setWindowTitle(tr("Remove Fillers"));
    auto* layout = new QVBoxLayout(this);
    layout->addWidget(new QLabel(tr("Filler words, separated by commas:")));
    m_words = new QLineEdit(fillers(language).join(QStringLiteral(", ")));
    m_words->setObjectName(QStringLiteral("FillerWords"));
    layout->addWidget(m_words);
    m_list = new QListWidget;
    m_list->setObjectName(QStringLiteral("FillerMatches"));
    m_list->setUniformItemSizes(true);
    layout->addWidget(m_list, 1);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Cancel);
    m_remove = buttons->addButton(tr("Remove"), QDialogButtonBox::AcceptRole);
    layout->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::accepted, this, &FillerDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &FillerDialog::reject);
    connect(m_words, &QLineEdit::textChanged, this, &FillerDialog::rematch);
    connect(m_list, &QListWidget::itemChanged, this,
        [this] { m_remove->setEnabled(!chosenRuns().isEmpty()); });
    rematch();
    dialogsizing::fit(this);
}

QStringList FillerDialog::entered() const
{
    QStringList out;
    for (const QString& part :
        m_words->text().split(QRegularExpression(QStringLiteral("[,;、]")), Qt::SkipEmptyParts))
        if (!part.trimmed().isEmpty())
            out.append(part.trimmed());
    return out;
}

void FillerDialog::rematch()
{
    m_runs = textedit::fillerRuns(m_tokens, entered());
    m_list->clear();
    for (const auto& [first, last] : std::as_const(m_runs)) {
        QStringList context;
        for (int i = std::max(0, first - 3); i <= std::min(last + 3, int(m_tokens.size()) - 1); ++i) {
            if (m_tokens[i].kind != textedit::Token::Kind::Word)
                continue;
            const QString& w = m_tokens[i].text;
            context.append(i >= first && i <= last ? QStringLiteral("[%1]").arg(w) : w);
        }
        const int seconds = int(m_tokens[first].start / m_fps.toDouble());
        auto* item = new QListWidgetItem(QStringLiteral("%1:%2  %3")
                .arg(seconds / 60, 2, 10, QLatin1Char('0'))
                .arg(seconds % 60, 2, 10, QLatin1Char('0'))
                .arg(context.join(QLatin1Char(' '))),
            m_list);
        item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
        item->setCheckState(Qt::Checked);
    }
    m_remove->setEnabled(!m_runs.isEmpty());
}

QVector<std::pair<int, int>> FillerDialog::chosenRuns() const
{
    QVector<std::pair<int, int>> out;
    for (int i = 0; i < m_list->count() && i < m_runs.size(); ++i)
        if (m_list->item(i)->checkState() == Qt::Checked)
            out.append(m_runs[i]);
    return out;
}

void FillerDialog::accept()
{
    QSettings().setValue(settingsKey(m_language), entered());
    QDialog::accept();
}

} // namespace kk
