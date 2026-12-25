// SPDX-License-Identifier: GPL-3.0-or-later
// AudioPage — mixing on its own page: the monitoring meters, a small (floatable) viewer, the
// timeline with tall audio tracks and the large mixer.
#pragma once

#include "ui/common/Page.h"

class QSplitter;

namespace kk {

struct AppContext;
class SoundLibraryPanel;
class AudioTransportRow;
class AutomationBar;
class EffectsLibraryPanel;
class InspectorPanel;
class AnalyzerPanel;
class LoudnessPanel;
class MeterModel;
class MixerController;
class MixerPanel;
class TimelineController;
class TimelineWidget;
class ViewerPanel;

/// Audio page layout (Resolve's audio page, own name and look):
/// ```
/// | Viewer (small, can float) | Meters: output, buses, loudness (LUFS), true peak     |
/// | Timeline: audio tracks tall with waveforms, video collapsed  | Mixer (strips)    |
/// ```
/// with the Effects Library (Audio FX, left) and the Inspector (right) as columns on either
/// side, toggled from the interface toolbar like the Edit page's panels (hidden until shown).
/// The Inspector shows the selected clip, or the effect slots of the track whose mixer strip was
/// clicked; a slot double-clicked in a strip opens its controls there (spec 133).
/// It edits the same Project, active timeline, playhead, selection and undo stack as the
/// Edit and Cut pages; the timeline is a TimelineWidget driven by the Edit page's
/// TimelineController (same tool, snapping and targets) with the Audio page view options
/// (audio rows twice as tall, video rows collapsed, headers with record arm, channel format
/// and a level meter). Meters come from the program PlaybackEngine through a MeterModel.
/// The audio.* actions that only make sense here are enabled while the page is shown.
///
/// Thread-safety: GUI thread only.
class AudioPage : public Page
{
    Q_OBJECT
public:
    /// Shows or hides the Sound Library (spec 378); remembered with the page layout.
    void setSoundLibraryVisible(bool visible);
    [[nodiscard]] SoundLibraryPanel* soundLibrary() const { return m_library; }
    /// Builds the page; @p controller is the Edit page's timeline controller (not owned).
    AudioPage(AppContext& ctx, TimelineController* controller, QWidget* parent = nullptr);
    ~AudioPage() override;

    [[nodiscard]] QString pageId() const override { return QStringLiteral("audio"); }
    [[nodiscard]] bool hasPanel(PanelId id) const override
    {
        return id == PanelId::Mixer || id == PanelId::Effects || id == PanelId::Inspector;
    }
    void setPanelVisible(PanelId id, bool visible) override;
    [[nodiscard]] bool isPanelVisible(PanelId id) const override;
    void saveLayout(QSettings& settings) const override;
    void restoreLayout(const QSettings& settings) override;

    [[nodiscard]] TimelineWidget* timeline() const { return m_timeline; }
    [[nodiscard]] MixerPanel* mixer() const { return m_mixer; }
    [[nodiscard]] LoudnessPanel* meters() const { return m_meters; }
    [[nodiscard]] AnalyzerPanel* analyzer() const { return m_analyzer; }
    [[nodiscard]] ViewerPanel* viewer() const { return m_viewer; }
    [[nodiscard]] MixerController* mixerController() const { return m_mixerController; }
    [[nodiscard]] AutomationBar* automationBar() const { return m_automationBar; }
    [[nodiscard]] MeterModel* meterModel() const { return m_meterModel; }
    [[nodiscard]] EffectsLibraryPanel* effectsLibrary() const { return m_effects; }
    [[nodiscard]] InspectorPanel* inspector() const { return m_inspector; }

    /// Floats the viewer in its own small window (or docks it back).
    void setViewerFloating(bool floating);
    [[nodiscard]] bool isViewerFloating() const;

    /// Height factor of the audio rows of the page's timeline (60 px rows: the base row is 58).
    static constexpr double kAudioRowScale = 60.0 / 58.0;
    /// Height factor of the video rows (collapsed to the minimum row height).
    static constexpr double kVideoRowScale = 0.1;

protected:
    void showEvent(QShowEvent* event) override;
    void hideEvent(QHideEvent* event) override;

private:
    void connectActions();
    [[nodiscard]] QWidget* panelWidget(PanelId id) const;
    void setPageActionsEnabled(bool enabled);

    AppContext& m_ctx;
    MixerController* m_mixerController = nullptr;
    MeterModel* m_meterModel = nullptr;
    ViewerPanel* m_viewer = nullptr;
    QWidget* m_viewerDock = nullptr; ///< the viewer's place in the layout
    LoudnessPanel* m_meters = nullptr;
    AnalyzerPanel* m_analyzer = nullptr;
    TimelineWidget* m_timeline = nullptr;
    MixerPanel* m_mixer = nullptr;
    QWidget* m_mixerColumn = nullptr; ///< the mixer under its top gap (shown / hidden with it)
    AudioTransportRow* m_transportRow = nullptr;
    AutomationBar* m_automationBar = nullptr; ///< Off / Read / Touch / Latch / Write / Trim
    EffectsLibraryPanel* m_effects = nullptr;
    InspectorPanel* m_inspector = nullptr;
    SoundLibraryPanel* m_library = nullptr; ///< left of the rest, hidden until asked for
    QSplitter* m_outer = nullptr; ///< horizontal: Effects Library | the rest | Inspector
    QSplitter* m_main = nullptr; ///< vertical: top row | bottom row
    QSplitter* m_topRow = nullptr; ///< viewer | meters
    QSplitter* m_bottomRow = nullptr; ///< timeline | mixer
};

} // namespace kk
