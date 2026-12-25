// SPDX-License-Identifier: GPL-3.0-or-later
// VoiceOverPanel — the small window behind the microphone button of the Edit and Cut pages
// (spec 377): input, level, count-in, offset, target track, muting and Record / Stop.
#pragma once

#include <QDialog>

class QCheckBox;
class QComboBox;
class QLabel;
class QProgressBar;
class QPushButton;
class QSpinBox;
class QToolButton;

namespace kk {

struct AppContext;
class VoiceOverController;

/// The input is opened while the panel is shown (for the meter) and closed with it; nothing
/// is recorded until Record is pressed. Closing the panel while recording keeps the take.
///
/// Thread-safety: GUI thread only.
class VoiceOverPanel : public QDialog
{
    Q_OBJECT
public:
    VoiceOverPanel(AppContext& ctx, QWidget* parent = nullptr);

protected:
    void showEvent(QShowEvent* event) override;
    void hideEvent(QHideEvent* event) override;

private:
    void fillInputs();
    void fillTracks();
    void openMeter();
    void toggleRecording();
    void refresh();
    [[nodiscard]] quint64 target() const;

    AppContext& m_ctx;
    VoiceOverController* m_vo = nullptr;
    QComboBox* m_input = nullptr;
    QComboBox* m_track = nullptr;
    QProgressBar* m_level = nullptr;
    QSpinBox* m_countIn = nullptr;
    QSpinBox* m_offset = nullptr;
    QCheckBox* m_mute = nullptr;
    QPushButton* m_record = nullptr;
    QLabel* m_status = nullptr;
    bool m_armedByPanel = false;
};

/// Shows the panel of @p window (one per window).
void openVoiceOverPanel(AppContext& ctx, QWidget* window);

/// The microphone button of a timeline tool bar: opens the panel (one per window).
[[nodiscard]] QToolButton* makeVoiceOverButton(AppContext& ctx, QWidget* parent, int iconSize);

} // namespace kk
