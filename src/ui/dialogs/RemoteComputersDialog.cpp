// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/dialogs/RemoteComputersDialog.h"

#include <QDialogButtonBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPushButton>
#include <QTimer>
#include <QVBoxLayout>

namespace kk {

RemoteComputersDialog::RemoteComputersDialog(QWidget* parent)
    : QDialog(parent)
    , m_list(remote::computers())
{
    setObjectName(QStringLiteral("RemoteComputersDialog"));
    setWindowTitle(tr("Computers for Rendering"));
    resize(680, 420);
    auto* layout = new QVBoxLayout(this);
    auto* intro = new QLabel(tr(
        "Jobs can render on a computer of yours that you can reach with SSH without typing a "
        "password (a key or an SSH agent), with Kinoklip installed. Connect to it once in a "
        "terminal first, so SSH knows it."));
    intro->setWordWrap(true);
    layout->addWidget(intro);

    auto* row = new QHBoxLayout;
    auto* left = new QVBoxLayout;
    m_names = new QListWidget;
    m_names->setObjectName(QStringLiteral("remoteList"));
    m_names->setFixedWidth(180);
    left->addWidget(m_names);
    auto* leftButtons = new QHBoxLayout;
    auto* add = new QPushButton(tr("Add"));
    add->setObjectName(QStringLiteral("remoteAdd"));
    m_remove = new QPushButton(tr("Remove"));
    leftButtons->addWidget(add);
    leftButtons->addWidget(m_remove);
    left->addLayout(leftButtons);
    row->addLayout(left);

    auto* form = new QFormLayout;
    const QStringList labels {tr("Name"), tr("Host"), tr("Kinoklip there"), tr("Work folder there"),
        tr("Shared folder here"), tr("Shared folder there")};
    const QStringList hints {tr("Tower"), tr("A host of your SSH config, or user@address"),
        QStringLiteral("kinoklip"), QStringLiteral("kinoklip-remote"),
        tr("Optional: a folder both computers see"), tr("The same folder as that computer sees it")};
    const QStringList names {QStringLiteral("remoteName"), QStringLiteral("remoteHost"),
        QStringLiteral("remoteProgram"), QStringLiteral("remoteFolder"),
        QStringLiteral("remoteSharedHere"), QStringLiteral("remoteSharedThere")};
    for (int i = 0; i < labels.size(); ++i) {
        auto* edit = new QLineEdit;
        edit->setObjectName(names.at(i));
        edit->setPlaceholderText(hints.at(i));
        form->addRow(labels.at(i), edit);
        m_fields << edit;
    }
    m_test = new QPushButton(tr("Test Connection"));
    form->addRow(QString(), m_test);
    m_message = new QLabel;
    m_message->setObjectName(QStringLiteral("remoteMessage"));
    m_message->setWordWrap(true);
    m_message->setTextInteractionFlags(Qt::TextSelectableByMouse);
    form->addRow(m_message);
    row->addLayout(form, 1);
    layout->addLayout(row, 1);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    layout->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::accepted, this, &RemoteComputersDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);

    for (const remote::Computer& c : std::as_const(m_list))
        m_names->addItem(c.name);
    connect(m_names, &QListWidget::currentRowChanged, this, [this](int r) {
        storeCurrent();
        m_current = r;
        showCurrent();
    });
    connect(add, &QPushButton::clicked, this, [this] {
        remote::Computer c;
        c.name = tr("Computer %1").arg(m_list.size() + 1);
        m_list << c;
        m_names->addItem(c.name);
        m_names->setCurrentRow(int(m_list.size()) - 1);
    });
    connect(m_remove, &QPushButton::clicked, this, [this] {
        const int r = m_current;
        if (r < 0)
            return;
        m_current = -1; // nothing to store into the removed entry
        m_list.removeAt(r);
        delete m_names->takeItem(r);
        m_current = m_names->currentRow();
        showCurrent();
    });
    connect(m_test, &QPushButton::clicked, this, &RemoteComputersDialog::test);
    m_poll = new QTimer(this);
    m_poll->setInterval(100);
    connect(m_poll, &QTimer::timeout, this, [this] {
        if (m_checking.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
            return;
        m_poll->stop();
        m_message->setText(m_checking.get());
        m_test->setEnabled(m_current >= 0);
    });
    if (!m_list.isEmpty())
        m_names->setCurrentRow(0);
    else
        showCurrent();
}

RemoteComputersDialog::~RemoteComputersDialog()
{
    if (m_checking.valid())
        m_checking.wait(); // ends by itself: ssh has a connect timeout
}

void RemoteComputersDialog::showCurrent()
{
    const bool some = m_current >= 0 && m_current < m_list.size();
    const remote::Computer c = some ? m_list.at(m_current) : remote::Computer {};
    const QStringList values {c.name, c.host, c.program, c.folder, c.sharedHere, c.sharedThere};
    for (int i = 0; i < m_fields.size(); ++i) {
        m_fields.at(i)->setText(some ? values.at(i) : QString());
        m_fields.at(i)->setEnabled(some);
    }
    m_remove->setEnabled(some);
    m_test->setEnabled(some && !m_checking.valid());
}

void RemoteComputersDialog::storeCurrent()
{
    if (m_current < 0 || m_current >= m_list.size())
        return;
    remote::Computer& c = m_list[m_current];
    c.name = m_fields.at(0)->text().trimmed();
    c.host = m_fields.at(1)->text().trimmed();
    c.program = m_fields.at(2)->text().trimmed();
    c.folder = m_fields.at(3)->text().trimmed();
    c.sharedHere = m_fields.at(4)->text().trimmed();
    c.sharedThere = m_fields.at(5)->text().trimmed();
    m_names->item(m_current)->setText(c.name);
}

void RemoteComputersDialog::test()
{
    storeCurrent();
    if (m_current < 0 || m_checking.valid())
        return;
    remote::Task task;
    task.computer = m_list.at(m_current);
    m_test->setEnabled(false);
    m_message->setText(tr("Connecting..."));
    m_checking = std::async(std::launch::async, [task] {
        QString version;
        const QString problem = remote::check(task, &version);
        return problem.isEmpty() ? tr("It works: Kinoklip %1 is there.").arg(version) : problem;
    });
    m_poll->start();
}

bool RemoteComputersDialog::save()
{
    storeCurrent();
    QStringList names;
    for (const remote::Computer& c : std::as_const(m_list)) {
        QString problem = c.problem();
        if (problem.isEmpty() && names.contains(c.name))
            problem = tr("Two computers have the same name.");
        if (!problem.isEmpty()) {
            m_message->setText(QStringLiteral("%1: %2").arg(c.name, problem));
            return false;
        }
        names << c.name;
    }
    remote::setComputers(m_list);
    return true;
}

void RemoteComputersDialog::accept()
{
    if (save())
        QDialog::accept();
}

} // namespace kk
