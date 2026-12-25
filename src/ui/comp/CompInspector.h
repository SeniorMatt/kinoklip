// SPDX-License-Identifier: GPL-3.0-or-later
// CompInspector — the Compositing page Inspector: the selected node's parameters with the
// Edit page Inspector's rows and keyframe buttons (keyframes in comp frames).
#pragma once

#include "core/TimelineData.h"
#include "ui/common/PanelFrame.h"
#include "ui/inspector/ParamEditHost.h"

#include <QPointer>

class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QLabel;
class QMenu;
class QVBoxLayout;
class QScrollArea;
class QTabBar;
class QToolButton;

namespace kk {

struct AppContext;
class CompSession;
struct CompNode;
class ParamGroupBox;
class PuppetPanel;
class CompMagicMaskPanel;
class CompMaskTrackPanel;
class CompRemovalPanel;
class TrackerPanel;
class CameraTrackerPanel;

/// Inspector panel of the Compositing page.
///
/// Header: the node's name, an enable toggle (off = pass-through) and Reset (every parameter
/// back to its default). Body: one ParamGroupBox with a ParamRow per descriptor parameter,
/// the same widgets as the Edit page Inspector.
///
/// **How the rows edit a node.** ParamRow reads and writes a ClipData through its
/// ParamEditHost. This panel is that host: it keeps a stand-in clip whose single effect
/// instance carries the node's ParamSet (ParamScope::Effect, effect id = node id, clip-local
/// frames = comp frames). Every row edit lands in the stand-in and is copied into the node
/// through a CompSession gesture, so a drag or a typed value is exactly one undo step and the
/// rows need no knowledge of compositions.
///
/// Thread-safety: GUI thread only.
class CompInspector : public PanelFrame, public ParamEditHost
{
    Q_OBJECT
public:
    /// Creates the panel for @p session.
    CompInspector(AppContext& ctx, CompSession* session, QWidget* parent = nullptr);

    /// The node shown (0 = none).
    [[nodiscard]] quint64 shownNode() const { return m_node; }
    /// The parameter group (nullptr without a node).
    [[nodiscard]] ParamGroupBox* group() const { return m_group; }
    /// The collapsible parameter sections in order (group() is the first), empty when the node
    /// has no sections; a node type's open / closed states are kept for the session.
    [[nodiscard]] QVector<ParamGroupBox*> sections() const { return m_sections; }
    /// The Settings (Common Controls) section, or nullptr (masks, MediaOut).
    [[nodiscard]] ParamGroupBox* settings() const { return m_settings; }
    /// MediaIn nodes: the Source picker (the clip's own picture or a media pool item), else
    /// null (spec 42b.30).
    [[nodiscard]] QComboBox* sourcePicker() const { return m_source; }
    /// MediaIn nodes of the clip's own picture: the Audio section (Timeline / Solo this clip,
    /// and Sound Offset in frames), else null. Stored in the composition; Compositing page only.
    [[nodiscard]] QComboBox* audioPicker() const { return m_audioMode; }
    [[nodiscard]] QDoubleSpinBox* soundOffset() const { return m_soundOffset; }
    /// Nodes with a position (Center X / Y) except the trackers: the list of tracks the node can
    /// follow, and the button that connects it (writes the track into its keyframes), else null.
    [[nodiscard]] QComboBox* followPicker() const { return m_follow; }
    [[nodiscard]] QToolButton* followButton() const { return m_followButton; }
    /// What the connection takes from the track: the checkboxes of the Follow Track row (null when
    /// the node has no such thing: Size / Angle / Points).
    [[nodiscard]] QCheckBox* followPosition() const { return m_followPosition; }
    [[nodiscard]] QCheckBox* followSize() const { return m_followSize; }
    [[nodiscard]] QCheckBox* followAngle() const { return m_followAngle; }
    [[nodiscard]] QCheckBox* followPoints() const { return m_followPoints; }
    /// The Tracker controls (a Tracker node must be shown to see them).
    [[nodiscard]] TrackerPanel* trackerPanel() const { return m_tracker; }
    [[nodiscard]] CompMaskTrackPanel* maskTrackPanel() const { return m_maskTrack; }
    [[nodiscard]] CompMagicMaskPanel* magicMaskPanel() const { return m_magicMask; }
    [[nodiscard]] CompRemovalPanel* removalPanel() const { return m_removal; }
    [[nodiscard]] CameraTrackerPanel* cameraTrackerPanel() const { return m_cameraTracker; }
    /// The Modifiers sections: one ParamGroupBox per modifier of the shown node, in node order
    /// (objectName "CompModifier:<id>"). Empty when the node has no modifiers.
    [[nodiscard]] QVector<ParamGroupBox*> modifierGroups() const { return m_modifierBoxes; }
    /// The Group / Macro / Instance section (members, Make Macro, Ungroup, Make Independent), or
    /// null for other nodes (objectName "CompGroupSection").
    [[nodiscard]] QWidget* groupSection() const { return m_groupSection; }
    /// The header's enable toggle (tests).
    [[nodiscard]] QCheckBox* enableToggle() const { return m_enable; }

signals:
    /// "Make Macro..." / "Save Macro as Title..." was pressed for group @p group (the page owns the
    /// dialogs).
    void makeMacroRequested(quint64 group);
    void saveMacroRequested(quint64 group);

public:
    // ---- ParamEditHost ----
    [[nodiscard]] const ClipData* clip(quint64 clipId) const override;
    [[nodiscard]] int64_t localFrame(quint64 clipId) const override;
    void beginParamEdit(const QString& label) override;
    void endParamEdit() override;
    void modifyClip(quint64 clipId, const std::function<void(ClipData&)>& mutate) override;
    void editClip(const QString& label, quint64 clipId,
        const std::function<void(ClipData&)>& mutate) override;
    void seekLocalFrame(quint64 clipId, int64_t localFrame) override;
    void setActiveParam(const ParamRef& ref, const ParamDescriptor& desc) override;
    [[nodiscard]] bool supportsModifiers() const override { return true; }
    void fillParamMenu(const ParamRef& ref, const ParamDescriptor& desc, QMenu& menu) override;
    void fillTextMenu(const CompNode& n, const ParamRef& ref, const ParamDescriptor& desc, QMenu& menu);
    void setParamExpression(
        const ParamRef& ref, const ParamDescriptor& desc, const QString& text) override;
    [[nodiscard]] QString paramExpression(const ParamRef& ref) const override;
    [[nodiscard]] QString paramModifierNote(const ParamRef& ref) const override;
    [[nodiscard]] QColor pickColor(const QColor& initial, const QString& title) override;
    [[nodiscard]] QString pickFile(
        const QString& current, const QString& title, const QString& filter) override;

    [[nodiscard]] QList<std::pair<QString, QString>> mediaPoolPictures() const override;

    /// Id of the stand-in clip the rows address.
    static constexpr quint64 kProxyClipId = 1;

private:
    void rebuild();
    void refreshRows();
    /// Copies the node's state into the stand-in clip.
    void syncProxy();

    AppContext& m_ctx;
    QPointer<CompSession> m_session;
    quint64 m_node = 0;
    QString m_nodeType;
    ClipData m_proxy;
    QScrollArea* m_scroll = nullptr;
    QWidget* m_header = nullptr;
    QLabel* m_name = nullptr;
    QCheckBox* m_enable = nullptr;
    QToolButton* m_reset = nullptr;
    QToolButton* m_lock = nullptr;
    QTabBar* m_tabs = nullptr; ///< Tools | Modifiers
    ParamGroupBox* m_group = nullptr;
    QVector<ParamGroupBox*> m_sections; ///< the node's parameter sections (m_group is the first)
    ParamGroupBox* m_settings = nullptr; ///< Settings > Common Controls
    QComboBox* m_source = nullptr; ///< sourcePicker()
    void fillSourcePicker(const CompNode& node);
    /// Adds the Modifiers sections of @p node to @p layout (CompInspectorModifiers.cpp).
    void buildModifiers(QVBoxLayout* layout, const CompNode& node);
    /// Group, Macro and Instance rows of @p node (spec 120).
    void buildGroupSection(QVBoxLayout* layout, const CompNode& node);
    /// The shown node's parameter @p key and its partner of a point (centerX <-> centerY), or "".
    [[nodiscard]] QString partnerKey(const QString& key) const;
    QVector<ParamGroupBox*> m_modifierBoxes;
    QString m_modSignature; ///< what the Modifiers sections were built from
    QWidget* m_groupSection = nullptr;
    void fillFollowPicker(const CompNode& node);
    ParamGroupBox* m_audioGroup = nullptr;
    QComboBox* m_audioMode = nullptr; ///< audioPicker()
    QDoubleSpinBox* m_soundOffset = nullptr; ///< soundOffset()
    QComboBox* m_follow = nullptr; ///< followPicker()
    QToolButton* m_followButton = nullptr; ///< followButton()
    QCheckBox* m_followPosition = nullptr;
    QCheckBox* m_followSize = nullptr;
    QCheckBox* m_followAngle = nullptr;
    QCheckBox* m_followPoints = nullptr;
    QWidget* m_empty = nullptr;
    CameraTrackerPanel* m_cameraTracker = nullptr; ///< like m_tracker
    TrackerPanel* m_tracker = nullptr; ///< owned by the inspector, shown inside the scroll area
    CompMaskTrackPanel* m_maskTrack = nullptr;
    CompMagicMaskPanel* m_magicMask = nullptr;
    CompRemovalPanel* m_removal = nullptr;
    PuppetPanel* m_puppet = nullptr;
    int m_openEdits = 0;
};

} // namespace kk
