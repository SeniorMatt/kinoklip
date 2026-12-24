// SPDX-License-Identifier: GPL-3.0-or-later
// SelectionModel — which clips (and keyframes) the user has selected.
#pragma once

#include "core/TimelineData.h"

#include <QObject>
#include <QSet>
#include <QString>
#include <QVector>

#include <cstdint>
#include <optional>

namespace kk {

/// A selected keyframe: clip, parameter path and clip-local frame.
struct KeyframeRef
{
    quint64 clipId = 0;
    QString paramPath; ///< e.g. "transform/posX", "audio/volumeDb", "effect/<id>/radius"
    int64_t frame = 0; ///< clip-local frame

    friend bool operator==(const KeyframeRef&, const KeyframeRef&) = default;
};

/// A selected transition: the clip holding it and which end (transitionIn / transitionOut).
struct TransitionRef
{
    quint64 clipId = 0;
    bool head = true; ///< ClipData::transitionIn (else transitionOut)

    friend bool operator==(const TransitionRef&, const TransitionRef&) = default;
};

/// Target of the viewer eyedropper: a Color parameter of an effect instance on a clip
/// (EffectRegistry ParamDescriptor::viewerPicker). clipId 0 = no eyedropper.
struct ColorPickTarget
{
    quint64 clipId = 0;
    quint64 effectId = 0; ///< EffectInstance::id
    QString key; ///< parameter key, e.g. "keyColor"

    [[nodiscard]] bool isActive() const { return clipId != 0; }
    friend bool operator==(const ColorPickTarget&, const ColorPickTarget&) = default;
};

/// The Keep / Remove brush of Background Removal (spec 375): the effect it paints on (clipId 0 =
/// off) and the settings of the next stroke.
struct MatteBrush
{
    quint64 clipId = 0;
    quint64 effectId = 0; ///< EffectInstance::id
    int tool = 0; ///< 0 keep, 1 remove, 2 erase
    int range = 1; ///< 0 this frame, 1 until the next correction, 2 whole clip
    double size = 0.05; ///< diameter, fraction of the picture width

    [[nodiscard]] bool isActive() const { return clipId != 0; }
    friend bool operator==(const MatteBrush&, const MatteBrush&) = default;
};

/// Holds the selected clip ids (ordered by selection time), selected keyframes and selected
/// timeline ruler markers.
/// Ids of clips that no longer exist are harmless; call prune() after big edits if needed.
/// Thread-safety: GUI thread only.
class SelectionModel : public QObject
{
    Q_OBJECT
public:
    /// Creates an empty selection.
    explicit SelectionModel(QObject* parent = nullptr);

    /// Selected clip ids in the order they were selected.
    [[nodiscard]] const QVector<quint64>& clips() const { return m_clips; }
    /// True if @p clipId is selected.
    [[nodiscard]] bool isSelected(quint64 clipId) const { return m_clips.contains(clipId); }
    /// True if no clip, keyframe, transition or marker is selected.
    [[nodiscard]] bool isEmpty() const
    {
        return m_clips.isEmpty() && m_keyframes.isEmpty() && !m_transition && m_markers.isEmpty();
    }
    /// Most recently selected clip (the one the Inspector shows), or 0.
    [[nodiscard]] quint64 currentClip() const { return m_clips.isEmpty() ? 0 : m_clips.back(); }

    /// Replaces the clip selection (also clears keyframes, the transition and markers).
    void setClips(const QVector<quint64>& clipIds);
    /// Selects exactly one clip (0 = clear).
    void selectClip(quint64 clipId)
    {
        setClips(clipId ? QVector<quint64> {clipId} : QVector<quint64> {});
    }
    /// Adds clips to the selection (keeps existing ones).
    void addClips(const QVector<quint64>& clipIds);
    /// Removes clips from the selection.
    void removeClips(const QVector<quint64>& clipIds);
    /// Adds @p clipId if unselected, removes it otherwise.
    void toggleClip(quint64 clipId);
    /// Drops every selected clip id not contained in @p existingIds.
    void prune(const QSet<quint64>& existingIds);

    /// Selected keyframes.
    [[nodiscard]] const QVector<KeyframeRef>& keyframes() const { return m_keyframes; }
    /// Replaces the keyframe selection.
    void setKeyframes(const QVector<KeyframeRef>& keys);

    /// The selected transition, if any. It is exclusive: selecting it clears the clips and
    /// keyframes, selecting or adding clips clears it (spec 13.10).
    [[nodiscard]] std::optional<TransitionRef> transition() const { return m_transition; }
    /// Selects only the transition @p ref (clipId 0 = clear the selection).
    void selectTransition(const TransitionRef& ref);

    /// The selected timeline ruler markers (copies; a marker is identified by its frame).
    /// Selected clips may stay selected with them; keyframes and a transition may not.
    [[nodiscard]] const QVector<Marker>& markers() const { return m_markers; }
    /// True if the ruler marker starting at @p frame is selected.
    [[nodiscard]] bool isMarkerSelected(int64_t frame) const;
    /// Replaces the marker selection, keeping the clips.
    void setMarkers(const QVector<Marker>& markers);
    /// Replaces the clip and the marker selection at once (the selection rectangle).
    void setClipsAndMarkers(const QVector<quint64>& clipIds, const QVector<Marker>& markers);
    /// Adds @p marker if unselected, removes it otherwise.
    void toggleMarker(const Marker& marker);
    /// Finds the selected markers again after the timeline's marker list changed to
    /// @p current: the same marker, else the only one with its name, colour, note and length
    /// (it moved), else the one on its frame (it was modified). Others are deselected.
    void syncMarkers(const QVector<Marker>& current);
    /// Deselects the markers only.
    void clearMarkers() { setMarkers({}); }

    /// Clears clips, keyframes, the transition and markers.
    void clear();

    /// The mask being edited (MaskData::id of a mask of the current clip; 0 = none). Set by
    /// the Inspector's Masks section and the viewer's mask overlay, which shows its handles.
    /// Independent of the clip selection: users check that the id belongs to the shown clip.
    [[nodiscard]] quint64 activeMask() const { return m_activeMask; }
    /// Sets activeMask() (emits activeMaskChanged() when it changes).
    void setActiveMask(quint64 maskId);
    /// The Transform or Feathered Crop effect being edited in the viewer (EffectInstance::id of
    /// an effect of the current clip; 0 = none). Set by the Inspector's effect groups, which
    /// show its handles; exclusive with activeMask() (a Mask effect's shape is a mask).
    [[nodiscard]] quint64 activeEffect() const { return m_activeEffect; }
    /// Sets activeEffect() (emits activeEffectChanged(); a non-zero id clears activeMask()).
    void setActiveEffect(quint64 effectId);

    /// The parameter the timeline viewer's eyedropper writes (set by the Inspector's picker
    /// button, cleared after a pick or with Esc). Independent of the clip selection.
    [[nodiscard]] const ColorPickTarget& colorPicker() const { return m_colorPicker; }
    /// Sets colorPicker() (emits colorPickerChanged() when it changes).
    void setColorPicker(const ColorPickTarget& target);
    [[nodiscard]] const MatteBrush& matteBrush() const { return m_matteBrush; }
    /// Sets matteBrush() (emits matteBrushChanged() when it changes); the size is clamped.
    void setMatteBrush(MatteBrush brush);

signals:
    /// The selection changed.
    void changed();
    /// activeMask() changed.
    void activeMaskChanged(quint64 maskId);
    /// activeEffect() changed.
    void activeEffectChanged(quint64 effectId);
    /// colorPicker() changed.
    void colorPickerChanged();
    /// matteBrush() changed.
    void matteBrushChanged();

private:
    QVector<quint64> m_clips;
    QVector<KeyframeRef> m_keyframes;
    QVector<Marker> m_markers;
    std::optional<TransitionRef> m_transition;
    quint64 m_activeMask = 0;
    quint64 m_activeEffect = 0;
    ColorPickTarget m_colorPicker;
    MatteBrush m_matteBrush;
};

} // namespace kk
