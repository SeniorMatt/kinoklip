// SPDX-License-Identifier: GPL-3.0-or-later
// CreateSubtitlesDialog — Timeline > Create Subtitles from Audio...: language, speech model,
// characters per line, one or two lines, gap between subtitles and the part of the timeline to
// listen to (whole timeline or In / Out; chosen audio tracks). Create runs the speech engine on a
// worker thread (TranscribeService) with a progress bar and Cancel; the result becomes a new
// subtitle track in one undo step. Everything runs on this computer (spec 288).
#pragma once

#include "transcribe/Segmenter.h"
#include "transcribe/TranscribeService.h"
#include "transcribe/TranscribeTypes.h"

#include <QDialog>

class QCheckBox;
class QComboBox;
class QDialogButtonBox;
class QLabel;
class QListWidget;
class QProgressBar;
class QPushButton;
class QSpinBox;

namespace kk {

class Project;

class CreateSubtitlesDialog : public QDialog
{
    Q_OBJECT
public:
    /// @p factory: the speech engine to use; empty = whisper.cpp (needs a model file). Tests pass
    /// a fake and then no model is needed.
    explicit CreateSubtitlesDialog(Project* project, QWidget* parent = nullptr,
        transcribe::BackendFactory factory = {});
    ~CreateSubtitlesDialog() override;

    // Options (tests and the dialog share these).
    void setLanguage(const QString& code); ///< "" = Auto
    [[nodiscard]] QString language() const;
    void setModelId(const QString& id);
    [[nodiscard]] QString modelId() const;
    void setMaxChars(int chars);
    [[nodiscard]] int maxChars() const;
    void setLines(int lines); ///< 1 or 2
    [[nodiscard]] int lines() const;
    void setGapFrames(int frames);
    [[nodiscard]] int gapFrames() const;
    /// true = only the In / Out range, false = the whole timeline.
    void setUseInOut(bool on);
    [[nodiscard]] bool useInOut() const;
    void setAudioTrackChecked(int index, bool checked);
    [[nodiscard]] int audioTrackCount() const;

    /// The Create button: starts listening (no-op while running).
    void start();
    [[nodiscard]] bool isRunning() const;
    /// Id of the first created caption (0 = none yet).
    [[nodiscard]] quint64 firstCaptionId() const { return m_firstCaption; }
    [[nodiscard]] QString statusText() const;
    /// Text of the model combo (name and download size).
    [[nodiscard]] QString modelText() const;

public slots:
    void reject() override;

private:
    void onFinished(const transcribe::Result& result);
    void setRunning(bool running);
    void refreshModelTexts();

    Project* m_project;
    transcribe::BackendFactory m_factory;
    transcribe::TranscribeService m_service;
    QComboBox* m_language = nullptr;
    QComboBox* m_model = nullptr;
    QSpinBox* m_maxChars = nullptr;
    QComboBox* m_lines = nullptr;
    QSpinBox* m_gap = nullptr;
    QComboBox* m_source = nullptr;
    QListWidget* m_tracks = nullptr;
    QLabel* m_tracksLabel = nullptr;
    QLabel* m_note = nullptr;
    QLabel* m_status = nullptr;
    QProgressBar* m_progress = nullptr;
    QDialogButtonBox* m_buttons = nullptr;
    QPushButton* m_create = nullptr;
    QWidget* m_options = nullptr;
    transcribe::LayoutOptions m_layout;
    int64_t m_firstFrame = 0;
    quint64 m_firstCaption = 0;
    bool m_closeAfterCancel = false;
};

/// Opens the dialog; true when subtitles were created.
bool createSubtitlesFromAudio(Project* project, QWidget* parent);

} // namespace kk
