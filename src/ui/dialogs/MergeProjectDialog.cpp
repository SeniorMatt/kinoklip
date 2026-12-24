// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/dialogs/MergeProjectDialog.h"

#include "platform/FileDialogs.h"

#include <QComboBox>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QTreeWidget>
#include <QVBoxLayout>

namespace kk {

namespace {
constexpr char kDirKey[] = "projectPage/mergeDir";
}

MergeProjectDialog::MergeProjectDialog(QByteArray mine, QString projectPath, QWidget* parent)
    : QDialog(parent)
    , m_mine(std::move(mine))
    , m_projectPath(std::move(projectPath))
{
    setObjectName(QStringLiteral("MergeProjectDialog"));
    setWindowTitle(tr("Merge Project Changes"));
    resize(760, 540);
    auto* layout = new QVBoxLayout(this);
    auto* intro = new QLabel(tr(
        "Brings another person's changes into the open project. Choose the version you both "
        "started from, and their project file."));
    intro->setWordWrap(true);
    layout->addWidget(intro);

    auto* form = new QFormLayout;
    auto field = [this, form](const QString& label, const QString& name, const QString& title) {
        auto* row = new QHBoxLayout;
        auto* edit = new QLineEdit;
        edit->setObjectName(name);
        auto* browse = new QPushButton(tr("Choose..."));
        row->addWidget(edit, 1);
        row->addWidget(browse);
        form->addRow(label, row);
        connect(browse, &QPushButton::clicked, this, [this, edit, title] {
            const QString file = platform::getOpenFileName(this, title,
                tr("Kinoklip projects (*.kkproj)"), QLatin1String(kDirKey));
            if (!file.isEmpty()) {
                edit->setText(file);
                load();
            }
        });
        connect(edit, &QLineEdit::editingFinished, this, &MergeProjectDialog::load);
        return edit;
    };
    m_baseFile = field(tr("Common start"), QStringLiteral("mergeBase"),
        tr("Merge: the Version You Both Started From"));
    m_theirsFile
        = field(tr("Their project"), QStringLiteral("mergeTheirs"), tr("Merge: Their Project"));
    layout->addLayout(form);

    m_message = new QLabel;
    m_message->setObjectName(QStringLiteral("mergeMessage"));
    m_message->setWordWrap(true);
    layout->addWidget(m_message);
    m_conflicts = new QTreeWidget;
    m_conflicts->setObjectName(QStringLiteral("mergeConflicts"));
    m_conflicts->setHeaderLabels({tr("Conflict"), tr("Mine"), tr("Theirs"), tr("Use")});
    m_conflicts->setRootIsDecorated(false);
    m_conflicts->header()->setStretchLastSection(false);
    m_conflicts->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    for (int i = 1; i < 4; ++i)
        m_conflicts->header()->setSectionResizeMode(i, QHeaderView::ResizeToContents);
    layout->addWidget(m_conflicts, 2);
    layout->addWidget(new QLabel(tr("Their changes")));
    m_changes = new QPlainTextEdit;
    m_changes->setObjectName(QStringLiteral("mergeChanges"));
    m_changes->setReadOnly(true);
    layout->addWidget(m_changes, 1);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Cancel);
    m_merge = buttons->addButton(tr("Merge"), QDialogButtonBox::AcceptRole);
    m_merge->setObjectName(QStringLiteral("mergeApply"));
    m_merge->setEnabled(false);
    layout->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
}

void MergeProjectDialog::setFiles(const QString& base, const QString& theirs)
{
    m_baseFile->setText(base);
    m_theirsFile->setText(theirs);
    load();
}

void MergeProjectDialog::load()
{
    m_base.clear();
    m_theirs.clear();
    m_choices.clear();
    m_result = {};
    QString error;
    if (!m_baseFile->text().isEmpty() && !m_theirsFile->text().isEmpty()) {
        m_base = merge::readDocument(m_baseFile->text(), m_projectPath, &error);
        if (!m_base.isEmpty())
            m_theirs = merge::readDocument(m_theirsFile->text(), m_projectPath, &error);
        if (!m_base.isEmpty() && !m_theirs.isEmpty()) {
            run();
            return;
        }
    }
    fill();
    m_message->setText(error);
}

void MergeProjectDialog::run()
{
    m_result = merge::merge(m_base, m_mine, m_theirs, m_choices);
    fill();
}

void MergeProjectDialog::choose(const QString& conflictId, bool theirs)
{
    m_choices.insert(conflictId, theirs);
    if (!m_theirs.isEmpty())
        run();
}

void MergeProjectDialog::fill()
{
    m_conflicts->clear();
    for (const merge::Conflict& c : std::as_const(m_result.conflicts)) {
        auto* item = new QTreeWidgetItem(m_conflicts, {c.where, c.mine, c.theirs});
        item->setToolTip(0, c.where);
        auto* use = new QComboBox;
        use->addItems({tr("Mine"), tr("Theirs")});
        use->setCurrentIndex(m_choices.value(c.id) ? 1 : 0);
        m_conflicts->setItemWidget(item, 3, use);
        // Queued: choosing fills the list again, which deletes this box.
        connect(
            use, &QComboBox::activated, this,
            [this, id = c.id](int i) { choose(id, i == 1); }, Qt::QueuedConnection);
    }
    m_changes->setPlainText(m_result.changes.join(QLatin1Char('\n')));
    const bool something = !m_result.changes.isEmpty() || !m_result.conflicts.isEmpty();
    if (!m_result.ok)
        m_message->setText(m_result.error);
    else if (!something)
        m_message->setText(tr("Their project has nothing that yours does not."));
    else if (m_result.conflicts.isEmpty())
        m_message->setText(tr("No conflicts."));
    else
        m_message->setText(tr("Choose a side for each conflict."));
    m_merge->setEnabled(m_result.ok && something);
}

} // namespace kk
