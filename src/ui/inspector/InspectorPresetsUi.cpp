// SPDX-License-Identifier: GPL-3.0-or-later
// The preset buttons and popups of the InspectorPanel (GitHub issue 74): one button per row
// (Setting), per section header (Category), per tab (Tab) and one for the clip (Clip).
#include "core/EditOps.h"
#include "core/Project.h"
#include "core/SelectionModel.h"
#include "core/Timeline.h"
#include "ui/common/AppContext.h"
#include "ui/inspector/InspectorPanel.h"
#include "ui/inspector/InspectorGlyphs.h"
#include "ui/inspector/ParamGroupBox.h"
#include "ui/inspector/ParamRows.h"

#include <QHBoxLayout>
#include <QInputDialog>
#include <QLineEdit>
#include <QMainWindow>
#include <QMenu>
#include <QStatusBar>
#include <QToolButton>
#include <QVBoxLayout>

#include <algorithm>

namespace kk {

namespace {

namespace ip = inspectorpresets;

constexpr int kTabCountForPresets = InspectorPanel::TransitionTab + 1;
constexpr quint64 kVirtualClipBits = (quint64(1) << 62) | (quint64(1) << 63);

bool isVirtualClip(quint64 clipId)
{
    return (clipId & kVirtualClipBits) != 0;
}

/// Scopes whose data belongs to a clip alone (shapes, node graphs): no presets.
bool presetScopeAllowed(ParamScope scope)
{
    return scope != ParamScope::Mask && scope != ParamScope::CompNode;
}

} // namespace

bool InspectorPanel::supportsPresets(const ParamRef& ref) const
{
    return !isVirtualClip(ref.clipId) && presetScopeAllowed(ref.scope);
}

void InspectorPanel::showPresetMenu(const ParamRef& ref, const ParamDescriptor&, QWidget* anchor)
{
    PresetScope scope;
    scope.level = ip::Level::Setting;
    scope.ref = ref;
    QMenu* menu = presetMenu(scope);
    menu->exec(anchor->mapToGlobal(QPoint(0, anchor->height())));
    delete menu;
}

QToolButton* InspectorPanel::makePresetButton(
    QWidget* parent, const PresetScope& scope, const QString& tip)
{
    auto* button = new QToolButton(parent);
    button->setObjectName(QStringLiteral("PresetButton"));
    button->setAutoRaise(true);
    button->setIcon(inspectorGlyph(InspectorGlyph::Preset));
    button->setIconSize(QSize(14, 14));
    button->setFixedSize(20, 20);
    button->setToolTip(tip);
    button->setFocusPolicy(Qt::NoFocus);
    button->setProperty("vimSkip", true); // tab and clip buttons are no rows of the Vim form
    connect(button, &QToolButton::clicked, this, [this, button, scope] {
        QMenu* menu = presetMenu(scope);
        menu->exec(button->mapToGlobal(QPoint(0, button->height())));
        delete menu;
    });
    return button;
}

void InspectorPanel::addGroupPresetButton(int index)
{
    if (index < 0 || index >= m_groups.size() || isVirtualClip(m_groupClip[index]))
        return;
    const GroupMeta& meta = m_groupMeta[index];
    if (meta.descriptorId.isEmpty() || !presetScopeAllowed(meta.scope))
        return;
    PresetScope scope;
    scope.level = ip::Level::Category;
    scope.group = index;
    ParamGroupBox* group = m_groups[index];
    QToolButton* button = group->addHeaderButton(InspectorGlyph::Preset,
        tr("Presets for %1: save its values and keys, or apply a saved set").arg(group->title()));
    button->setObjectName(QStringLiteral("PresetButton"));
    connect(button, &QToolButton::clicked, this, [this, button, scope] {
        QMenu* menu = presetMenu(scope);
        menu->exec(button->mapToGlobal(QPoint(0, button->height())));
        delete menu;
    });
}

void InspectorPanel::addTabPresetButtons()
{
    m_tabPreset = QVector<QPointer<QToolButton>>(kTabCountForPresets);
    const ClipData* c = clip(m_clipId);
    m_clipPreset->setVisible(c != nullptr);
    if (!c)
        return;
    for (int tab = 0; tab < kTabCountForPresets; ++tab) {
        bool has = false;
        for (int i = 0; i < m_groups.size(); ++i)
            has = has || (m_groupMeta[i].tab == tab && !isVirtualClip(m_groupClip[i]));
        // The Effects tab can take a stack even while it is empty.
        if (tab == EffectsTab)
            has = c->kind != ClipKind::Subtitle;
        if (!has)
            continue;
        auto* row = new QWidget;
        row->setObjectName(QStringLiteral("InspectorTabPresetRow"));
        auto* layout = new QHBoxLayout(row);
        layout->setContentsMargins(8, 2, 6, 0);
        layout->addStretch(1);
        PresetScope scope;
        scope.level = ip::Level::Tab;
        scope.tab = tab;
        QToolButton* button = makePresetButton(row, scope,
            tr("%1 tab presets: save everything on this tab, or apply a saved set")
                .arg(m_tabs->tabText(tab)));
        button->setObjectName(QStringLiteral("TabPresetButton"));
        layout->addWidget(button);
        tabLayout(Tab(tab))->insertWidget(0, row);
        m_tabPreset[tab] = button;
    }
}

QToolButton* InspectorPanel::tabPresetButton(int tab) const
{
    return tab >= 0 && tab < m_tabPreset.size() ? m_tabPreset[tab].data() : nullptr;
}

InspectorPanel::PresetRequest InspectorPanel::presetRequest(const PresetScope& scope) const
{
    PresetRequest req;
    const ClipData* shown = clip(m_clipId);
    if (!shown)
        return req;
    const EffectRegistry& registry = EffectRegistry::instance();
    ip::Builder builder(scope.level, {});

    // Everything of the Inspector tab @p tab, built-in sections, effect stacks, transitions.
    const auto addTab = [&](int tab) {
        for (int i = 0; i < m_groups.size(); ++i) {
            const GroupMeta& meta = m_groupMeta[i];
            if (meta.tab != tab || meta.descriptorId.isEmpty() || isVirtualClip(m_groupClip[i]))
                continue;
            if (meta.scope == ParamScope::Effect || meta.scope == ParamScope::TransitionIn
                || meta.scope == ParamScope::TransitionOut || !presetScopeAllowed(meta.scope))
                continue;
            const ClipData* c = clip(m_groupClip[i]);
            const EffectDescriptor* d = registry.find(meta.descriptorId);
            if (c && d)
                builder.addSection(*c, *d, meta.scope, meta.effectId);
        }
        if (tab == EffectsTab) {
            if (m_structure.onVideoTrack) {
                builder.addStack(*shown, EffectCategory::VideoEffect);
                if (m_audioClipId && m_audioClipId != m_clipId) {
                    if (const ClipData* audio = clip(m_audioClipId))
                        builder.addStack(*audio, EffectCategory::AudioEffect);
                }
            } else {
                builder.addStack(*shown, EffectCategory::AudioEffect);
            }
        } else if (tab == TransitionTab) {
            builder.addTransition(*shown, true);
            builder.addTransition(*shown, false);
        }
    };

    switch (scope.level) {
    case ip::Level::Setting: {
        const ClipData* c = clip(scope.ref.clipId);
        if (!c || isVirtualClip(scope.ref.clipId) || !presetScopeAllowed(scope.ref.scope))
            return req;
        QString group;
        for (int i = 0; i < m_groups.size() && req.what.isEmpty(); ++i) {
            for (const ParamRow* row : m_groups[i]->rows()) {
                if (row->ref() == scope.ref) {
                    group = m_groupMeta[i].descriptorId;
                    req.what = row->descriptor().label;
                    break;
                }
            }
        }
        if (req.what.isEmpty())
            req.what = scope.ref.key;
        req.clips = {scope.ref.clipId};
        req.audioTransitions = (scope.ref.scope == ParamScope::TransitionIn
                                   || scope.ref.scope == ParamScope::TransitionOut)
            && trackTypeOfClip(scope.ref.clipId) == TrackType::Audio;
        builder.addParam(*c, scope.ref, group);
        req.preset = builder.take();
        if (req.preset.entries.isEmpty())
            return {};
        req.preset.target = ip::settingTarget(req.preset.entries.first());
        if (scope.ref.scope == ParamScope::Effect)
            req.effectOrdinal = ip::effectOrdinal(*c, scope.ref.effectId);
        return req;
    }
    case ip::Level::Category: {
        if (scope.sectionClip) { // "Video Transitions" / "Audio Transitions": In and Out
            const ClipData* c = clip(scope.sectionClip);
            if (!c)
                return req;
            const bool audio = trackTypeOfClip(scope.sectionClip) == TrackType::Audio;
            builder.addTransition(*c, true);
            builder.addTransition(*c, false);
            req.what = audio ? tr("Audio Transitions") : tr("Video Transitions");
            req.preset = builder.take();
            req.preset.target = audio ? ip::kAudioTransitionsTarget : ip::kVideoTransitionsTarget;
            req.audioTransitions = audio;
            req.clips = {scope.sectionClip};
            return req;
        }
        if (scope.group < 0 || scope.group >= m_groups.size())
            return req;
        const GroupMeta& meta = m_groupMeta[scope.group];
        const ClipData* c = clip(m_groupClip[scope.group]);
        if (!c || meta.descriptorId.isEmpty())
            return req;
        req.what = m_groups[scope.group]->title();
        req.clips = {m_groupClip[scope.group]};
        req.audioTransitions = (meta.scope == ParamScope::TransitionIn
                                   || meta.scope == ParamScope::TransitionOut)
            && trackTypeOfClip(m_groupClip[scope.group]) == TrackType::Audio;
        QString target;
        if (meta.scope == ParamScope::Effect) {
            builder.addEffect(*c, meta.effectId);
            target = QStringLiteral("effect:") + meta.descriptorId;
            req.effectOrdinal = ip::effectOrdinal(*c, meta.effectId);
        } else if (meta.scope == ParamScope::TransitionIn
            || meta.scope == ParamScope::TransitionOut) {
            const bool head = meta.scope == ParamScope::TransitionIn;
            builder.addTransition(*c, head);
            target = head ? QStringLiteral("transitionIn") : QStringLiteral("transitionOut");
        } else {
            const EffectDescriptor* d = registry.find(meta.descriptorId);
            if (!d)
                return req;
            builder.addSection(*c, *d, meta.scope, meta.effectId);
            target = meta.descriptorId;
        }
        req.preset = builder.take();
        req.preset.target = target;
        return req;
    }
    case ip::Level::Tab: {
        if (scope.tab < 0)
            return req;
        addTab(scope.tab);
        req.what = m_tabs->tabText(scope.tab);
        req.preset = builder.take();
        req.preset.target = ip::tabTarget(scope.tab);
        req.clips = {m_clipId, m_audioClipId};
        return req;
    }
    case ip::Level::Clip: {
        for (int tab = 0; tab <= TransitionTab; ++tab)
            addTab(tab);
        req.what = tr("Clip");
        req.preset = builder.take();
        req.preset.target = ip::kClipTarget;
        req.clips = {m_clipId, m_audioClipId};
        return req;
    }
    }
    return req;
}

QMenu* InspectorPanel::presetMenu(const PresetScope& scope)
{
    auto* menu = new QMenu(this);
    menu->setObjectName(QStringLiteral("PresetMenu"));
    const PresetRequest req = presetRequest(scope);
    const bool empty = req.preset.entries.isEmpty() && req.preset.shell.effects.isEmpty()
        && !req.preset.shell.transitionIn && !req.preset.shell.transitionOut
        && req.preset.stacks == 0;
    if (empty) {
        QAction* none = menu->addAction(tr("Nothing to save here"));
        none->setEnabled(false);
        return menu;
    }
    QString saveText;
    switch (scope.level) {
    case ip::Level::Setting:
        saveText = tr("New setting preset…");
        break;
    case ip::Level::Category:
        saveText = tr("New category preset…");
        break;
    case ip::Level::Tab:
        saveText = tr("New tab preset…");
        break;
    case ip::Level::Clip:
        saveText = tr("New clip preset…");
        break;
    }
    QAction* save = menu->addAction(saveText);
    save->setObjectName(QStringLiteral("preset-save"));
    const QString what = req.what;
    connect(save, &QAction::triggered, this, [this, scope, what] {
        const QString title = tr("Save Preset");
        QString name;
        if (m_presetNamePrompt) {
            name = m_presetNamePrompt(title, what);
        } else {
            bool ok = false;
            name = QInputDialog::getText(this, title, tr("Preset name:"), QLineEdit::Normal, what, &ok);
            if (!ok)
                name.clear();
        }
        if (!name.trimmed().isEmpty())
            saveAsPreset(scope, name);
    });
    menu->addSeparator();
    const QVector<ip::Preset> presets
        = ip::Store::instance().matching(scope.level, req.preset.target);
    if (presets.isEmpty()) {
        QAction* none = menu->addAction(tr("No saved presets yet"));
        none->setEnabled(false);
    }
    for (const ip::Preset& p : presets) {
        QAction* action = menu->addAction(p.name);
        action->setObjectName(QStringLiteral("preset:") + p.id);
        // The preset the shown clip is linked to is ticked (spec 344).
        action->setCheckable(true);
        action->setChecked(std::any_of(req.clips.cbegin(), req.clips.cend(), [&](quint64 clipId) {
            const ClipData* c = clipId ? clip(clipId) : nullptr;
            return c && ip::isLinked(*c, p.id, p.level, p.target, req.effectOrdinal);
        }));
        connect(action, &QAction::triggered, this,
            [this, scope, id = p.id] { applyPreset(id, scope); });
    }
    return menu;
}

QString InspectorPanel::saveAsPreset(const PresetScope& scope, const QString& name)
{
    PresetRequest req = presetRequest(scope);
    const bool empty = req.preset.entries.isEmpty() && req.preset.shell.effects.isEmpty()
        && !req.preset.shell.transitionIn && !req.preset.shell.transitionOut
        && req.preset.stacks == 0;
    if (empty)
        return {};
    req.preset.name = name.trimmed().isEmpty() ? req.what : name.trimmed();
    const QString id = ip::Store::instance().add(req.preset);
    showPresetMessage(tr("Saved preset “%1”.").arg(ip::Store::instance().find(id)->name));
    return id;
}

bool InspectorPanel::applyPreset(const QString& presetId, const PresetScope& scope)
{
    const ip::Preset* found = ip::Store::instance().find(presetId);
    if (!found || !m_clipId)
        return false;
    const ip::Preset preset = *found; // the store may change while the edit runs
    const PresetRequest req = presetRequest(scope);
    ip::Options options;
    options.effectOrdinal = req.effectOrdinal;
    options.audioTransitions = req.audioTransitions;

    QVector<quint64> clips;
    if (m_ctx.selection && m_ctx.selection->clips().contains(m_clipId))
        clips = m_ctx.selection->clips();
    else
        clips = {m_clipId};
    if (m_audioClipId && m_audioClipId != m_clipId && !clips.contains(m_audioClipId))
        clips.append(m_audioClipId);

    Project& project = *m_ctx.project;
    Timeline* timeline = project.timeline();
    project.beginEdit(tr("Apply Preset %1").arg(preset.name));
    project.markEditKeepsPlaying();
    const ip::Result result = ip::applyToClips(preset, timeline->mutableData(), clips, options);
    if (result.changed) {
        timeline->notifyChanged();
        project.endEdit();
    } else {
        project.cancelEdit();
    }
    if (!result.notes.isEmpty())
        showPresetMessage(tr("Preset “%1” applied; %2").arg(preset.name, result.notes.join(QLatin1Char(' '))));
    else
        showPresetMessage(tr("Applied preset “%1”.").arg(preset.name));
    return result.changed;
}

void InspectorPanel::showPresetMessage(const QString& text)
{
    m_presetMessage = text;
    if (auto* window = qobject_cast<QMainWindow*>(this->window()); window && window->statusBar())
        window->statusBar()->showMessage(text, 6000);
}

} // namespace kk
