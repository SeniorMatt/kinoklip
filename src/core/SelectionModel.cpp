// SPDX-License-Identifier: GPL-3.0-or-later
// SelectionModel implementation.
#include "core/SelectionModel.h"

#include <algorithm>

namespace kk {

SelectionModel::SelectionModel(QObject* parent)
    : QObject(parent)
{ }

void SelectionModel::setClips(const QVector<quint64>& clipIds)
{
    QVector<quint64> unique;
    for (quint64 id : clipIds) {
        if (id != 0 && !unique.contains(id))
            unique.append(id);
    }
    if (unique == m_clips && m_keyframes.isEmpty() && !m_transition && m_markers.isEmpty())
        return;
    m_clips = unique;
    m_keyframes.clear();
    m_transition.reset();
    m_markers.clear();
    emit changed();
}

bool SelectionModel::isMarkerSelected(int64_t frame) const
{
    return std::any_of(m_markers.cbegin(), m_markers.cend(),
        [frame](const Marker& m) { return m.frame == frame; });
}

void SelectionModel::setMarkers(const QVector<Marker>& markers)
{
    setClipsAndMarkers(m_clips, markers);
}

void SelectionModel::setClipsAndMarkers(
    const QVector<quint64>& clipIds, const QVector<Marker>& markers)
{
    QVector<quint64> unique;
    for (quint64 id : clipIds) {
        if (id != 0 && !unique.contains(id))
            unique.append(id);
    }
    const bool drop = !markers.isEmpty() && (!m_keyframes.isEmpty() || m_transition);
    if (unique == m_clips && markers == m_markers && !drop)
        return;
    if (drop || unique != m_clips) {
        m_keyframes.clear();
        m_transition.reset();
    }
    m_clips = unique;
    m_markers = markers;
    emit changed();
}

void SelectionModel::toggleMarker(const Marker& marker)
{
    QVector<Marker> markers = m_markers;
    if (markers.removeIf([&](const Marker& m) { return m.frame == marker.frame; }) == 0)
        markers.append(marker);
    setMarkers(markers);
}

void SelectionModel::syncMarkers(const QVector<Marker>& current)
{
    if (m_markers.isEmpty())
        return;
    QVector<int> found(m_markers.size(), -1);
    QVector<bool> used(current.size(), false);
    const auto take = [&](qsizetype i, qsizetype j) {
        found[i] = int(j);
        used[j] = true;
    };
    const auto sameContent = [](const Marker& a, const Marker& b) {
        return a.name == b.name && a.color == b.color && a.note == b.note
            && a.duration == b.duration;
    };
    for (qsizetype i = 0; i < m_markers.size(); ++i) {
        const qsizetype j = current.indexOf(m_markers[i]);
        if (j >= 0 && !used[j])
            take(i, j);
    }
    for (qsizetype i = 0; i < m_markers.size(); ++i) {
        if (found[i] >= 0)
            continue;
        qsizetype only = -1;
        int matches = 0;
        for (qsizetype j = 0; j < current.size(); ++j) {
            if (!used[j] && sameContent(current[j], m_markers[i])) {
                only = j;
                ++matches;
            }
        }
        if (matches == 1)
            take(i, only);
    }
    for (qsizetype i = 0; i < m_markers.size(); ++i) {
        for (qsizetype j = 0; found[i] < 0 && j < current.size(); ++j) {
            if (!used[j] && current[j].frame == m_markers[i].frame)
                take(i, j);
        }
    }
    QVector<Marker> next;
    for (const int j : std::as_const(found)) {
        if (j >= 0)
            next.append(current[j]);
    }
    setMarkers(next);
}

void SelectionModel::addClips(const QVector<quint64>& clipIds)
{
    bool modified = false;
    if (m_transition && !clipIds.isEmpty()) {
        m_transition.reset();
        modified = true;
    }
    for (quint64 id : clipIds) {
        if (id != 0 && !m_clips.contains(id)) {
            m_clips.append(id);
            modified = true;
        }
    }
    if (modified)
        emit changed();
}

void SelectionModel::removeClips(const QVector<quint64>& clipIds)
{
    const qsizetype removed = m_clips.removeIf([&](quint64 id) { return clipIds.contains(id); });
    if (removed > 0)
        emit changed();
}

void SelectionModel::toggleClip(quint64 clipId)
{
    if (isSelected(clipId))
        removeClips({clipId});
    else
        addClips({clipId});
}

void SelectionModel::prune(const QSet<quint64>& existingIds)
{
    const qsizetype removed
        = m_clips.removeIf([&](quint64 id) { return !existingIds.contains(id); });
    const qsizetype removedKeys = m_keyframes.removeIf(
        [&](const KeyframeRef& k) { return !existingIds.contains(k.clipId); });
    const bool transitionGone = m_transition && !existingIds.contains(m_transition->clipId);
    if (transitionGone)
        m_transition.reset();
    if (removed > 0 || removedKeys > 0 || transitionGone)
        emit changed();
}

void SelectionModel::setKeyframes(const QVector<KeyframeRef>& keys)
{
    if (keys == m_keyframes)
        return;
    m_keyframes = keys;
    if (!keys.isEmpty())
        m_markers.clear(); // Delete acts on the keys then
    emit changed();
}

void SelectionModel::selectTransition(const TransitionRef& ref)
{
    if (ref.clipId == 0) {
        clear();
        return;
    }
    if (m_transition == ref && m_clips.isEmpty() && m_keyframes.isEmpty() && m_markers.isEmpty())
        return;
    m_clips.clear();
    m_keyframes.clear();
    m_markers.clear();
    m_transition = ref;
    emit changed();
}

void SelectionModel::setActiveMask(quint64 maskId)
{
    if (maskId != 0)
        setActiveEffect(0);
    if (m_activeMask == maskId)
        return;
    m_activeMask = maskId;
    emit activeMaskChanged(maskId);
}

void SelectionModel::setActiveEffect(quint64 effectId)
{
    if (effectId != 0)
        setActiveMask(0);
    if (m_activeEffect == effectId)
        return;
    m_activeEffect = effectId;
    emit activeEffectChanged(effectId);
}

void SelectionModel::setColorPicker(const ColorPickTarget& target)
{
    if (m_colorPicker == target)
        return;
    m_colorPicker = target;
    emit colorPickerChanged();
}

void SelectionModel::setMatteBrush(MatteBrush brush)
{
    brush.size = std::clamp(brush.size, 0.005, 0.5);
    if (m_matteBrush == brush)
        return;
    m_matteBrush = brush;
    emit matteBrushChanged();
}

void SelectionModel::clear()
{
    if (isEmpty())
        return;
    m_clips.clear();
    m_keyframes.clear();
    m_transition.reset();
    m_markers.clear();
    emit changed();
}

} // namespace kk
