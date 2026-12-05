// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/color/ColorMotionEffects.h"

#include "core/EditOps.h"
#include "core/EffectInstance.h"
#include "core/EffectRegistry.h"
#include "core/Project.h"
#include "core/Timeline.h"
#include "core/VideoEffectKeys.h"
#include "ui/color/ColorSession.h"
#include "ui/common/VimRowOps.h"
#include "ui/inspector/ValueField.h"

#include <QComboBox>
#include <QGridLayout>
#include <QLabel>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>
#include <functional>

namespace kk {

namespace {

const EffectInstance* findEffect(const ClipData* clip, const char* type)
{
    if (!clip)
        return nullptr;
    for (const EffectInstance& e : clip->effects)
        if (e.type == QLatin1String(type))
            return &e;
    return nullptr;
}

ValueField* percentField(QWidget* parent, const QString& name, double lo, double hi, int decimals,
    double step, const QString& tip)
{
    auto* f = new ValueField(parent);
    f->setObjectName(name);
    f->setRange(lo, hi);
    f->setStep(step);
    f->setDecimals(decimals);
    f->setToolTip(tip);
    return f;
}

} // namespace

MotionEffectsPanel::MotionEffectsPanel(ColorSession* session, Project* project, QWidget* parent)
    : QWidget(parent)
    , m_session(session)
    , m_project(project)
{
    markVimForm(this);
    setObjectName(QStringLiteral("MotionEffectsPanel"));
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(6, 2, 6, 4);
    layout->setSpacing(3);
    auto* grid = new QGridLayout;
    grid->setHorizontalSpacing(8);
    grid->setVerticalSpacing(3);
    int row = 0;
    auto heading = [&](const QString& text) {
        auto* l = new QLabel(text, this);
        l->setProperty("kkSection", true);
        QFont f = l->font();
        f.setBold(true);
        l->setFont(f);
        grid->addWidget(l, row++, 0, 1, 2);
    };
    auto addRow = [&](const QString& label, QWidget* w) {
        grid->addWidget(new QLabel(label, this), row, 0);
        grid->addWidget(w, row++, 1);
    };
    heading(tr("Temporal Noise Reduction"));
    m_frames = percentField(this, QStringLiteral("MotionFrames"), 0, 2, 0, 1,
        tr("Frames each side that are averaged in (0 switches it off)"));
    addRow(tr("Frames"), m_frames);
    m_luma = percentField(this, QStringLiteral("MotionLuma"), 1, 100, 0, 1,
        tr("How much a pixel may change in brightness and still count as the same picture"));
    addRow(tr("Luma Threshold"), m_luma);
    m_chroma = percentField(this, QStringLiteral("MotionChroma"), 1, 100, 0, 1,
        tr("How much a pixel may change in colour and still count as the same picture"));
    addRow(tr("Chroma Threshold"), m_chroma);
    m_blend = percentField(this, QStringLiteral("MotionBlend"), 0, 100, 0, 1,
        tr("How much of the result replaces the original"));
    addRow(tr("Blend"), m_blend);
    heading(tr("Spatial Noise Reduction"));
    m_mode = new QComboBox(this);
    m_mode->setObjectName(QStringLiteral("MotionSpatialMode"));
    m_mode->addItem(tr("Faster"), fxchoice::NrFaster);
    m_mode->addItem(tr("Better"), fxchoice::NrBetter);
    m_mode->setToolTip(tr("Better filters twice for cleaner flat areas; Faster once"));
    addRow(tr("Mode"), m_mode);
    m_radius = percentField(this, QStringLiteral("MotionRadius"), 1, 4, 1, 0.1,
        tr("How far around a pixel the filter looks"));
    addRow(tr("Radius"), m_radius);
    m_strength = percentField(this, QStringLiteral("MotionStrength"), 0, 100, 0, 1,
        tr("How much noise is taken out (0 switches it off)"));
    addRow(tr("Threshold"), m_strength);
    grid->setColumnStretch(2, 1);
    layout->addLayout(grid);
    m_note = new QLabel(this);
    m_note->setObjectName(QStringLiteral("MotionNote"));
    m_note->setWordWrap(true);
    layout->addWidget(m_note);
    layout->addStretch(1);

    const QString temporal = QString::fromLatin1(fxid::TemporalNoiseReduction);
    connect(m_frames, &ValueField::valueCommitted, this, [this, temporal](double v) {
        if (m_refreshing)
            return;
        if (v < 0.5)
            remove(temporal, tr("Temporal Noise Reduction Off"));
        else
            edit(temporal, tr("Temporal Noise Reduction"), true,
                [v](EffectInstance& e) { e.params.setBase(fxkeys::FrameWindow, std::round(v)); });
    });
    auto bindTemporal = [this, temporal](ValueField* f, const QString& key, const QString& label) {
        connect(f, &ValueField::valueCommitted, this, [this, temporal, key, label](double v) {
            if (!m_refreshing)
                edit(temporal, label, true,
                    [key, v](EffectInstance& e) { e.params.setBase(key, v); });
        });
    };
    bindTemporal(m_luma, fxkeys::Threshold, tr("Temporal Luma Threshold"));
    bindTemporal(m_chroma, fxkeys::ChromaThreshold, tr("Temporal Chroma Threshold"));
    bindTemporal(m_blend, fxkeys::Amount, tr("Temporal Noise Reduction Blend"));
    const QString spatial = QString::fromLatin1(fxid::NoiseReduction);
    connect(m_strength, &ValueField::valueCommitted, this, [this, spatial](double v) {
        if (m_refreshing)
            return;
        if (v <= 0.0)
            remove(spatial, tr("Spatial Noise Reduction Off"));
        else
            edit(spatial, tr("Spatial Noise Reduction"), true,
                [v](EffectInstance& e) { e.params.setBase(fxkeys::Strength, v); });
    });
    connect(m_radius, &ValueField::valueCommitted, this, [this, spatial](double v) {
        if (!m_refreshing)
            edit(spatial, tr("Spatial Noise Reduction Radius"), true,
                [v](EffectInstance& e) { e.params.setBase(fxkeys::Radius, v); });
    });
    connect(m_mode, &QComboBox::activated, this, [this, spatial](int index) {
        const QString mode = m_mode->itemData(index).toString();
        if (!m_refreshing)
            edit(spatial, tr("Spatial Noise Reduction Mode"), true,
                [mode](EffectInstance& e) { e.params.setStatic(fxkeys::Mode, mode); });
    });
    if (m_session) {
        connect(m_session, &ColorSession::gradeChanged, this, &MotionEffectsPanel::refresh);
        connect(m_session, &ColorSession::clipChanged, this, &MotionEffectsPanel::refresh);
    }
    if (m_project)
        connect(m_project->timeline(), &Timeline::changed, this, &MotionEffectsPanel::refresh);
    refresh();
}

void MotionEffectsPanel::refresh()
{
    m_refreshing = true;
    const quint64 id = m_session ? m_session->clipId() : 0;
    const ClipData* clip = id ? editops::clipById(m_project->timeline()->data(), id) : nullptr;
    const EffectInstance* t = findEffect(clip, fxid::TemporalNoiseReduction);
    const EffectInstance* s = findEffect(clip, fxid::NoiseReduction);
    const bool on = clip != nullptr;
    for (QWidget* w : {static_cast<QWidget*>(m_frames), static_cast<QWidget*>(m_luma),
             static_cast<QWidget*>(m_chroma), static_cast<QWidget*>(m_blend),
             static_cast<QWidget*>(m_mode), static_cast<QWidget*>(m_radius),
             static_cast<QWidget*>(m_strength)})
        w->setEnabled(on);
    m_frames->setValue(t && t->enabled ? t->params.value(fxkeys::FrameWindow, 0, 1) : 0);
    m_luma->setValue(t ? t->params.value(fxkeys::Threshold, 0, 20) : 20);
    m_chroma->setValue(t ? t->params.value(fxkeys::ChromaThreshold, 0, 30) : 30);
    m_blend->setValue(t ? t->params.value(fxkeys::Amount, 0, 100) : 100);
    m_strength->setValue(s && s->enabled ? s->params.value(fxkeys::Strength, 0, 40) : 0);
    m_radius->setValue(s ? s->params.value(fxkeys::Radius, 0, 2) : 2);
    const QString mode = s ? s->params.statics.value(fxkeys::Mode, fxchoice::NrFaster).toString()
                           : fxchoice::NrFaster;
    m_mode->setCurrentIndex(std::max(0, m_mode->findData(mode)));
    m_note->setText(on
            ? tr("These are the clip's own effects, also in the Inspector. They act on "
                 "the whole clip, before the grade.")
            : tr("Open a clip to reduce its noise (not available for the timeline grade)."));
    m_refreshing = false;
}

bool MotionEffectsPanel::edit(const QString& type, const QString& label, bool add,
    const std::function<void(EffectInstance&)>& change)
{
    const quint64 id = m_session ? m_session->clipId() : 0;
    if (!id || !m_project)
        return false;
    if (!editops::clipById(m_project->timeline()->data(), id))
        return false;
    m_project->beginEdit(label);
    TimelineData& data = m_project->timeline()->mutableData();
    ClipData* clip = editops::clipById(data, id);
    EffectInstance* found = nullptr;
    if (clip)
        for (EffectInstance& e : clip->effects)
            if (e.type == type) {
                found = &e;
                break;
            }
    if (!found && add && clip) {
        clip->effects.append(EffectRegistry::instance().createEffect(type, data.allocateId()));
        found = &clip->effects.last();
    }
    if (!found) {
        m_project->cancelEdit();
        return false;
    }
    const EffectInstance before = *found;
    found->enabled = true;
    change(*found);
    if (*found == before) {
        m_project->cancelEdit();
        return false;
    }
    m_project->endEdit();
    return true;
}

bool MotionEffectsPanel::remove(const QString& type, const QString& label)
{
    const quint64 id = m_session ? m_session->clipId() : 0;
    if (!id || !m_project)
        return false;
    const ClipData* current = editops::clipById(m_project->timeline()->data(), id);
    if (!current || !findEffect(current, type.toLatin1().constData()))
        return false;
    m_project->beginEdit(label);
    ClipData* clip = editops::clipById(m_project->timeline()->mutableData(), id);
    clip->effects.erase(std::remove_if(clip->effects.begin(), clip->effects.end(),
                            [&](const EffectInstance& e) { return e.type == type; }),
        clip->effects.end());
    m_project->endEdit();
    return true;
}

void MotionEffectsPanel::resetAll()
{
    remove(QString::fromLatin1(fxid::TemporalNoiseReduction), tr("Reset Motion Effects"));
    remove(QString::fromLatin1(fxid::NoiseReduction), tr("Reset Motion Effects"));
}

} // namespace kk
