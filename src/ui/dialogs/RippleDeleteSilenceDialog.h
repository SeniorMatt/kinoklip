// SPDX-License-Identifier: GPL-3.0-or-later
// RippleDeleteSilenceDialog — Edit > Ripple Delete Silence (issue 50): threshold, minimum silence
// length, padding, audio transition and its length, a live count of the silent parts and the
// silent areas in red on the timeline; cuts them out of the selected audio clips (media, speed
// changed, compound) and the clips linked to them as one undo step.
#pragma once

#include "render/SilenceCut.h"

#include <QDialog>
#include <QFuture>
#include <QVector>

#include <atomic>
#include <memory>
#include <vector>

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

/// Ripple Delete Silence dialog. Opening it starts the analysis on a worker thread (every clip on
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
    QSpinBox* m_fade = nullptr; ///< Audio fade/transition length in frames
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
