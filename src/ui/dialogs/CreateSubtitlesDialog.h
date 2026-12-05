// SPDX-License-Identifier: GPL-3.0-or-later
// CreateSubtitlesDialog — Timeline > Create Subtitles from Audio (spec 227; Optional AI): the
// language, the Whisper model, characters per line, lines, the longest caption, the gap between
// captions and the subtitle track; Create mixes the timeline's audio (In / Out range, else all),
// recognises the speech on a worker thread with a progress bar and Cancel, and puts the captions
// on the subtitle track as one undo step. The model is downloaded only when the user asks.
// Thread-safety: GUI thread; the worker only reads a snapshot and its own buffers.
#pragma once

#include "transcribe/SpeechRecognizer.h"
#include "transcribe/TimelineSpeech.h"

#include <QDialog>

#include <atomic>
#include <functional>
#include <memory>
#include <thread>

class QComboBox;
class QLabel;
class QProgressBar;
class QPushButton;
class QSpinBox;

namespace kk {

class Project;

class CreateSubtitlesDialog : public QDialog
{
    Q_OBJECT
public:
    explicit CreateSubtitlesDialog(Project* project, QWidget* parent = nullptr);
    ~CreateSubtitlesDialog() override;

    /// Tests: a stand-in recogniser instead of loading the model file.
    using RecognizerFactory
        = std::function<std::unique_ptr<transcribe::SpeechRecognizer>(QString* why)>;
    void setRecognizerFactory(RecognizerFactory factory);

    /// The request the controls describe.
    [[nodiscard]] transcribe::SubtitleRequest request() const;
    void setLanguage(const QString& code);
    void setModel(const QString& id);
    void setCharsPerLine(int chars);
    void setLines(int lines);
    /// The Create button: starts the job (no-op while running or when the model is missing).
    bool start();
    [[nodiscard]] bool isRunning() const { return m_running; }
    /// Number of captions the last finished job added.
    [[nodiscard]] int captionsAdded() const { return m_added; }
    [[nodiscard]] QString status() const;

    [[nodiscard]] QComboBox* languageBox() const { return m_language; }
    [[nodiscard]] QComboBox* modelBox() const { return m_model; }
    [[nodiscard]] QSpinBox* charsBox() const { return m_chars; }
    [[nodiscard]] QComboBox* linesBox() const { return m_lines; }
    [[nodiscard]] QSpinBox* durationBox() const { return m_duration; }
    [[nodiscard]] QSpinBox* gapBox() const { return m_gap; }
    [[nodiscard]] QComboBox* trackBox() const { return m_track; }
    [[nodiscard]] QPushButton* createButton() const { return m_create; }
    [[nodiscard]] QPushButton* downloadButton() const { return m_download; }
    [[nodiscard]] QProgressBar* progressBar() const { return m_progress; }

public slots:
    /// Cancel / Esc / close: stops a running job, then closes.
    void reject() override;

private:
    void refresh();
    void onProgress(int percent);
    void onFinished();
    [[nodiscard]] bool modelReady() const;

    Project* m_project = nullptr;
    RecognizerFactory m_factory;
    QComboBox* m_language = nullptr;
    QComboBox* m_model = nullptr;
    QSpinBox* m_chars = nullptr;
    QComboBox* m_lines = nullptr;
    QSpinBox* m_duration = nullptr;
    QSpinBox* m_gap = nullptr;
    QComboBox* m_track = nullptr;
    QPushButton* m_create = nullptr;
    QPushButton* m_download = nullptr;
    QPushButton* m_cancel = nullptr;
    QProgressBar* m_progress = nullptr;
    QLabel* m_info = nullptr;
    QLabel* m_range = nullptr;
    QLabel* m_status = nullptr;

    std::thread m_worker;
    std::atomic<bool> m_cancelFlag {false};
    std::atomic<bool> m_done {false};
    transcribe::SubtitleOutcome m_outcome; ///< written by the worker, read after m_done
    transcribe::SubtitleRequest m_request;
    bool m_running = false;
    bool m_statusIsSetup = false; ///< the status line is only a hint about a missing model
    int m_added = 0;
};

} // namespace kk
