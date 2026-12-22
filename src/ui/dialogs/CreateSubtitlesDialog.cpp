// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/dialogs/CreateSubtitlesDialog.h"

#include "core/MediaPool.h"
#include "core/Project.h"
#include "core/Timeline.h"
#include "render/AudioNormalize.h"
#include "render/RenderTypes.h"
#include "transcribe/ApplySubtitles.h"
#include "transcribe/WhisperModels.h"
#include "ui/common/DialogSizing.h"
#include "ui/dialogs/AiModelDialog.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QLabel>
#include <QListWidget>
#include <QProgressBar>
#include <QPushButton>
#include <QSpinBox>
#include <QVBoxLayout>

namespace kk {

CreateSubtitlesDialog::CreateSubtitlesDialog(
    Project* project, QWidget* parent, transcribe::BackendFactory factory)
    : QDialog(parent)
    , m_project(project)
    , m_factory(std::move(factory))
{
    setObjectName(QStringLiteral("CreateSubtitlesDialog"));
    setWindowTitle(tr("Create Subtitles from Audio"));
    const TimelineData& data = project->timeline()->data();

    m_language = new QComboBox;
    m_language->setObjectName(QStringLiteral("SubtitleLanguage"));
    m_language->setToolTip(tr("The language that is spoken. Auto-detect listens to the start "
                              "and picks it; naming the language is more reliable."));
    for (const auto& l : transcribe::whisperLanguages())
        m_language->addItem(l.name, l.code);

    m_model = new QComboBox;
    m_model->setObjectName(QStringLiteral("SubtitleModel"));
    m_model->setToolTip(tr("Larger speech models are more accurate and slower. A model is "
                           "downloaded once, when you first use it."));
    for (const auto& m : transcribe::whisperModels())
        m_model->addItem(m.name.section(QStringLiteral(": "), -1), m.id); // the row says "Speech model"
    m_model->setCurrentIndex(m_model->findData(transcribe::defaultWhisperModel().id));

    m_maxChars = new QSpinBox;
    m_maxChars->setObjectName(QStringLiteral("SubtitleMaxChars"));
    m_maxChars->setRange(10, 80);
    m_maxChars->setValue(42);
    m_maxChars->setToolTip(tr("The most characters one line of a subtitle may have."));

    m_lines = new QComboBox;
    m_lines->setObjectName(QStringLiteral("SubtitleLines"));
    m_lines->addItem(tr("Single line"), 1);
    m_lines->addItem(tr("Double line"), 2);
    m_lines->setCurrentIndex(1);

    m_gap = new QSpinBox;
    m_gap->setObjectName(QStringLiteral("SubtitleGap"));
    m_gap->setRange(0, 60);
    m_gap->setSuffix(tr(" frames"));
    m_gap->setToolTip(tr("Empty frames kept between two subtitles."));

    m_source = new QComboBox;
    m_source->setObjectName(QStringLiteral("SubtitleSource"));
    m_source->addItem(tr("Whole timeline"), false);
    m_source->addItem(tr("In to Out range"), true);
    const bool hasRange = data.markIn >= 0 || data.markOut >= 0;
    if (hasRange)
        m_source->setCurrentIndex(1);
    else
        m_source->model()->setData(m_source->model()->index(1, 0), 0, Qt::UserRole - 1); // disabled

    m_tracks = new QListWidget;
    m_tracks->setObjectName(QStringLiteral("SubtitleAudioTracks"));
    for (size_t i = 0; i < data.audioTracks.size(); ++i) {
        auto* item = new QListWidgetItem(trackDisplayName(data.audioTracks[i], int(i)), m_tracks);
        item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
        item->setCheckState(Qt::Checked);
    }
    m_tracks->setMaximumHeight(qMax(60, 24 * qMin(int(data.audioTracks.size()), 4) + 8));
    m_tracksLabel = new QLabel(tr("Audio tracks:"));
    m_tracks->setVisible(data.audioTracks.size() > 1);
    m_tracksLabel->setVisible(data.audioTracks.size() > 1);

    m_note = new QLabel(tr("The speech is recognised on this computer. No audio is sent "
                           "anywhere. This is an optional AI tool."));
    m_note->setObjectName(QStringLiteral("SubtitleNote"));
    m_note->setWordWrap(true);

    auto* form = new QFormLayout;
    form->addRow(tr("Language:"), m_language);
    form->addRow(tr("Speech model:"), m_model);
    form->addRow(tr("Characters per line:"), m_maxChars);
    form->addRow(tr("Lines:"), m_lines);
    form->addRow(tr("Gap between subtitles:"), m_gap);
    form->addRow(tr("Listen to:"), m_source);
    form->addRow(m_tracksLabel, m_tracks);
    m_options = new QWidget;
    auto* optionsLayout = new QVBoxLayout(m_options);
    optionsLayout->setContentsMargins(0, 0, 0, 0);
    optionsLayout->addLayout(form);
    optionsLayout->addWidget(m_note);

    m_status = new QLabel;
    m_status->setObjectName(QStringLiteral("SubtitleStatus"));
    m_status->setWordWrap(true);
    m_progress = new QProgressBar;
    m_progress->setObjectName(QStringLiteral("SubtitleProgress"));
    m_progress->setRange(0, 1000);
    m_progress->setVisible(false);

    m_buttons = new QDialogButtonBox(QDialogButtonBox::Cancel);
    m_create = m_buttons->addButton(tr("Create"), QDialogButtonBox::AcceptRole);
    m_create->setObjectName(QStringLiteral("SubtitleCreate"));
    connect(m_buttons, &QDialogButtonBox::accepted, this, &CreateSubtitlesDialog::start);
    connect(m_buttons, &QDialogButtonBox::rejected, this, &CreateSubtitlesDialog::reject);

    auto* layout = new QVBoxLayout(this);
    layout->addWidget(m_options);
    layout->addWidget(m_status);
    layout->addWidget(m_progress);
    layout->addWidget(m_buttons);

    if (!m_factory && !transcribe::whisperAvailable()) {
        m_create->setEnabled(false);
        m_status->setText(transcribe::whisperUnavailableReason());
    }
    connect(&m_service, &transcribe::TranscribeService::progress, this,
        [this](double f) { m_progress->setValue(int(f * 1000)); });
    connect(&m_service, &transcribe::TranscribeService::finished, this,
        &CreateSubtitlesDialog::onFinished);
    refreshModelTexts();
    dialogsizing::fit(this);
}

CreateSubtitlesDialog::~CreateSubtitlesDialog()
{
    m_service.cancel();
}

void CreateSubtitlesDialog::refreshModelTexts()
{
    for (int i = 0; i < m_model->count(); ++i) {
        const auto* m = transcribe::whisperModelById(m_model->itemData(i).toString());
        if (!m)
            continue;
        const QString state = matting::isInstalled(*m) ? tr("installed")
                                                       : tr("download %1").arg(matting::sizeText(m->sizeBytes));
        m_model->setItemText(i, tr("%1 (%2)").arg(m->name.section(QStringLiteral(": "), -1), state));
    }
}

void CreateSubtitlesDialog::setLanguage(const QString& code)
{
    const int i = m_language->findData(code);
    if (i >= 0)
        m_language->setCurrentIndex(i);
}
QString CreateSubtitlesDialog::language() const { return m_language->currentData().toString(); }
void CreateSubtitlesDialog::setModelId(const QString& id)
{
    const int i = m_model->findData(id);
    if (i >= 0)
        m_model->setCurrentIndex(i);
}
QString CreateSubtitlesDialog::modelId() const { return m_model->currentData().toString(); }
void CreateSubtitlesDialog::setMaxChars(int chars) { m_maxChars->setValue(chars); }
int CreateSubtitlesDialog::maxChars() const { return m_maxChars->value(); }
void CreateSubtitlesDialog::setLines(int lines)
{
    m_lines->setCurrentIndex(m_lines->findData(lines >= 2 ? 2 : 1));
}
int CreateSubtitlesDialog::lines() const { return m_lines->currentData().toInt(); }
void CreateSubtitlesDialog::setGapFrames(int frames) { m_gap->setValue(frames); }
int CreateSubtitlesDialog::gapFrames() const { return m_gap->value(); }
void CreateSubtitlesDialog::setUseInOut(bool on) { m_source->setCurrentIndex(on ? 1 : 0); }
bool CreateSubtitlesDialog::useInOut() const { return m_source->currentData().toBool(); }
void CreateSubtitlesDialog::setAudioTrackChecked(int index, bool checked)
{
    if (auto* item = m_tracks->item(index))
        item->setCheckState(checked ? Qt::Checked : Qt::Unchecked);
}
int CreateSubtitlesDialog::audioTrackCount() const { return m_tracks->count(); }
bool CreateSubtitlesDialog::isRunning() const { return m_service.running(); }
QString CreateSubtitlesDialog::statusText() const { return m_status->text(); }
QString CreateSubtitlesDialog::modelText() const { return m_model->currentText(); }

void CreateSubtitlesDialog::setRunning(bool running)
{
    m_options->setEnabled(!running);
    m_create->setEnabled(!running && (m_factory || transcribe::whisperAvailable()));
    m_progress->setVisible(running);
    if (running)
        m_progress->setValue(0);
}

void CreateSubtitlesDialog::start()
{
    if (m_service.running())
        return;
    const TimelineData& data = m_project->timeline()->data();
    transcribe::Request req;
    req.timeline = data;
    req.media = makeMediaPathMap(m_project->mediaPool()->state());
    const auto whole = std::pair<int64_t, int64_t> {0, data.duration()};
    const auto range = useInOut() ? audionorm::mixRange(data) : whole;
    req.firstFrame = range.first;
    req.endFrame = range.second;
    if (req.endFrame <= req.firstFrame) {
        m_status->setText(tr("There is nothing to listen to: the timeline range is empty."));
        return;
    }
    if (m_tracks->count() > 1) {
        bool all = true;
        for (int i = 0; i < m_tracks->count(); ++i) {
            if (m_tracks->item(i)->checkState() == Qt::Checked)
                req.audioTracks.insert(i);
            else
                all = false;
        }
        if (req.audioTracks.isEmpty()) {
            m_status->setText(tr("Choose at least one audio track."));
            return;
        }
        if (all)
            req.audioTracks.clear();
    }
    req.options.language = language();
    req.factory = m_factory;
    if (!m_factory) {
        const auto* model = transcribe::whisperModelById(modelId());
        if (!model)
            return;
        const matting::ModelInfo& vad = transcribe::whisperVadModel();
        if ((!matting::isInstalled(*model) || !matting::isInstalled(vad))
            && !ModelDownloadDialog::run(this, *model, &vad)) {
            m_status->setText(tr("The speech model is needed and was not downloaded."));
            refreshModelTexts();
            return;
        }
        refreshModelTexts();
        req.options.modelPath = matting::modelPath(*model);
        req.options.vadModelPath = matting::modelPath(vad);
    }
    m_layout = {};
    m_layout.maxCharsPerLine = maxChars();
    m_layout.maxLines = lines();
    m_layout.gapFrames = gapFrames();
    m_firstFrame = req.firstFrame;
    m_status->setText(tr("Listening to the audio. This can take a while..."));
    setRunning(true);
    m_service.start(std::move(req));
}

void CreateSubtitlesDialog::onFinished(const transcribe::Result& result)
{
    setRunning(false);
    if (result.cancelled) {
        m_status->setText(tr("Cancelled."));
        if (m_closeAfterCancel)
            QDialog::reject();
        return;
    }
    if (!result.ok) {
        m_status->setText(result.error == QLatin1String("no audible audio")
                ? tr("There is no sound in this range, so there is nothing to write down.")
                : tr("Could not create subtitles: %1").arg(result.error));
        return;
    }
    m_firstCaption = transcribe::addSubtitleTrackFromTranscript(
        m_project, result.transcript, m_layout, m_firstFrame, tr("Create Subtitles from Audio"));
    if (!m_firstCaption) {
        m_status->setText(tr("No speech was found in this range."));
        return;
    }
    QDialog::accept();
}

void CreateSubtitlesDialog::reject()
{
    if (m_service.running()) {
        m_closeAfterCancel = true;
        m_status->setText(tr("Cancelling..."));
        m_service.cancel();
        return;
    }
    QDialog::reject();
}

bool createSubtitlesFromAudio(Project* project, QWidget* parent)
{
    CreateSubtitlesDialog dialog(project, parent);
    return dialog.exec() == QDialog::Accepted;
}

} // namespace kk
