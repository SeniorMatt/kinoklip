// SPDX-License-Identifier: GPL-3.0-or-later
// InspectorPresets — saved Inspector values (GitHub issue 74). A preset keeps the values and
// the keyframes of one setting, one category (Transform, an effect, ...), one Inspector tab or
// a whole clip, and applies them to any clip in one undo step. Presets are global: they live
// in the user's settings, not in the project; a clip only remembers the ids of the presets it
// got (ClipData::presetIds), so Preferences > Presets can offer to update those clips when a
// preset is edited. Deleting a preset never touches a clip.
//
// Keyframes are clip-local frames, so a preset moves with the clip it is applied to.
#pragma once

#include "core/EffectRegistry.h"
#include "core/TimelineData.h"
#include "ui/inspector/ParamAccess.h"

#include <QJsonObject>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QVector>

#include <functional>
#include <optional>

namespace kk::inspectorpresets {

/// How much of the Inspector a preset covers.
enum class Level {
    Setting, ///< one parameter (Zoom X)
    Category, ///< one section (Transform, Cropping, one effect, one transition, Equalizer)
    Tab, ///< one Inspector tab (Video, Audio, Effects, Title, Transition)
    Clip ///< every tab
};

/// Stable id of @p level in files ("setting", "category", "tab", "clip") and back.
[[nodiscard]] QString levelId(Level level);
[[nodiscard]] Level levelFromId(const QString& id);

/// Target text of a tab level preset ("video" ... "transition") and of a clip level preset.
[[nodiscard]] QString tabTarget(int tab);
inline const QString kClipTarget = QStringLiteral("clip");

/// One stored parameter of a built-in section (Transform, Audio, Title ...) or, for a Setting
/// level preset, of an effect or transition.
struct Entry
{
    ParamScope scope = ParamScope::Transform;
    /// Effect scope: the effect type; transition scopes: the transition type; else empty.
    QString owner;
    /// Effect scope: which instance of @p owner on the clip (0 = the first); TitleLayer: the
    /// layer id.
    quint64 ordinal = 0;
    /// EffectRegistry id of the Inspector section the parameter is shown in.
    QString group;
    QString key;
    std::optional<AnimatedValue> value; ///< scalar (value and keys); nullopt = at the default
    std::optional<QVariant> staticValue; ///< static value; nullopt = at the default

    friend bool operator==(const Entry&, const Entry&) = default;
};

/// Bits of Preset::stacks: the effect stack(s) a Tab or Clip level preset replaces.
inline constexpr int kVideoStack = 1;
inline constexpr int kAudioStack = 2;

struct Preset
{
    QString id; ///< unique, assigned by Store::add()
    QString name;
    Level level = Level::Setting;
    /// What the preset is for, so a button only lists its own presets: Setting "<group>:<key>"
    /// (effects: "effect:<type>:<key>"), Category "<group>" / "effect:<type>" / "transitionIn" /
    /// "transitionOut", Tab "video" ... "transition", Clip "clip".
    QString target;
    QVector<Entry> entries;
    /// Effects (ClipData::effects) and transitions the preset carries; its other members are
    /// unused. A Category preset of an effect has exactly one effect and no stacks.
    ClipData shell;
    int stacks = 0; ///< kVideoStack | kAudioStack: the stacks the preset replaces
    /// Category preset of an effect: which instance of its type it came from.
    int effectOrdinal = 0;

    friend bool operator==(const Preset&, const Preset&) = default;
};

[[nodiscard]] QJsonObject toJson(const Preset& preset);
[[nodiscard]] std::optional<Preset> fromJson(const QJsonObject& json);

/// The global list of presets, kept in QSettings ("inspector/presets"). Every change is stored
/// at once and announced with changed().
class Store : public QObject
{
    Q_OBJECT
public:
    static Store& instance();

    [[nodiscard]] const QVector<Preset>& presets() const { return m_presets; }
    [[nodiscard]] const Preset* find(const QString& id) const;
    /// Presets for a button: @p level and @p target equal, sorted by name.
    [[nodiscard]] QVector<Preset> matching(Level level, const QString& target) const;
    /// Adds @p preset under a new id (any id it has is replaced); a name that is empty or
    /// taken gets a number. Returns the id.
    QString add(Preset preset);
    /// Replaces the preset with the same id; false if there is none.
    bool update(const Preset& preset);
    /// Deletes the preset; clips that used it keep their values. False if there is none.
    bool remove(const QString& id);
    bool rename(const QString& id, const QString& name);
    /// Reads the list again from the settings (a restart; tests).
    void reload();
    /// Forgets every preset in memory and in the settings (tests).
    void clear();

signals:
    void changed();

private:
    Store();
    void save();
    [[nodiscard]] QString uniqueName(const QString& name, const QString& exceptId) const;

    QVector<Preset> m_presets;
};

// ---- Saving ----

/// Collects the values of one clip into a Preset.
class Builder
{
public:
    Builder(Level level, const QString& target);

    /// One parameter @p ref of @p clip, shown in the section @p group.
    void addParam(const ClipData& clip, const ParamRef& ref, const QString& group);
    /// Every parameter (hidden ones too) of descriptor @p desc stored at @p scope / @p effectId
    /// of @p clip.
    void addSection(const ClipData& clip, const EffectDescriptor& desc, ParamScope scope,
        quint64 effectId = 0);
    /// Effect @p effectId of @p clip as one effect (a Category preset).
    void addEffect(const ClipData& clip, quint64 effectId);
    /// The effect stack of @p category (VideoEffect or AudioEffect) of @p clip.
    void addStack(const ClipData& clip, EffectCategory category);
    /// The transition at the head or tail of @p clip.
    void addTransition(const ClipData& clip, bool head);

    [[nodiscard]] bool isEmpty() const;
    /// The preset (no id, no name).
    [[nodiscard]] Preset take();

private:
    Preset m_preset;
};

// ---- Applying ----

/// The clips a preset is applied to: the video part and the audio part of one item (either
/// may be null). An audio-only clip is `audio`.
struct Target
{
    ClipData* video = nullptr;
    ClipData* audio = nullptr;
};

struct Options
{
    /// The transitions go to the audio clip of a linked pair (the Audio Transitions section).
    bool audioTransitions = false;
    /// >= 0: apply Effect parameters and a single effect to this instance of the type (the
    /// instance the button was on) instead of the one the preset came from.
    int effectOrdinal = -1;
    /// Items a link higher in the hierarchy holds: they keep the clip's values (updates).
    QStringList keepVideo, keepAudio;
};

struct Result
{
    bool changed = false; ///< something on the clips differs afterwards
    QStringList notes; ///< what was skipped and why ("Effect X is not installed")
};

/// Applies @p preset to @p target. New effect instances take ids from @p data. The ids of the
/// clips it covers are linked to the preset (ClipData::presetIds / presetLinks): one preset per
/// setting, category, tab and clip, the last one applied. result.changed counts the link.
Result apply(const Preset& preset, Target target, TimelineData& data, const Options& options = {});

/// The item @p clipId belongs to: a video clip with its linked audio clip, or an audio clip
/// with no video partner (the Inspector's rule). Ids are 0 when absent.
struct Item
{
    quint64 video = 0;
    quint64 audio = 0;
};
[[nodiscard]] Item itemOf(const TimelineData& data, quint64 clipId);

/// Applies @p preset to the items of @p clipIds (a linked pair counts once). Returns the
/// combined result; changed is false when nothing changed.
Result applyToClips(const Preset& preset, TimelineData& data, const QVector<quint64>& clipIds,
    const Options& options = {});

// ---- Links (spec 344) ----

/// Category targets of the Transition tab's "Video Transitions" / "Audio Transitions" sections:
/// In and Out together.
inline const QString kVideoTransitionsTarget = QStringLiteral("videoTransitions");
inline const QString kAudioTransitionsTarget = QStringLiteral("audioTransitions");

/// True if @p clip is still linked to preset @p presetId at @p level for @p target; an effect's
/// setting or category is told apart by @p effectOrdinal (which instance of its type).
[[nodiscard]] bool isLinked(const ClipData& clip, const QString& presetId, Level level,
    const QString& target, int effectOrdinal = -1);

/// Every clip of @p data still linked to @p presetId.
[[nodiscard]] QVector<quint64> clipsUsing(const TimelineData& data, const QString& presetId);

/// Applies @p preset again to every clip linked to it, leaving alone what a clip has linked
/// higher up (setting before category before tab before clip). Returns the number of clips.
int updateClipsUsing(const Preset& preset, TimelineData& data);

// ---- Updating clips after a preset was edited (Preferences > Presets) ----

/// How the Presets page reaches the open project: counts the clips that carry a preset id and
/// applies an edited preset to them in one undo step (the application installs this in main()).
struct ClipHooks
{
    std::function<int(const QString& presetId)> count;
    std::function<int(const Preset& preset)> update;
};
void setClipHooks(ClipHooks hooks);
[[nodiscard]] const ClipHooks& clipHooks();

// ---- The Presets page: a preset as a clip the Inspector rows can edit ----

/// A preset's values on a stand-in clip (id 1, long enough for any key), so the Inspector's
/// rows can show and change them.
[[nodiscard]] ClipData standIn(const Preset& preset);
/// Writes the values of @p clip (an edited stand-in) back into @p preset.
void readBack(Preset& preset, const ClipData& clip);

/// One section the Presets page shows for a preset.
struct Section
{
    QString title;
    QString descriptorId; ///< EffectRegistry id of the parameters (a transition: its type)
    ParamScope scope = ParamScope::Transform;
    quint64 effectId = 0; ///< on the stand-in clip: the effect instance
    QStringList keys; ///< the parameters shown; empty = all of the descriptor
    bool transitionDuration = false; ///< add the Duration row (transitions)
};
[[nodiscard]] QVector<Section> sections(const Preset& preset);

/// Which instance of its type effect @p effectId is on @p clip (0 = the first).
[[nodiscard]] int effectOrdinal(const ClipData& clip, quint64 effectId);
/// Target text of a Setting level preset made of @p entry.
[[nodiscard]] QString settingTarget(const Entry& entry);

/// Human name of a level ("Setting", "Category", "Tab", "Clip").
[[nodiscard]] QString levelName(Level level);

} // namespace kk::inspectorpresets
