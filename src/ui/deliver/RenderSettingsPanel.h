// SPDX-License-Identifier: GPL-3.0-or-later
// RenderSettingsPanel — the Deliver page's left panel, structured like Resolve's Render
// Settings: preset row, file name + location, single / individual clips, Video / Audio / File
// tabs, render range and "Add to Render Queue". Edits an ExportSettings value.
#pragma once

#include "core/ColorManagement.h"
#include "export/EncoderCatalog.h"
#include "export/ExportSettings.h"
#include "ui/common/PanelFrame.h"

#include <QList>

class QButtonGroup;
class QCheckBox;
class QAction;
class QComboBox;
class QDoubleSpinBox;
class QFormLayout;
class QLabel;
class QLineEdit;
class QMenu;
class QPushButton;
class QRadioButton;
class QSpinBox;
class QVBoxLayout;
class QTabWidget;

namespace kk {

struct AppContext;
class ExportPresets;
class RenderPresetRow;

namespace deliver {
class PresetButton;
class EncoderTuningBox;
class SectionHeading;
class SegmentedTabs;
} // namespace deliver

/// Render settings form. The widgets are a view of one ExportSettings value: every change
/// rebuilds the value, normalises it (codec allowed by the container, quality in range) and
/// writes it back, so impossible combinations cannot be selected. Options the export engine
/// cannot honour yet (individual clips, data levels, colour tags, channel layouts) are shown
/// disabled with a tooltip saying why, never faked.
///
/// The preset row lists ExportPresets (built-in + user); clicking one applies it on top of the
/// current file name, location and range. The title-bar menu saves/deletes user presets.
/// File naming options (timeline name, subfolder, unique names) are remembered in QSettings
/// (group "deliver/").
class RenderSettingsPanel : public PanelFrame
{
    Q_OBJECT
public:
    /// @p presets must outlive the panel.
    RenderSettingsPanel(AppContext& ctx, ExportPresets* presets, QWidget* parent = nullptr);

    /// Current settings (output path = location [/ subfolder] / file name + extension).
    [[nodiscard]] ExportSettings settings() const;
    /// Advanced: render with proxy media / optimized media where it exists (default off).
    [[nodiscard]] bool useProxyMedia() const;
    [[nodiscard]] bool useOptimizedMedia() const;
    void setUseProxyMedia(bool use);
    void setUseOptimizedMedia(bool use);
    /// Editing a queued job (the pencil on a job card): the queue button reads "Update Job"
    /// and a Cancel button leaves the mode, as in Resolve.
    void setEditingJob(bool editing);
    [[nodiscard]] bool isEditingJob() const { return m_editingJob; }
    /// Shows @p settings in the widgets.
    void setSettings(const ExportSettings& settings);
    /// The "Render: Entire Timeline / In/Out Range" box; the page shows it in the timeline bar
    /// (it is hidden until then).
    [[nodiscard]] QComboBox* rangeCombo() const { return m_range; }
    /// Text of the "Estimated File Size" value (bit rate times duration; an estimate).
    [[nodiscard]] QString estimatedSizeText() const;
    /// Applies a preset by id (no-op for unknown ids).
    void applyPreset(const QString& id);
    /// Id of the preset last applied (empty after a manual change).
    [[nodiscard]] QString currentPresetId() const { return m_presetId; }
    /// Classic look: the presets as Resolve's tile row (true) or a labelled drop-down (false,
    /// the default; QSettings "deliver/presetStyle" = "dropdown" / "tiles", #63).
    [[nodiscard]] bool presetsAsTiles() const;
    void setPresetsAsTiles(bool tiles);

    /// Detected hardware encoders: annotates the Encoder combo ("not available" entries).
    void setHardwareStatus(const QList<HwEncoderStatus>& status);
    /// The test runs (the button waits) or is over.
    void setHardwareTesting(bool testing);
    /// Default output folder and base name (e.g. after a project was opened).
    void setDefaultOutput(const QString& folder, const QString& baseName);

    /// Quality presets of the "Automatic" quality mode, Resolve style.
    enum class QualityLevel {
        Best,
        High,
        Medium,
        Low,
        Custom
    };
    /// Constant-quality value (CRF / CQ / qscale) of @p level for @p codecId (Custom: -1).
    [[nodiscard]] static int qualityValue(const QString& codecId, QualityLevel level);

Q_SIGNALS:
    /// The user pressed "Test Hardware Encoders" (test again, whatever was remembered).
    void testHardwareRequested();
    /// The user pressed "Add to Render Queue".
    void addToQueueRequested();
    /// The user pressed "Update Job" while editing a job.
    void updateJobRequested();
    /// The user pressed Cancel while editing a job.
    void cancelEditRequested();
    /// Any setting changed.
    void settingsChanged();

private:
    QWidget* buildHeader();
    QWidget* buildClassicHeader();
    QWidget* buildResolveHeader();
    QWidget* buildVideoTab();
    QWidget* buildAudioTab();
    QWidget* buildFileTab();
    void buildClassicPresetRow(QVBoxLayout* layout);
    void buildResolvePresetBand(QVBoxLayout* layout);
    void rebuildPresetRow();
    void setCurrentPreset(const QString& id); ///< the tile row and the drop-down follow
    void setPresetName(const QString& name);
    void updateSizeEstimate();
    /// The main bus format of the open timeline (stereo when there is none).
    [[nodiscard]] BusFormat busFormat() const;
    void refresh(); ///< settings() → normalise → setSettings()
    void updateVisibility();
    void updateResultPath();
    void updateFileName();
    void browseLocation();
    void savePreset();
    void deletePreset();
    void storeFileOptions() const;
    [[nodiscard]] QString timelineName() const;

    AppContext& m_ctx;
    ExportPresets* m_presets;
    ExportSettings m_settings; ///< last value written to the widgets
    QString m_presetId;
    bool m_updating = false;
    QList<HwEncoderStatus> m_hwStatus;
    QPushButton* m_hwTest = nullptr;
    QLabel* m_bitDepthNote = nullptr; ///< 8-bit codec with a PQ / HLG output color space
    cm::ColorManagement m_lastColors; ///< of the timeline the rows were last set up for
    QLabel* m_hwNote = nullptr; ///< hardware encoder state: not tested, testing, a failure reason
    bool m_hwTesting = false;

    RenderPresetRow* m_presetRow = nullptr;
    QWidget* m_presetStyleBox = nullptr;
    QWidget* m_presetComboBox = nullptr; ///< "Preset:" label and combo (classic, drop-down style)
    QComboBox* m_presetCombo = nullptr;
    QMenu* m_styleMenu = nullptr;
    QAction* m_styleTiles = nullptr;
    QAction* m_styleDropDown = nullptr;
    QLabel* m_presetName = nullptr;
    QLineEdit* m_fileName = nullptr;
    QLineEdit* m_location = nullptr;
    QRadioButton* m_singleClip = nullptr;
    QRadioButton* m_individualClips = nullptr;
    QComboBox* m_clipNaming = nullptr;
    QSpinBox* m_clipHandles = nullptr;
    QFormLayout* m_headerForm = nullptr;
    QTabWidget* m_tabs = nullptr;
    // Video
    QFormLayout* m_videoForm = nullptr;
    QCheckBox* m_videoEnabled = nullptr;
    QComboBox* m_format = nullptr;
    QComboBox* m_codec = nullptr;
    QComboBox* m_encoder = nullptr;
    QComboBox* m_profile = nullptr;
    QComboBox* m_resolution = nullptr;
    QSpinBox* m_width = nullptr;
    QSpinBox* m_height = nullptr;
    QWidget* m_sizeRow = nullptr;
    QComboBox* m_frameRate = nullptr;
    QWidget* m_qualityBox = nullptr;
    QRadioButton* m_qualityAuto = nullptr;
    QRadioButton* m_qualityRestrict = nullptr;
    QComboBox* m_qualityLevel = nullptr;
    QSpinBox* m_quality = nullptr;
    QSpinBox* m_bitrate = nullptr;
    QComboBox* m_speed = nullptr;
    QWidget* m_keyframeBox = nullptr;
    QRadioButton* m_keyframesAuto = nullptr;
    QRadioButton* m_keyframesEvery = nullptr;
    QSpinBox* m_keyframeInterval = nullptr;
    QCheckBox* m_frameReordering = nullptr;
    QCheckBox* m_useProxies = nullptr;
    QCheckBox* m_useOptimized = nullptr;
    QComboBox* m_dataLevels = nullptr;
    QComboBox* m_colorSpace = nullptr;
    QComboBox* m_gamma = nullptr;
    QComboBox* m_masterPrimaries = nullptr; ///< HDR10 mastering display primaries (PQ only)
    QSpinBox* m_maxCll = nullptr; ///< HDR10 MaxCLL (PQ only)
    QSpinBox* m_maxFall = nullptr; ///< HDR10 MaxFALL (PQ only)
    QCheckBox* m_showTuning = nullptr; ///< H.264 / H.265: "Advanced encoder settings"
    deliver::EncoderTuningBox* m_tuning = nullptr;
    QCheckBox* m_alpha = nullptr;
    // Audio
    QFormLayout* m_audioForm = nullptr;
    QCheckBox* m_audioEnabled = nullptr;
    QComboBox* m_audioCodec = nullptr;
    QComboBox* m_sampleRate = nullptr;
    QComboBox* m_bitDepth = nullptr;
    QComboBox* m_channels = nullptr;
    QLabel* m_surroundNote = nullptr; ///< 5.1 + Normalize: no peak limiter
    BusFormat m_lastBusFormat = BusFormat::Stereo;
    QComboBox* m_audioBitrate = nullptr;
    QWidget* m_normalizeRow = nullptr;
    QCheckBox* m_normalize = nullptr; ///< Normalize audio to (spec 134)
    QComboBox* m_normalizeStandard = nullptr;
    QDoubleSpinBox* m_normalizeLufs = nullptr; ///< target (LUFS), editable for Custom
    QDoubleSpinBox* m_normalizePeak = nullptr; ///< true peak limit (dBTP), editable for Custom
    // File
    QRadioButton* m_nameCustom = nullptr;
    QRadioButton* m_nameTimeline = nullptr;
    QLabel* m_extension = nullptr;
    QCheckBox* m_useSubfolder = nullptr;
    QLineEdit* m_subfolder = nullptr;
    QCheckBox* m_uniqueNames = nullptr;
    QLabel* m_resultPath = nullptr;
    // File > Subtitle settings
    QFormLayout* m_fileForm = nullptr;
    QCheckBox* m_subtitleExport = nullptr; ///< "Export subtitle"
    QComboBox* m_subtitleMode = nullptr; ///< burn in / separate file / embedded
    QComboBox* m_subtitleFormat = nullptr; ///< separate file: SRT / WebVTT
    QComboBox* m_subtitleCodec = nullptr; ///< embedded: the container's subtitle codecs
    // Range
    QComboBox* m_range = nullptr;
    QPushButton* m_addButton = nullptr;
    QPushButton* m_cancelEdit = nullptr;
    QLabel* m_sizeEstimate = nullptr; ///< "Estimated File Size" value
    QList<QWidget*> m_videoLines; ///< separator lines of the Video tab
    deliver::PresetButton* m_presetButton = nullptr;
    QMenu* m_presetMenu = nullptr;
    deliver::SegmentedTabs* m_tabStrip = nullptr;
    deliver::SectionHeading* m_advancedHeading = nullptr; ///< Video tab: proxy / optimized media
    deliver::SectionHeading* m_subtitleHeading = nullptr; ///< File tab: subtitle rows
    bool m_editingJob = false;
};

} // namespace kk
