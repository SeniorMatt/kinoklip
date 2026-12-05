// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/dialogs/CreateSubtitlesDialog.h"

#include "core/Project.h"
#include "core/Timeline.h"
#include "render/AudioNormalize.h"
#include "transcribe/SpeechModels.h"
#include "transcribe/SubtitleSplit.h"
#include "ui/common/DialogSizing.h"
#include "ui/dialogs/AiModelDialog.h"

#include <QComboBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QProgressBar>
#include <QPushButton>
#include <QSettings>
#include <QSpinBox>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>

namespace kk {

namespace {
constexpr int kPollMs = 100; ///< how often the dialog looks at the worker
const char* const kLanguageKey = "createSubtitles/language";
const char* const kModelKey = "createSubtitles/model";
} // namespace

CreateSubtitlesDialog::CreateSubtitlesDialog(Project* project, QWidget* parent)
    : QDialog(parent)
    , m_project(project)
{
    setObjectName(QStringLiteral("CreateSubtitlesDialog"));
    setWindowTitle(tr("Create Subtitles from Audio"));
    auto* layout = new QVBoxLayout(this);
    m_info = new QLabel(tr("Optional AI: the speech of the timeline is turned into captions by a "
                           "model that runs on this computer. Nothing is sent anywhere."));
    m_info->setObjectName(QStringLiteral("SubtitlesAiNote"));
    m_info->setWordWrap(true);
    layout->addWidget(m_info);

    auto* form = new QFormLayout;
    m_language = new QComboBox(this);
    m_language->setObjectName(QStringLiteral("SubtitlesLanguage"));
    for (const transcribe::Language& l : transcribe::languages())
        m_language->addItem(l.code == QLatin1String("auto") ? tr("Auto-detect") : l.name, l.code);
    form->addRow(tr("Language"), m_language);
    m_model = new QComboBox(this);
    m_model->setObjectName(QStringLiteral("SubtitlesModel"));
    form->addRow(tr("Model"), m_model);
    m_chars = new QSpinBox(this);
    m_chars->setObjectName(QStringLiteral("SubtitlesChars"));
    m_chars->setRange(16, 80);
    m_chars->setValue(42);
    m_chars->setToolTip(tr("A line is wrapped before it gets longer than this"));
    form->addRow(tr("Characters per line"), m_chars);
    m_lines = new QComboBox(this);
    m_lines->setObjectName(QStringLiteral("SubtitlesLines"));
    m_lines->addItem(tr("Single"), 1);
    m_lines->addItem(tr("Double"), 2);
    m_lines->setCurrentIndex(1);
    form->addRow(tr("Lines"), m_lines);
    m_duration = new QSpinBox(this);
    m_duration->setObjectName(QStringLiteral("SubtitlesDuration"));
    m_duration->setRange(2, 12);
    m_duration->setValue(6);
    m_duration->setSuffix(tr(" s"));
    m_duration->setToolTip(tr("The longest time one caption stays on the screen"));
    form->addRow(tr("Longest caption"), m_duration);
    m_gap = new QSpinBox(this);
    m_gap->setObjectName(QStringLiteral("SubtitlesGap"));
    m_gap->setRange(0, 12);
    m_gap->setValue(1);
    m_gap->setSuffix(tr(" frames"));
    m_gap->setToolTip(tr("Time left between two captions"));
    form->addRow(tr("Gap between captions"), m_gap);
    m_track = new QComboBox(this);
    m_track->setObjectName(QStringLiteral("SubtitlesTrack"));
    const int existing = int(m_project->timeline()->data().subtitleTracks.size());
    for (int i = 0; i < existing; ++i)
        m_track->addItem(tr("ST%1").arg(i + 1), i);
    m_track->addItem(tr("New subtitle track"), existing);
    m_track->setCurrentIndex(existing > 0 ? 0 : m_track->count() - 1);
    form->addRow(tr("Subtitle track"), m_track);
    layout->addLayout(form);

    m_range = new QLabel(this);
    m_range->setObjectName(QStringLiteral("SubtitlesRange"));
    layout->addWidget(m_range);
    m_progress = new QProgressBar(this);
    m_progress->setObjectName(QStringLiteral("SubtitlesProgress"));
    m_progress->setRange(0, 100);
    m_progress->hide();
    layout->addWidget(m_progress);
    m_status = new QLabel(this);
    m_status->setObjectName(QStringLiteral("SubtitlesStatus"));
    m_status->setWordWrap(true);
    layout->addWidget(m_status);

    auto* buttons = new QHBoxLayout;
    m_download = new QPushButton(tr("Download Model..."), this);
    m_download->setObjectName(QStringLiteral("SubtitlesDownload"));
    buttons->addWidget(m_download);
    buttons->addStretch(1);
    m_create = new QPushButton(tr("Create"), this);
    m_create->setObjectName(QStringLiteral("SubtitlesCreate"));
    m_create->setDefault(true);
    m_cancel = new QPushButton(tr("Cancel"), this);
    m_cancel->setObjectName(QStringLiteral("SubtitlesCancel"));
    buttons->addWidget(m_create);
    buttons->addWidget(m_cancel);
    layout->addLayout(buttons);

    connect(m_create, &QPushButton::clicked, this, [this] { start(); });
    connect(m_cancel, &QPushButton::clicked, this, [this] { reject(); });
    connect(m_download, &QPushButton::clicked, this, [this] {
        const auto& model = transcribe::speechModel(m_model->currentData().toString());
        ModelDownloadDialog::run(this, model);
        refresh();
    });
    connect(m_model, &QComboBox::currentIndexChanged, this, [this] { refresh(); });

    QSettings settings;
    setLanguage(settings.value(QLatin1String(kLanguageKey), QStringLiteral("auto")).toString());
    refresh();
    setModel(
        settings.value(QLatin1String(kModelKey), transcribe::defaultSpeechModelId()).toString());
    auto* poll = new QTimer(this);
    poll->setInterval(kPollMs);
    connect(poll, &QTimer::timeout, this, [this] {
        if (m_running && m_done.load())
            onFinished();
    });
    poll->start();
    dialogsizing::fit(this);
}

CreateSubtitlesDialog::~CreateSubtitlesDialog()
{
    m_cancelFlag.store(true);
    if (m_worker.joinable())
        m_worker.join();
}

void CreateSubtitlesDialog::setRecognizerFactory(RecognizerFactory factory)
{
    m_factory = std::move(factory);
    refresh();
}

void CreateSubtitlesDialog::setLanguage(const QString& code)
{
    const int i = m_language->findData(code);
    m_language->setCurrentIndex(i >= 0 ? i : 0);
}

void CreateSubtitlesDialog::setModel(const QString& id)
{
    const int i = m_model->findData(id);
    if (i >= 0)
        m_model->setCurrentIndex(i);
}

void CreateSubtitlesDialog::setCharsPerLine(int chars)
{
    m_chars->setValue(chars);
}

void CreateSubtitlesDialog::setLines(int lines)
{
    m_lines->setCurrentIndex(m_lines->findData(lines));
}

QString CreateSubtitlesDialog::status() const
{
    return m_status->text();
}

transcribe::SubtitleRequest CreateSubtitlesDialog::request() const
{
    transcribe::SubtitleRequest r;
    r.recognize.language = m_language->currentData().toString();
    r.split.charsPerLine = m_chars->value();
    r.split.lines = m_lines->currentData().toInt();
    r.split.maxDurationUs = int64_t(m_duration->value()) * 1'000'000;
    const Rational fps = m_project->timeline()->data().fps;
    r.split.gapUs = fps.isValid() ? framesToUs(m_gap->value(), fps) : 0;
    r.subtitleTrack = m_track->currentData().toInt();
    return r;
}

bool CreateSubtitlesDialog::modelReady() const
{
    if (m_factory)
        return true;
    return transcribe::runtimeCompiledIn()
        && matting::isInstalled(transcribe::speechModel(m_model->currentData().toString()));
}

void CreateSubtitlesDialog::refresh()
{
    // The model list shows which models are on the disk.
    const QString keep = m_model->currentData().toString();
    m_model->blockSignals(true);
    m_model->clear();
    for (const matting::ModelInfo* m : transcribe::speechModels())
        m_model->addItem(matting::isInstalled(*m)
                ? tr("%1 (%2)").arg(m->name, matting::sizeText(m->sizeBytes))
                : tr("%1 (%2, not downloaded)").arg(m->name, matting::sizeText(m->sizeBytes)),
            m->id);
    const int i = m_model->findData(keep.isEmpty() ? transcribe::defaultSpeechModelId() : keep);
    m_model->setCurrentIndex(i >= 0 ? i : 0);
    m_model->blockSignals(false);

    const auto [first, end] = audionorm::mixRange(m_project->timeline()->data());
    const Rational fps = m_project->timeline()->data().fps;
    m_range->setText(end > first && fps.isValid()
            ? tr("Audio of the range: %1 s")
                  .arg(double(framesToUs(end - first, fps)) / 1e6, 0, 'f', 1)
            : tr("The timeline has no audio."));
    const bool ready = modelReady();
    m_download->setVisible(!ready && transcribe::runtimeCompiledIn());
    m_create->setEnabled(!m_running && ready && end > first);
    for (QWidget* w : {static_cast<QWidget*>(m_language), static_cast<QWidget*>(m_model),
             static_cast<QWidget*>(m_chars), static_cast<QWidget*>(m_lines),
             static_cast<QWidget*>(m_duration), static_cast<QWidget*>(m_gap),
             static_cast<QWidget*>(m_track)})
        w->setEnabled(!m_running);
    if (!m_running && (m_status->text().isEmpty() || m_statusIsSetup)) {
        m_status->setText(ready ? QString()
                : !transcribe::runtimeCompiledIn()
                ? tr("This build of Kinoklip has no speech recognition (whisper.cpp).")
                : tr("Download the model first: it is not on this computer yet."));
        m_statusIsSetup = !ready; // a hint about what is missing: the next refresh may replace it
    }
}

bool CreateSubtitlesDialog::start()
{
    if (m_running || !modelReady())
        return false;
    m_request = request();
    QSettings settings;
    settings.setValue(QLatin1String(kLanguageKey), m_language->currentData().toString());
    settings.setValue(QLatin1String(kModelKey), m_model->currentData().toString());
    m_running = true;
    m_done = false;
    m_cancelFlag = false;
    m_added = 0;
    m_progress->setValue(0);
    m_progress->show();
    m_statusIsSetup = false;
    m_status->setText(tr("Listening to the audio..."));
    refresh();
    const QString modelPath = m_factory
        ? QString()
        : matting::modelPath(transcribe::speechModel(m_model->currentData().toString()));
    const RecognizerFactory factory = m_factory;
    Project* project = m_project;
    const transcribe::SubtitleRequest req = m_request;
    // The worker owns the model for the time of the run and drops it afterwards.
    m_worker = std::thread([this, factory, modelPath, project, req] {
        QString why;
        std::unique_ptr<transcribe::SpeechRecognizer> rec
            = factory ? factory(&why) : transcribe::createWhisperRecognizer(modelPath, &why);
        if (!rec) {
            m_outcome = {};
            m_outcome.error = why;
        } else {
            m_outcome = transcribe::makeCues(*project, *rec, req, &m_cancelFlag, [this](int p) {
                QMetaObject::invokeMethod(this, [this, p] { onProgress(p); }, Qt::QueuedConnection);
            });
        }
        m_done = true;
    });
    return true;
}

void CreateSubtitlesDialog::onProgress(int percent)
{
    m_progress->setValue(percent);
}

void CreateSubtitlesDialog::onFinished()
{
    if (m_worker.joinable())
        m_worker.join();
    m_running = false;
    m_progress->hide();
    if (!m_outcome.ok && !m_outcome.cancelled) {
        m_status->setText(
            m_outcome.error.isEmpty() ? tr("Creating the subtitles failed.") : m_outcome.error);
        refresh();
        return;
    }
    if (m_outcome.cancelled && m_outcome.cues.isEmpty()) {
        m_status->setText(tr("Cancelled."));
        refresh();
        return;
    }
    if (m_outcome.noSpeech) {
        m_status->setText(tr("No speech was found in the audio."));
        refresh();
        return;
    }
    m_added = transcribe::placeCaptions(*m_project, m_outcome, m_request);
    m_status->setText(tr("%n subtitle(s) added.", nullptr, m_added));
    refresh();
    if (m_added > 0)
        accept();
}

void CreateSubtitlesDialog::reject()
{
    if (m_running) {
        // Stop; the captions found so far are still added when the worker reports back.
        m_cancelFlag.store(true);
        m_status->setText(tr("Stopping..."));
        return;
    }
    QDialog::reject();
}

} // namespace kk
