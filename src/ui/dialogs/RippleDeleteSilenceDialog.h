// SPDX-License-Identifier: GPL-3.0-or-later
// RippleDeleteSilenceDialog — Edit > Ripple Delete Silence (issue 50): threshold, minimum silence
// length, padding, audio transition and its length, a live count of the silent parts and the
// silent areas in red on the timeline; cuts them out of the selected audio clips (media, speed
// changed, compound) and the clips linked to them as one undo step.
#pragma once

#include "render/SilenceCut.h"

#include <QDialog>
#include <QFuture>
#include <QList>
#include <QSet>
#include <QByteArray>
#include <QVector>

#include <atomic>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

class QCheckBox;
class QComboBox;
class QDialogButtonBox;
class QDoubleSpinBox;
class QLabel;
class QProgressBar;
class QSpinBox;
class QTimer;

namespace kk {

class Project;
class SelectionModel;

/// The audio clips Ripple Delete Silence analyses for the selection: the selected audio clips
/// and the audio of selected video clips (normalizeTargets()), with one clip per link group so
/// linked stereo halves are not cut twice, in timeline order.
[[nodiscard]] QVector<quint64> silenceTargets(
    const Project& project, const SelectionModel& selection);

/// Ripple Delete Silence dialog. It is not modal: the timeline can be scrolled, zoomed and edited
/// while it is open (the red areas follow the settings live). A change of the timeline that
/// touches what was analysed (a clip moved the source, retimed, replaced, removed, a compound
/// clip's content edited) starts the analysis again and the button waits for it; any other change
/// only plans the cuts again. Opening it starts the analysis on a worker thread (every clip on
/// its own, a progress bar follows it); the settings can be changed at any time and the count
/// ("12 silent parts, 34.2 s") follows them as soon as the levels are in. OK applies all cuts in
/// one undo step "Ripple Delete Silence"; Cancel stops the worker and leaves the timeline alone.
///
/// Thread-safety: GUI thread; the worker only reads copies of the clips' sources.
class RippleDeleteSilenceDialog : public QDialog
{
    Q_OBJECT
public:
    RippleDeleteSilenceDialog(Project* project, QVector<quint64> clipIds, QWidget* parent = nullptr);
    /// Waits for a running analysis (after cancelling it).
    ~RippleDeleteSilenceDialog() override;

    [[nodiscard]] silencecut::Params params() const;
    void setParams(const silencecut::Params& params);

    /// True while the worker analyses.
    [[nodiscard]] bool isAnalysing() const;
    /// Blocks until the analysis is finished and shown (tests).
    void waitForAnalysis();
    /// The cuts the current settings make (empty before the analysis finished).
    [[nodiscard]] const std::vector<silencecut::Plan>& plans() const { return m_plans; }
    /// How many times audio had to be decoded or mixed: levels already measured (the clip was
    /// moved, split, trimmed, retimed, or the dialog opened again) do not count.
    [[nodiscard]] int analysisRuns() const { return m_runs; }
    /// The count line ("12 silent parts, 34.2 s").
    [[nodiscard]] QString previewText() const;
    /// The silent areas that will be cut, per clip (also shown red on the timeline views of the
    /// window while the dialog is open; empty before the analysis finished).
    [[nodiscard]] const silencecut::Highlight& highlight() const;
    /// The OK button: makes the cuts. @return the number of cuts.
    int applyCuts();

public slots:
    void reject() override;

private:
    void startAnalysis();
    void timelineChanged();
    /// Adds the pieces a split made of the analysed clips, so they keep their silent parts.
    void adoptSplitPieces();
    /// Levels of every clip from what was measured before; empty when something is missing.
    [[nodiscard]] std::optional<std::vector<silencecut::Levels>> knownLevels() const;
    /// What the analysis of every clip depends on (see silencecut::mixSignature()).
    [[nodiscard]] QList<QByteArray> signatures() const;
    /// The source range every clip shows now (microseconds; 0, 0 for a compound clip).
    [[nodiscard]] std::vector<std::pair<int64_t, int64_t>> shownRanges() const;
    /// True when every clip still shows only audio that the running / finished analysis covers.
    [[nodiscard]] bool analysedRangeCovers() const;
    void pollProgress();
    void finishAnalysis();
    void refresh();
    void showHighlight(const silencecut::Highlight& highlight);

    Project* m_project;
    QVector<quint64> m_clips;
    std::vector<silencecut::Levels> m_levels;
    std::vector<silencecut::Plan> m_plans;
    QDoubleSpinBox* m_threshold = nullptr;
    QSpinBox* m_minSilence = nullptr;
    QSpinBox* m_padBefore = nullptr;
    QSpinBox* m_padAfter = nullptr;
    QComboBox* m_transition = nullptr; ///< Audio Transition (first entry: a plain fade)
    QSpinBox* m_fade = nullptr; ///< Audio Transition length in frames
    QCheckBox* m_sourceSpeed = nullptr; ///< Use normal clip speed as basis
    QTimer* m_changeTimer = nullptr; ///< debounces timeline changes
    QList<QByteArray> m_signatures; ///< signatures() of the running / finished analysis
    std::vector<std::pair<int64_t, int64_t>> m_ranges; ///< shownRanges() at the last look
    QSet<quint64> m_seen; ///< every audio clip id seen, so only new ones count as split pieces
    bool m_applied = false;
    int m_runs = 0;
    silencecut::Highlight m_highlight;
    QLabel* m_preview = nullptr;
    QProgressBar* m_progress = nullptr;
    QDialogButtonBox* m_buttons = nullptr;
    QTimer* m_poll = nullptr;
    QFuture<std::vector<silencecut::Levels>> m_future;
    struct Shared
    {
        std::atomic<bool> cancel {false};
        std::atomic<int> permille {0};
    };
    std::shared_ptr<Shared> m_shared;
};

} // namespace kk
