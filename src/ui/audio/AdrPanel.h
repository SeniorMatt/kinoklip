// SPDX-License-Identifier: GPL-3.0-or-later
// AdrPanel — the cue list for re-recording dialogue, opened from the Audio page (spec 377).
#pragma once

#include <QDialog>

class QCheckBox;
class QComboBox;
class QLabel;
class QPushButton;
class QSpinBox;
class QTableWidget;
class QTableWidgetItem;

namespace kk {

struct AppContext;

/// Cues (in, out, character, line) of the active timeline; every change is one undo step.
/// Record takes the selected cue on the armed track; the takes of a cue are chosen below.
///
/// Thread-safety: GUI thread only.
class AdrPanel : public QDialog
{
    Q_OBJECT
public:
    AdrPanel(AppContext& ctx, QWidget* parent = nullptr);

    /// Adds a cue from the timeline's in / out marks, else three seconds from the playhead.
    void addCue();
    void removeCue();
    /// Id of the selected cue, 0 = none.
    [[nodiscard]] quint64 selectedCue() const;

private:
    void reload();
    void edited(QTableWidgetItem* item);
    void refreshTakes();

    AppContext& m_ctx;
    QTableWidget* m_table = nullptr;
    QComboBox* m_takes = nullptr;
    QSpinBox* m_preRoll = nullptr;
    QCheckBox* m_beeps = nullptr;
    QPushButton* m_record = nullptr;
    QLabel* m_status = nullptr;
    bool m_loading = false;
};

/// Shows the cue list of @p window (one per window).
void openAdrPanel(AppContext& ctx, QWidget* window);

} // namespace kk
