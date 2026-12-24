// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/audio/AdrPanel.h"

#include "core/MediaPool.h"
#include "core/Project.h"
#include "core/Timeline.h"
#include "ui/audio/VoiceOverController.h"
#include "ui/common/AppContext.h"
#include "ui/common/TimecodeFormat.h"

#include <QCheckBox>
#include <QComboBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QPushButton>
#include <QSettings>
#include <QSpinBox>
#include <QTableWidget>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

namespace kk {

namespace {
enum Column {
    In,
    Out,
    Character,
    Line,
    Takes,
    ColumnCount
};
}

AdrPanel::AdrPanel(AppContext& ctx, QWidget* parent)
    : QDialog(parent, Qt::Tool)
    , m_ctx(ctx)
{
    setObjectName(QStringLiteral("AdrPanel"));
    setWindowTitle(tr("ADR Cues"));
    resize(620, 340);
    auto* layout = new QVBoxLayout(this);
    m_table = new QTableWidget(0, ColumnCount);
    m_table->setObjectName(QStringLiteral("AdrCues"));
    m_table->setHorizontalHeaderLabels(
        {tr("In"), tr("Out"), tr("Character"), tr("Line"), tr("Takes")});
    m_table->horizontalHeader()->setSectionResizeMode(Line, QHeaderView::Stretch);
    m_table->verticalHeader()->hide();
    m_table->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_table->setSelectionMode(QAbstractItemView::SingleSelection);
    m_table->setToolTip(tr("The lines to record again. Double-click a timecode, a character or a "
                           "line to change it."));
    layout->addWidget(m_table, 1);

    auto button = [](QHBoxLayout* row, const char* name, const QString& text, const QString& tip) {
        auto* b = new QPushButton(text);
        b->setToolTip(tip);
        b->setObjectName(QLatin1String(name));
        b->setAutoDefault(false);
        row->addWidget(b);
        return b;
    };
    auto* row = new QHBoxLayout;
    layout->addLayout(row);
    connect(button(row, "AdrAdd", tr("Add Cue"),
                tr("Adds a cue from the in and out marks, or three seconds from the playhead.")), &QPushButton::clicked, this, &AdrPanel::addCue);
    connect(button(row, "AdrRemove", tr("Remove Cue"),
                tr("Removes the selected cue. Its recordings stay in the Media Pool.")), &QPushButton::clicked, this,
        &AdrPanel::removeCue);
    row->addStretch(1);
    row->addWidget(new QLabel(tr("Take")));
    m_takes = new QComboBox;
    m_takes->setObjectName(QStringLiteral("AdrTakes"));
    m_takes->setMinimumContentsLength(16);
    m_takes->setToolTip(tr("The recordings of the selected cue. The chosen one is on the "
                           "timeline."));
    row->addWidget(m_takes);

    auto* recordRow = new QHBoxLayout;
    layout->addLayout(recordRow);
    recordRow->addWidget(new QLabel(tr("Pre-roll")));
    m_preRoll = new QSpinBox;
    m_preRoll->setRange(0, 20);
    m_preRoll->setSuffix(tr(" s"));
    m_preRoll->setValue(QSettings().value(QStringLiteral("adr/preRollSeconds"), 4).toInt());
    m_preRoll->setToolTip(tr("How long the timeline plays before the cue."));
    recordRow->addWidget(m_preRoll);
    m_beeps = new QCheckBox(tr("Count-in beeps"));
    m_beeps->setChecked(QSettings().value(QStringLiteral("adr/beeps"), true).toBool());
    m_beeps->setToolTip(tr("Three beeps, one second apart, before the cue."));
    recordRow->addWidget(m_beeps);
    recordRow->addStretch(1);
    m_record = button(recordRow, "AdrRecord", tr("Record Cue"),
        tr("Plays the pre-roll, counts in and records the selected cue on the armed track."));

    m_status = new QLabel(tr("Arm an audio track (R), select a cue and press Record Cue. Use "
                             "headphones: the beeps and the old line must not reach the "
                             "microphone."));
    m_status->setWordWrap(true);
    layout->addWidget(m_status);

    connect(m_preRoll, &QSpinBox::valueChanged, this,
        [](int v) { QSettings().setValue(QStringLiteral("adr/preRollSeconds"), v); });
    connect(m_beeps, &QCheckBox::toggled, this,
        [](bool on) { QSettings().setValue(QStringLiteral("adr/beeps"), on); });
    connect(m_table, &QTableWidget::itemChanged, this, &AdrPanel::edited);
    connect(m_table, &QTableWidget::itemSelectionChanged, this, &AdrPanel::refreshTakes);
    // Queued: an edit made from the table's own signal must not rebuild the table under it.
    connect(ctx.project->timeline(), &Timeline::changed, this, &AdrPanel::reload,
        Qt::QueuedConnection);
    connect(ctx.project, &Project::activeTimelineChanged, this, &AdrPanel::reload,
        Qt::QueuedConnection);
    if (VoiceOverController* vo = ctx.voiceOver) {
        connect(vo, &VoiceOverController::message, this,
            [this](const QString& text) { m_status->setText(text); });
        connect(vo, &VoiceOverController::stateChanged, this, [this, vo] {
            m_record->setText(vo->state() == VoiceOverController::State::Idle ? tr("Record Cue")
                                                                              : tr("Stop"));
        });
        connect(m_record, &QPushButton::clicked, this, [this, vo] {
            if (vo->state() != VoiceOverController::State::Idle)
                vo->stopRecording();
            else if (selectedCue())
                vo->recordCue(selectedCue());
        });
        connect(m_takes, &QComboBox::activated, this,
            [this, vo](int index) { vo->chooseTake(selectedCue(), index); });
    }
    reload();
}

quint64 AdrPanel::selectedCue() const
{
    const int row = m_table->currentRow();
    const QTableWidgetItem* item = row >= 0 ? m_table->item(row, In) : nullptr;
    return item ? item->data(Qt::UserRole).toULongLong() : 0;
}

void AdrPanel::addCue()
{
    Project* project = m_ctx.project;
    const TimelineData& data = project->timeline()->data();
    AdrCue cue;
    cue.in = data.markIn >= 0 ? data.markIn : project->timeline()->playhead();
    cue.out = data.markOut > cue.in ? data.markOut
                                    : cue.in + std::llround(3 * data.fps.toDouble());
    if (!data.adrCues.empty())
        cue.character = data.adrCues.back().character;
    project->beginEdit(tr("Add Cue"));
    TimelineData& edit = project->timeline()->mutableData();
    cue.id = edit.allocateId();
    edit.adrCues.push_back(cue);
    project->endEdit();
    reload();
    m_table->selectRow(m_table->rowCount() - 1);
}

void AdrPanel::removeCue()
{
    const quint64 id = selectedCue();
    if (!id)
        return;
    m_ctx.project->beginEdit(tr("Remove Cue"));
    auto& cues = m_ctx.project->timeline()->mutableData().adrCues;
    cues.erase(
        std::remove_if(cues.begin(), cues.end(), [id](const AdrCue& c) { return c.id == id; }),
        cues.end());
    m_ctx.project->endEdit();
    reload();
}

void AdrPanel::reload()
{
    const quint64 selected = selectedCue();
    m_loading = true;
    const TimelineData& data = m_ctx.project->timeline()->data();
    m_table->setRowCount(int(data.adrCues.size()));
    int current = -1;
    for (int row = 0; row < int(data.adrCues.size()); ++row) {
        const AdrCue& cue = data.adrCues[size_t(row)];
        const QString cells[ColumnCount]
            = {timecode::formatRecord(cue.in, data), timecode::formatRecord(cue.out, data),
                cue.character, cue.text, QString::number(cue.takes.size())};
        for (int column = 0; column < ColumnCount; ++column) {
            auto* item = new QTableWidgetItem(cells[column]);
            if (column == Takes)
                item->setFlags(item->flags() & ~Qt::ItemIsEditable);
            item->setData(Qt::UserRole, qulonglong(cue.id));
            m_table->setItem(row, column, item);
        }
        if (cue.id == selected)
            current = row;
    }
    if (current >= 0)
        m_table->selectRow(current);
    m_loading = false;
    refreshTakes();
}

void AdrPanel::edited(QTableWidgetItem* item)
{
    if (m_loading)
        return;
    const quint64 id = item->data(Qt::UserRole).toULongLong();
    const int column = item->column();
    const QString text = item->text();
    const TimelineData& data = m_ctx.project->timeline()->data();
    int64_t frame = -1;
    if (column == In || column == Out) {
        if (const auto typed = timecode::parse(text, data.fps))
            frame = timecode::recordToFrame(*typed, data);
    }
    m_ctx.project->beginEdit(tr("Edit Cue"));
    for (AdrCue& cue : m_ctx.project->timeline()->mutableData().adrCues) {
        if (cue.id != id)
            continue;
        if (column == Character)
            cue.character = text;
        else if (column == Line)
            cue.text = text;
        else if (column == In && frame >= 0 && frame < cue.out)
            cue.in = frame;
        else if (column == Out && frame > cue.in)
            cue.out = frame;
    }
    m_ctx.project->endEdit();
    QMetaObject::invokeMethod(this, &AdrPanel::reload, Qt::QueuedConnection);
}

void AdrPanel::refreshTakes()
{
    if (m_loading)
        return;
    m_takes->clear();
    const quint64 id = selectedCue();
    for (const AdrCue& cue : m_ctx.project->timeline()->data().adrCues) {
        if (cue.id != id)
            continue;
        for (const AdrTake& take : cue.takes) {
            const MediaItem* media = m_ctx.project->mediaPool()->item(take.mediaId);
            m_takes->addItem(media ? media->name : tr("(missing)"));
        }
        m_takes->setCurrentIndex(cue.chosen);
    }
    m_takes->setEnabled(m_takes->count() > 0);
}

void openAdrPanel(AppContext& ctx, QWidget* window)
{
    auto* panel = window->findChild<AdrPanel*>();
    if (!panel)
        panel = new AdrPanel(ctx, window);
    panel->show();
    panel->raise();
    panel->activateWindow();
}

} // namespace kk
