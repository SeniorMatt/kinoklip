// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/dialogs/MediaTransferDialog.h"

#include "export/ProxyMedia.h"
#include "platform/FileDialogs.h"
#include "ui/common/DialogSizing.h"
#include "ui/dialogs/MediaSelectionWidget.h"

#include <QCheckBox>
#include <QComboBox>
#include <QCoreApplication>
#include <QDialogButtonBox>
#include <QDir>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QLocale>
#include <QPushButton>
#include <QRadioButton>
#include <QSpinBox>
#include <QVBoxLayout>

#include <algorithm>

namespace kk {

MediaTransferDialog::MediaTransferDialog(const QByteArray& json, const QString& baseDir,
    const QStringList& selected, QWidget* parent)
    : QDialog(parent)
    , m_json(json)
    , m_baseDir(baseDir)
    , m_selected(selected)
{
    const auto tr = [](const char* text) {
        return QCoreApplication::translate("MediaTransferDialog", text);
    };
    setWindowTitle(tr("Media Management"));
    auto* layout = new QVBoxLayout(this);

    m_project = new QRadioButton(tr("Entire Project"), this);
    m_timelines = new QRadioButton(tr("Timelines"), this);
    m_clips = new QRadioButton(
        tr("Selected Clips in the Media Pool (%1)").arg(m_selected.size()), this);
    m_project->setObjectName(QStringLiteral("manageProject"));
    m_timelines->setObjectName(QStringLiteral("manageTimelines"));
    m_clips->setObjectName(QStringLiteral("manageClips"));
    m_project->setChecked(true);
    m_clips->setEnabled(!m_selected.isEmpty());
    layout->addWidget(m_project);
    layout->addWidget(m_timelines);
    m_list = new QListWidget(this);
    m_list->setObjectName(QStringLiteral("manageTimelineList"));
    m_list->setMaximumHeight(110);
    m_list->setEnabled(false);
    const QJsonObject root = QJsonDocument::fromJson(json).object();
    for (const QJsonValue& v : root.value(QLatin1String("timelines")).toArray()) {
        const QJsonObject t = v.toObject();
        if (t.value(QLatin1String("compound")).toBool()
            || t.value(QLatin1String("multicam")).toBool())
            continue;
        auto* item = new QListWidgetItem(t.value(QLatin1String("name")).toString(), m_list);
        item->setData(Qt::UserRole, t.value(QLatin1String("uid")).toInteger());
        item->setCheckState(t.value(QLatin1String("uid")).toInteger()
                    == root.value(QLatin1String("activeTimeline")).toInteger()
                ? Qt::Checked
                : Qt::Unchecked);
    }
    layout->addWidget(m_list);
    layout->addWidget(m_clips);

    auto* form = new QFormLayout;
    m_action = new QComboBox(this);
    m_action->setObjectName(QStringLiteral("manageAction"));
    m_action->addItem(tr("Copy"), int(transfer::Action::Copy));
    m_action->addItem(tr("Move"), int(transfer::Action::Move));
    m_action->addItem(tr("Transcode"), int(transfer::Action::Transcode));
    form->addRow(tr("Action"), m_action);
    m_format = new QComboBox(this);
    m_format->setObjectName(QStringLiteral("manageFormat"));
    for (const IntermediateFormat& f : proxyFormats())
        m_format->addItem(f.name, f.id);
    m_format->setCurrentIndex(std::max(0, m_format->findData(QStringLiteral("prores_proxy"))));
    form->addRow(tr("Format"), m_format);
    layout->addLayout(form);

    m_selection = new MediaSelectionWidget(QStringLiteral("manage"), this);
    layout->addWidget(m_selection);
    m_relink = new QCheckBox(tr("Relink the Project to the New Files"), this);
    m_relink->setObjectName(QStringLiteral("manageRelink"));
    m_relink->setChecked(true);
    layout->addWidget(m_relink);

    auto* row = new QHBoxLayout;
    row->addWidget(new QLabel(tr("Folder"), this));
    m_folder = new QLineEdit(this);
    m_folder->setObjectName(QStringLiteral("manageFolder"));
    row->addWidget(m_folder, 1);
    auto* browse = new QPushButton(tr("Browse…"), this);
    row->addWidget(browse);
    layout->addLayout(row);
    m_size = new QLabel(this);
    m_size->setObjectName(QStringLiteral("manageSize"));
    m_size->setWordWrap(true);
    layout->addWidget(m_size);

    m_undo = new QLabel(tr("Moving cannot be undone: it clears the undo history."), this);
    m_undo->setObjectName(QStringLiteral("manageUndo"));
    m_undo->setWordWrap(true);
    layout->addWidget(m_undo);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Cancel, this);
    m_start = buttons->addButton(tr("Start"), QDialogButtonBox::AcceptRole);
    m_start->setObjectName(QStringLiteral("manageStart"));
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    layout->addWidget(buttons);

    connect(browse, &QPushButton::clicked, this, [this, tr] {
        const QString folder = platform::getExistingDirectory(
            this, tr("Media Management: Choose the Folder"), QStringLiteral("paths/lastMediaDir"));
        if (!folder.isEmpty())
            m_folder->setText(QDir::toNativeSeparators(folder));
    });
    connect(m_folder, &QLineEdit::textChanged, this, [this] {
        m_start->setEnabled(!m_folder->text().trimmed().isEmpty());
    });
    for (QAbstractButton* b : {static_cast<QAbstractButton*>(m_project),
             static_cast<QAbstractButton*>(m_timelines), static_cast<QAbstractButton*>(m_clips)})
        connect(b, &QAbstractButton::toggled, this, [this] { refresh(); });
    connect(m_list, &QListWidget::itemChanged, this, [this] { refresh(); });
    connect(m_action, &QComboBox::currentIndexChanged, this, [this] { refresh(); });
    connect(m_format, &QComboBox::currentIndexChanged, this, [this] { refresh(); });
    for (QCheckBox* box : m_selection->findChildren<QCheckBox*>())
        connect(box, &QCheckBox::toggled, this, [this] { refresh(); });
    for (QSpinBox* box : m_selection->findChildren<QSpinBox*>())
        connect(box, &QSpinBox::valueChanged, this, [this] { refresh(); });
    m_start->setEnabled(false);
    refresh();
    dialogsizing::fit(this);
}

transfer::Options MediaTransferDialog::options() const
{
    transfer::Options o;
    o.action = transfer::Action(m_action->currentData().toInt());
    o.selection = m_selection->options();
    if (m_timelines->isChecked()) {
        for (int i = 0; i < m_list->count(); ++i) {
            if (m_list->item(i)->checkState() == Qt::Checked)
                o.selection.timelines.append(
                    quint64(m_list->item(i)->data(Qt::UserRole).toLongLong()));
        }
        if (o.selection.timelines.isEmpty())
            o.selection.timelines.append(0); // nothing ticked: nothing, not everything
    } else if (m_clips->isChecked()) {
        o.selection.items = {m_selected.cbegin(), m_selected.cend()};
    }
    if (o.action == transfer::Action::Move)
        o.selection.trim = false;
    o.relink = m_relink->isChecked() || o.action == transfer::Action::Move;
    o.format = m_format->currentData().toString();
    o.folder = QDir::fromNativeSeparators(m_folder->text().trimmed());
    return o;
}

void MediaTransferDialog::refresh()
{
    const auto action = transfer::Action(m_action->currentData().toInt());
    const bool move = action == transfer::Action::Move;
    m_list->setEnabled(m_timelines->isChecked());
    m_format->setEnabled(action == transfer::Action::Transcode);
    m_relink->setEnabled(!move);
    m_undo->setVisible(move);
    if (move)
        m_relink->setChecked(true);
    // Trimming and moving would throw away the rest of the original.
    for (QWidget* w : m_selection->findChildren<QWidget*>()) {
        if (w->objectName() == QLatin1String("manageTrim"))
            w->setEnabled(!move);
    }
    const transfer::Plan plan = transfer::plan(m_json, m_baseDir, options());
    QString text = QCoreApplication::translate("MediaTransferDialog", "Before: %1. After: about %2.")
                       .arg(QLocale().formattedDataSize(plan.bytes),
                           QLocale().formattedDataSize(plan.bytesAfter));
    if (plan.offline > 0)
        text += QLatin1Char(' ')
            + QCoreApplication::translate("MediaTransferDialog", "Offline, left out: %1.")
                  .arg(plan.offline);
    m_size->setText(text);
}

} // namespace kk
