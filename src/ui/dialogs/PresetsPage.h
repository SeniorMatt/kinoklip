// SPDX-License-Identifier: GPL-3.0-or-later
// PresetsPage — Preferences > Presets (GitHub issue 74): the global Inspector presets
// (ui/inspector/InspectorPresets.h) in a list; the selected preset shows the Inspector's own
// rows for its values, and changing a row changes the preset at once. After editing, the page
// asks whether every clip that uses the preset should be updated. "Delete Preset" removes the
// preset only; clips keep their values.
#pragma once

#include "ui/common/SettingsPages.h"
#include "ui/inspector/InspectorPresets.h"

#include <QString>

#include <functional>
#include <memory>

class QLabel;
class QLineEdit;
class QListWidget;
class QPushButton;
class QScrollArea;
class QSpinBox;
class QVBoxLayout;

namespace kk {

class ParamGroupBox;

class PresetsPage final : public SettingsPage
{
    Q_OBJECT
public:
    explicit PresetsPage(QWidget* parent = nullptr);
    ~PresetsPage() override;

    /// Asks (when the selected preset was edited) whether to update its clips.
    void apply() override;

    /// The list (tests, screenshots).
    [[nodiscard]] QListWidget* list() const { return m_list; }
    /// Id of the selected preset, empty when none.
    [[nodiscard]] QString currentId() const;
    /// Selects the preset @p id; false if there is none.
    bool select(const QString& id);
    /// The groups of Inspector rows shown for the selected preset.
    [[nodiscard]] const QVector<ParamGroupBox*>& groups() const { return m_groups; }
    /// The Inspector "frame" the rows show keyframed values at (clip-local frames).
    void setFrame(int frame);
    /// True while a change has not been offered to the clips yet.
    [[nodiscard]] bool hasPendingUpdate() const { return m_dirty; }
    /// Asks whether to update the clips of the preset that was edited, and does. Returns the
    /// number of clips updated (0 when declined or nothing was edited).
    int offerClipUpdate();
    /// Updates the clips of the selected preset without asking (the "Update Clips" button).
    int updateClipsNow();
    /// Deletes the selected preset (the Delete Preset button; asks first unless a prompt is set).
    bool deleteSelected();
    /// Replaces the question boxes (tests): the text goes in, true means yes.
    void setPrompt(std::function<bool(const QString&)> prompt) { m_prompt = std::move(prompt); }

    [[nodiscard]] QPushButton* deleteButton() const { return m_delete; }
    [[nodiscard]] QPushButton* updateButton() const { return m_update; }
    [[nodiscard]] QLineEdit* nameEdit() const { return m_name; }

private:
    class Host;

    void reloadList(const QString& keepId = {});
    void showPreset();
    void onEdited();
    void refreshRows();
    void updateInfo();
    [[nodiscard]] bool ask(const QString& text);

    QListWidget* m_list = nullptr;
    QLineEdit* m_name = nullptr;
    QLabel* m_info = nullptr;
    QSpinBox* m_frame = nullptr;
    QScrollArea* m_scroll = nullptr;
    QWidget* m_rows = nullptr;
    QPushButton* m_delete = nullptr;
    QPushButton* m_update = nullptr;
    std::unique_ptr<Host> m_host;
    QVector<ParamGroupBox*> m_groups;
    QString m_shownId;
    bool m_dirty = false;
    bool m_building = false;
    std::function<bool(const QString&)> m_prompt;
};

/// Registers the page as the "Presets" section of the user preferences.
void registerPresetsPage(SettingsPageRegistry& pages);

} // namespace kk
