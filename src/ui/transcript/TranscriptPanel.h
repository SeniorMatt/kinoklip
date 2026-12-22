// SPDX-License-Identifier: GPL-3.0-or-later
// TranscriptPanel — the Edit page's Transcript: edit the video by editing its text. It shows the
// words of the active timeline (derived from the clips at every change) or of the clip in the
// source viewer, and turns deleting, moving and copying words into timeline edits.
#pragma once

#include "core/EditOps.h"
#include "core/TranscriptEdit.h"
#include "ui/common/PanelFrame.h"

#include <QPointer>

class QComboBox;
class QLabel;
class QLineEdit;
class QProgressBar;
class QPushButton;
class QTimer;

namespace kk {

struct AppContext;
class TranscriptionQueue;
class TranscriptView;
class ViewerPanel;

class TranscriptPanel : public PanelFrame
{
    Q_OBJECT
public:
    enum class Mode { Timeline, Source };

    explicit TranscriptPanel(AppContext& ctx, QWidget* parent = nullptr);

    /// The source viewer whose clip Source mode shows and whose In / Out it sets.
    void setSourceViewer(ViewerPanel* viewer);
    void setMode(Mode mode);
    [[nodiscard]] Mode mode() const;
    [[nodiscard]] TranscriptView* view() const { return m_view; }
    [[nodiscard]] TranscriptionQueue* queue() const { return m_queue; }
    /// Re-reads the text now (normally coalesced; tests call it to skip the wait).
    void rebuildNow();

    /// Transcribes media items (asks to download the speech model first when needed).
    void transcribe(const QStringList& mediaIds, int stream = 0);

    // The text commands; each is one undo step. The keys of the view call them.
    void deleteSelection();
    void cutSelection();
    void copySelection();
    void paste();
    /// Cuts the given runs of words (FillerDialog::chosenRuns()). Returns the number of cuts.
    int removeRuns(const QVector<std::pair<int, int>>& runs);
    /// Shortens the pauses longer than @p seconds. Returns the number of cuts.
    int removePauses(double seconds);
    /// A subtitle track from the words shown; the id of its first caption, 0 without words.
    quint64 createSubtitles();
    void correctWord(int token, const QString& text);
    [[nodiscard]] QString statusText() const;

signals:
    /// Something asked for the panel (Transcribe in the media pool).
    void showRequested();

protected:
    void showEvent(QShowEvent* event) override;

private:
    void scheduleRebuild();
    [[nodiscard]] TimelineData shownData() const;
    void activateToken(int index);
    void selectionChanged();
    void updateCurrent();
    void updateQueue();
    void updateButtons();
    void showFind();
    void find(int step);
    void removeFillersWithDialog();
    void removePausesWithDialog();
    /// Runs @p cut on the timeline as one undo step, then puts the playhead at @p playhead.
    bool runCut(const QString& label, const std::function<bool(TimelineData&)>& cut,
        int64_t playhead);
    [[nodiscard]] QString shownLanguage() const;

    AppContext& m_ctx;
    QPointer<ViewerPanel> m_source;
    TranscriptionQueue* m_queue = nullptr;
    TranscriptView* m_view = nullptr;
    QComboBox* m_mode = nullptr;
    QComboBox* m_language = nullptr;
    QComboBox* m_model = nullptr;
    QPushButton* m_transcribe = nullptr;
    QPushButton* m_fillers = nullptr;
    QPushButton* m_pauses = nullptr;
    QPushButton* m_subtitles = nullptr;
    QWidget* m_findRow = nullptr;
    QLineEdit* m_find = nullptr;
    QLabel* m_findCount = nullptr;
    QWidget* m_queueRow = nullptr;
    QLabel* m_queueLabel = nullptr;
    QProgressBar* m_progress = nullptr;
    QLabel* m_status = nullptr;
    QTimer* m_rebuildTimer = nullptr;
    editops::Clipboard m_clipboard;
    bool m_dirty = true;
    Rational m_fps {25, 1};
};

} // namespace kk
