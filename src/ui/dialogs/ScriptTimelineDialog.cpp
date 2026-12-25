// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/dialogs/ScriptTimelineDialog.h"

#include "core/MediaPool.h"
#include "core/Project.h"
#include "core/ScriptMatch.h"
#include "core/Timeline.h"
#include "platform/FileDialogs.h"
#include "ui/common/DialogSizing.h"

#include <QCheckBox>
#include <QDialogButtonBox>
#include <QFile>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QVBoxLayout>

namespace kk {

namespace {

/// The transcript of an item that still fits its file (its first audio stream that has one).
const MediaTranscript* usableTranscript(const MediaItem& item)
{
    const qint64 modified = MediaPool::modifiedMsOf(item.path);
    for (const MediaTranscript& t : item.transcripts) {
        if (!t.words.isEmpty() && !transcripts::isStale(t, modified, item.info.durationUs))
            return &t;
    }
    return nullptr;
}

} // namespace

ScriptTimelineDialog::ScriptTimelineDialog(
    Project* project, const QStringList& mediaIds, QWidget* parent)
    : QDialog(parent)
    , m_project(project)
{
    setObjectName(QStringLiteral("ScriptTimelineDialog"));
    setWindowTitle(tr("New Timeline from Script"));
    for (const QString& id : mediaIds) {
        const MediaItem* item = project->mediaPool()->item(id);
        if (!item || item->isTimeline() || !item->info.hasAudio)
            continue;
        m_mediaIds.append(id);
        if (!usableTranscript(*item))
            m_untranscribed.append(id);
    }

    auto* open = new QPushButton(tr("Open Script File…"));
    open->setObjectName(QStringLiteral("ScriptOpen"));
    connect(open, &QPushButton::clicked, this, [this] {
        const QString path = platform::getOpenFileName(this, tr("Open Script File"), {},
            tr("Scripts (*.txt *.fountain *.srt);;All files (*)"), QStringLiteral("scripts"));
        if (!path.isEmpty() && !loadScript(path))
            m_status->setText(tr("The file could not be read."));
    });
    auto* openRow = new QHBoxLayout;
    openRow->addWidget(new QLabel(tr("Script (one sentence after another):")), 1);
    openRow->addWidget(open);

    m_text = new QPlainTextEdit;
    m_text->setObjectName(QStringLiteral("ScriptText"));
    m_text->setPlaceholderText(tr("Paste or type the script here, or open a file."));
    m_text->setMinimumHeight(220);
    m_text->setTabChangesFocus(true);

    m_name = new QLineEdit(tr("Script Timeline"));
    m_name->setObjectName(QStringLiteral("ScriptTimelineName"));
    m_gaps = new QCheckBox(tr("Leave a gap for lines that are not said"));
    m_gaps->setObjectName(QStringLiteral("ScriptGaps"));
    m_gaps->setChecked(true);
    auto* form = new QFormLayout;
    form->addRow(tr("Timeline name:"), m_name);
    form->addRow(m_gaps);

    m_status = new QLabel;
    m_status->setObjectName(QStringLiteral("ScriptStatus"));
    m_status->setWordWrap(true);
    if (m_mediaIds.isEmpty()) {
        m_status->setText(tr("Select clips with sound in the Media Pool first."));
    } else if (!m_untranscribed.isEmpty()) {
        m_status->setText(tr("Not transcribed yet: %1 of %2 selected clips. Their words are only "
                             "found after transcribing.")
                .arg(m_untranscribed.size())
                .arg(m_mediaIds.size()));
    } else {
        m_status->setText(tr("The best take of every line goes on track 1, other takes above it, "
                             "disabled."));
    }

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Cancel);
    m_create = buttons->addButton(tr("Create"), QDialogButtonBox::AcceptRole);
    m_create->setObjectName(QStringLiteral("ScriptCreate"));
    if (!m_untranscribed.isEmpty()) {
        auto* transcribe = buttons->addButton(tr("Transcribe"), QDialogButtonBox::ActionRole);
        transcribe->setObjectName(QStringLiteral("ScriptTranscribe"));
        connect(transcribe, &QPushButton::clicked, this, [this] {
            emit transcribeRequested(m_untranscribed);
            reject();
        });
    }
    connect(buttons, &QDialogButtonBox::accepted, this, [this] {
        if (create() != 0)
            accept();
    });
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    connect(m_text, &QPlainTextEdit::textChanged, this, &ScriptTimelineDialog::updateButtons);

    auto* layout = new QVBoxLayout(this);
    layout->addLayout(openRow);
    layout->addWidget(m_text, 1);
    layout->addLayout(form);
    layout->addWidget(m_status);
    layout->addWidget(buttons);
    updateButtons();
    dialogsizing::fit(this, QSize(560, 520));
}

void ScriptTimelineDialog::updateButtons()
{
    m_create->setEnabled(m_untranscribed.size() < m_mediaIds.size()
        && !m_text->toPlainText().trimmed().isEmpty());
}

bool ScriptTimelineDialog::loadScript(const QString& path)
{
    QFile file(path);
    // A script is small; anything larger was picked by mistake.
    if (!file.open(QIODevice::ReadOnly) || file.size() > 4 * 1024 * 1024)
        return false;
    m_suffix = QFileInfo(path).suffix().toLower();
    m_text->setPlainText(script::decodeScript(file.readAll()));
    m_name->setText(QFileInfo(path).completeBaseName());
    return true;
}

quint64 ScriptTimelineDialog::create()
{
    QVector<script::Source> sources;
    for (const QString& id : std::as_const(m_mediaIds)) {
        const MediaItem* item = m_project->mediaPool()->item(id);
        const MediaTranscript* t = item ? usableTranscript(*item) : nullptr;
        if (!t)
            continue;
        sources.append({id, item->name, t->audioStream,
            item->info.hasVideo && !item->info.isStillImage, true, item->info.durationUs, t->words});
    }
    const QStringList lines = script::parseScript(m_text->toPlainText(), m_suffix);
    const auto takes = script::matchTakes(lines, sources);
    const auto found = std::count_if(
        takes.cbegin(), takes.cend(), [](const auto& list) { return !list.isEmpty(); });
    if (found == 0) {
        m_status->setText(tr("No line of the script is said in these clips."));
        return 0;
    }
    const TimelineData& current = m_project->timeline()->data();
    script::BuildOptions options;
    options.name = m_name->text().trimmed().isEmpty() ? tr("Script Timeline")
                                                      : m_name->text().trimmed();
    options.fps = current.fps;
    options.width = current.width;
    options.height = current.height;
    options.gaps = m_gaps->isChecked();
    options.missingName = tr("Missing line");
    const quint64 uid
        = m_project->importTimeline(script::buildTimeline(lines, takes, sources, options));
    if (uid != 0)
        m_project->setActiveTimeline(uid);
    return uid;
}

} // namespace kk
