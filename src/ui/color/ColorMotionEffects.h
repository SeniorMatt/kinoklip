// SPDX-License-Identifier: GPL-3.0-or-later
// ColorMotionEffects — the Motion Effects palette of the Color page (spec 228): temporal and
// spatial Noise Reduction of the open clip. Temporal Noise Reduction averages each pixel with the
// same pixel of the frames around it where they agree (Frames 1 or 2 each side, Luma and Chroma
// Threshold, Blend); Spatial Noise Reduction is an edge-preserving filter (Mode Faster / Better,
// Radius, Strength). Both are the clip's own video effects ("Temporal Noise Reduction" and
// "Noise Reduction", in the Effects library and the Inspector too): the palette finds or adds them
// on the open clip, one undo step per edit, and a Frames / Strength of 0 removes the effect.
// Not limited by windows or qualifiers (the effects work on the whole clip).
// Thread-safety: GUI thread.
#pragma once

#include <QPointer>
#include <QWidget>

class QComboBox;
class QLabel;

namespace kk {

class ColorSession;
class Project;
class ValueField;
struct EffectInstance;

class MotionEffectsPanel : public QWidget
{
    Q_OBJECT
public:
    MotionEffectsPanel(ColorSession* session, Project* project, QWidget* parent = nullptr);

    [[nodiscard]] ValueField* framesField() const { return m_frames; }
    [[nodiscard]] ValueField* lumaField() const { return m_luma; }
    [[nodiscard]] ValueField* chromaField() const { return m_chroma; }
    [[nodiscard]] ValueField* blendField() const { return m_blend; }
    [[nodiscard]] QComboBox* spatialModeBox() const { return m_mode; }
    [[nodiscard]] ValueField* radiusField() const { return m_radius; }
    [[nodiscard]] ValueField* strengthField() const { return m_strength; }
    /// Removes both Noise Reduction effects from the open clip (the palette bar's Reset).
    void resetAll();

private:
    /// Edits the first effect of @p type on the open clip, adding it first when @p add; @p edit
    /// sets its parameters. One undo step named @p label. False if nothing changed.
    bool edit(const QString& type, const QString& label, bool add,
        const std::function<void(EffectInstance&)>& edit);
    bool remove(const QString& type, const QString& label);
    void refresh();

    QPointer<ColorSession> m_session;
    Project* m_project = nullptr;
    ValueField* m_frames = nullptr;
    ValueField* m_luma = nullptr;
    ValueField* m_chroma = nullptr;
    ValueField* m_blend = nullptr;
    QComboBox* m_mode = nullptr;
    ValueField* m_radius = nullptr;
    ValueField* m_strength = nullptr;
    QLabel* m_note = nullptr;
    bool m_refreshing = false;
};

} // namespace kk
