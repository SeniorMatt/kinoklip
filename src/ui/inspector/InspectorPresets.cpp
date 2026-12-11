// SPDX-License-Identifier: GPL-3.0-or-later
// InspectorPresets implementation (see the header).
#include "ui/inspector/InspectorPresets.h"

#include "core/EditOps.h"
#include "core/Serialization.h"

#include <QCoreApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSettings>
#include <QUuid>

#include <algorithm>
#include <cmath>

namespace kk::inspectorpresets {

namespace {

constexpr char kSettingsKey[] = "inspector/presets";

QString tr(const char* text)
{
    return QCoreApplication::translate("kk::inspectorpresets", text);
}

struct ScopeName
{
    ParamScope scope;
    const char* id;
};
constexpr ScopeName kScopes[] = {{ParamScope::Transform, "transform"},
    {ParamScope::Audio, "audio"}, {ParamScope::Title, "title"},
    {ParamScope::TitleLayer, "titleLayer"}, {ParamScope::SolidColor, "solidColor"},
    {ParamScope::Effect, "effect"}, {ParamScope::TransitionIn, "transitionIn"},
    {ParamScope::TransitionOut, "transitionOut"}};

QString scopeId(ParamScope scope)
{
    for (const ScopeName& s : kScopes) {
        if (s.scope == scope)
            return QLatin1String(s.id);
    }
    return {};
}

std::optional<ParamScope> scopeFromId(const QString& id)
{
    for (const ScopeName& s : kScopes) {
        if (id == QLatin1String(s.id))
            return s.scope;
    }
    return std::nullopt;
}

bool isTransitionScope(ParamScope scope)
{
    return scope == ParamScope::TransitionIn || scope == ParamScope::TransitionOut;
}

/// Which clip of an item a parameter belongs to.
enum class Side {
    Video,
    Audio,
    Primary ///< the video clip, else the audio clip (transitions)
};

Side sideOf(const Entry& e)
{
    switch (e.scope) {
    case ParamScope::Audio:
        return Side::Audio;
    case ParamScope::Effect: {
        const EffectDescriptor* d = EffectRegistry::instance().find(e.owner);
        return d && d->category == EffectCategory::AudioEffect ? Side::Audio : Side::Video;
    }
    case ParamScope::TransitionIn:
    case ParamScope::TransitionOut:
        return Side::Primary;
    default:
        return Side::Video;
    }
}

ClipData* clipOfSide(Side side, ClipData* video, ClipData* audio)
{
    switch (side) {
    case Side::Video:
        return video;
    case Side::Audio:
        return audio;
    case Side::Primary:
        return video ? video : audio;
    }
    return nullptr;
}

/// The nth effect of type @p type of @p clip.
EffectInstance* nthEffect(ClipData& clip, const QString& type, qsizetype n)
{
    for (EffectInstance& fx : clip.effects) {
        if (fx.type != type)
            continue;
        if (n-- == 0)
            return &fx;
    }
    return nullptr;
}

int ordinalOfEffect(const ClipData& clip, quint64 effectId)
{
    int n = 0;
    const EffectInstance* want = paramaccess::effect(clip, effectId);
    if (!want)
        return 0;
    for (const EffectInstance& fx : clip.effects) {
        if (fx.id == effectId)
            return n;
        if (fx.type == want->type)
            ++n;
    }
    return n;
}

/// True if the clip kind keeps title parameters.
bool hasTitleParams(const ClipData& c)
{
    return c.kind == ClipKind::Title || c.kind == ClipKind::Generator
        || c.kind == ClipKind::Subtitle;
}

/// Where an entry lives on a clip: a parameter set, a transition (the duration) or the solid
/// colour.
struct Slot
{
    ParamSet* set = nullptr;
    TransitionData* transition = nullptr;
    ClipData* clip = nullptr;
};

Slot locate(ClipData* video, ClipData* audio, const Entry& e, int ordinalOverride)
{
    Slot slot;
    ClipData* clip = clipOfSide(sideOf(e), video, audio);
    if (!clip)
        return slot;
    slot.clip = clip;
    switch (e.scope) {
    case ParamScope::Transform:
        slot.set = &clip->transform;
        break;
    case ParamScope::Audio:
        slot.set = &clip->audio;
        break;
    case ParamScope::Title:
        if (hasTitleParams(*clip))
            slot.set = &clip->title;
        break;
    case ParamScope::TitleLayer:
        if (hasTitleParams(*clip)) {
            for (TitleLayer& layer : clip->titleLayers) {
                if (layer.id == e.ordinal)
                    slot.set = &layer.params;
            }
        }
        break;
    case ParamScope::SolidColor:
        if (clip->kind != ClipKind::Solid)
            slot.clip = nullptr;
        break;
    case ParamScope::Effect: {
        const qsizetype n = ordinalOverride >= 0 ? ordinalOverride : qsizetype(e.ordinal);
        if (EffectInstance* fx = nthEffect(*clip, e.owner, n))
            slot.set = &fx->params;
        break;
    }
    case ParamScope::TransitionIn:
    case ParamScope::TransitionOut: {
        TransitionData* t = paramaccess::transition(*clip, e.scope);
        if (t && t->type == e.owner) {
            slot.transition = t;
            slot.set = &t->params;
        }
        break;
    }
    default:
        break;
    }
    return slot;
}

/// Reads the value of an entry from the slot (the entry's value and static are replaced).
void readEntry(Entry& e, const Slot& slot)
{
    e.value.reset();
    e.staticValue.reset();
    if (e.key == paramaccess::kTransitionDuration) {
        if (slot.transition)
            e.value = AnimatedValue(double(slot.transition->duration));
        return;
    }
    if (e.scope == ParamScope::SolidColor) {
        if (slot.clip)
            e.staticValue = QVariant(slot.clip->solidColor);
        return;
    }
    if (!slot.set)
        return;
    if (const auto it = slot.set->values.constFind(e.key); it != slot.set->values.cend())
        e.value = *it;
    if (const auto it = slot.set->statics.constFind(e.key); it != slot.set->statics.cend())
        e.staticValue = *it;
}

/// Writes the entry into the slot.
void writeEntry(const Entry& e, const Slot& slot)
{
    if (e.key == paramaccess::kTransitionDuration) {
        if (slot.transition && slot.clip && e.value) {
            const int64_t wanted = int64_t(std::llround(e.value->base));
            slot.transition->duration
                = std::clamp<int64_t>(wanted, 1, std::max<int64_t>(1, slot.clip->duration));
        }
        return;
    }
    if (e.scope == ParamScope::SolidColor) {
        if (slot.clip && e.staticValue && e.staticValue->value<QColor>().isValid())
            slot.clip->solidColor = e.staticValue->value<QColor>();
        return;
    }
    if (!slot.set)
        return;
    if (e.value)
        slot.set->values.insert(e.key, *e.value);
    else
        slot.set->values.remove(e.key);
    if (e.staticValue)
        slot.set->statics.insert(e.key, *e.staticValue);
    else
        slot.set->statics.remove(e.key);
}

QJsonObject entryToJson(const Entry& e)
{
    QJsonObject o;
    o[QLatin1String("scope")] = scopeId(e.scope);
    if (!e.owner.isEmpty())
        o[QLatin1String("owner")] = e.owner;
    if (e.ordinal != 0)
        o[QLatin1String("ordinal")] = qint64(e.ordinal);
    o[QLatin1String("group")] = e.group;
    o[QLatin1String("key")] = e.key;
    // The value goes through the project's ParamSet encoding (keys, handles, extrapolation).
    ParamSet one;
    if (e.value)
        one.values.insert(e.key, *e.value);
    if (e.staticValue)
        one.statics.insert(e.key, *e.staticValue);
    o[QLatin1String("set")] = serialization::paramSetToJson(one);
    return o;
}

std::optional<Entry> entryFromJson(const QJsonObject& o)
{
    const auto scope = scopeFromId(o.value(QLatin1String("scope")).toString());
    if (!scope)
        return std::nullopt;
    Entry e;
    e.scope = *scope;
    e.owner = o.value(QLatin1String("owner")).toString();
    e.ordinal = quint64(o.value(QLatin1String("ordinal")).toInteger());
    e.group = o.value(QLatin1String("group")).toString();
    e.key = o.value(QLatin1String("key")).toString();
    if (e.key.isEmpty())
        return std::nullopt;
    const ParamSet one = serialization::paramSetFromJson(o.value(QLatin1String("set")).toObject());
    if (const auto it = one.values.constFind(e.key); it != one.values.cend())
        e.value = *it;
    if (const auto it = one.statics.constFind(e.key); it != one.statics.cend())
        e.staticValue = *it;
    return e;
}

} // namespace

QString levelId(Level level)
{
    switch (level) {
    case Level::Setting:
        return QStringLiteral("setting");
    case Level::Category:
        return QStringLiteral("category");
    case Level::Tab:
        return QStringLiteral("tab");
    case Level::Clip:
        return QStringLiteral("clip");
    }
    return QStringLiteral("setting");
}

Level levelFromId(const QString& id)
{
    for (Level l : {Level::Category, Level::Tab, Level::Clip}) {
        if (id == levelId(l))
            return l;
    }
    return Level::Setting;
}

int effectOrdinal(const ClipData& clip, quint64 effectId)
{
    return ordinalOfEffect(clip, effectId);
}

QString settingTarget(const Entry& e)
{
    return QStringLiteral("%1:%2:%3")
        .arg(scopeId(e.scope), e.owner.isEmpty() ? e.group : e.owner, e.key);
}

QString levelName(Level level)
{
    switch (level) {
    case Level::Setting:
        return tr("Setting");
    case Level::Category:
        return tr("Category");
    case Level::Tab:
        return tr("Tab");
    case Level::Clip:
        return tr("Clip");
    }
    return {};
}

QString tabTarget(int tab)
{
    static const char* const names[] = {"video", "audio", "effects", "title", "transition"};
    return QLatin1String(names[std::clamp(tab, 0, 4)]);
}

// ---- JSON ----

QJsonObject toJson(const Preset& p)
{
    QJsonObject o;
    o[QLatin1String("id")] = p.id;
    o[QLatin1String("name")] = p.name;
    o[QLatin1String("level")] = levelId(p.level);
    o[QLatin1String("target")] = p.target;
    QJsonArray entries;
    for (const Entry& e : p.entries)
        entries.append(entryToJson(e));
    o[QLatin1String("entries")] = entries;
    if (!p.shell.effects.isEmpty() || p.shell.transitionIn || p.shell.transitionOut)
        o[QLatin1String("shell")] = serialization::clipToJson(p.shell);
    if (p.stacks != 0)
        o[QLatin1String("stacks")] = p.stacks;
    if (p.effectOrdinal != 0)
        o[QLatin1String("effectOrdinal")] = p.effectOrdinal;
    return o;
}

std::optional<Preset> fromJson(const QJsonObject& o)
{
    Preset p;
    p.id = o.value(QLatin1String("id")).toString();
    p.name = o.value(QLatin1String("name")).toString();
    if (p.id.isEmpty() || p.name.isEmpty())
        return std::nullopt;
    p.level = levelFromId(o.value(QLatin1String("level")).toString());
    p.target = o.value(QLatin1String("target")).toString();
    for (const QJsonValue& v : o.value(QLatin1String("entries")).toArray()) {
        if (const auto e = entryFromJson(v.toObject()))
            p.entries.append(*e);
    }
    if (o.contains(QLatin1String("shell")))
        p.shell = serialization::clipFromJson(o.value(QLatin1String("shell")).toObject());
    p.stacks = o.value(QLatin1String("stacks")).toInt();
    p.effectOrdinal = o.value(QLatin1String("effectOrdinal")).toInt();
    return p;
}

// ---- Store ----

Store::Store()
{
    reload();
}

Store& Store::instance()
{
    static Store store;
    return store;
}

void Store::reload()
{
    m_presets.clear();
    const QByteArray raw = QSettings().value(QLatin1String(kSettingsKey)).toString().toUtf8();
    const QJsonDocument doc = QJsonDocument::fromJson(raw);
    for (const QJsonValue& v : doc.array()) {
        if (auto p = fromJson(v.toObject()))
            m_presets.append(std::move(*p));
    }
    emit changed();
}

void Store::save()
{
    QJsonArray array;
    for (const Preset& p : std::as_const(m_presets))
        array.append(toJson(p));
    QSettings settings;
    settings.setValue(QLatin1String(kSettingsKey),
        QString::fromUtf8(QJsonDocument(array).toJson(QJsonDocument::Compact)));
    settings.sync();
    emit changed();
}

void Store::clear()
{
    m_presets.clear();
    save();
}

const Preset* Store::find(const QString& id) const
{
    for (const Preset& p : m_presets) {
        if (p.id == id)
            return &p;
    }
    return nullptr;
}

QVector<Preset> Store::matching(Level level, const QString& target) const
{
    QVector<Preset> out;
    for (const Preset& p : m_presets) {
        if (p.level == level && p.target == target)
            out.append(p);
    }
    std::sort(out.begin(), out.end(), [](const Preset& a, const Preset& b) {
        return a.name.compare(b.name, Qt::CaseInsensitive) < 0;
    });
    return out;
}

QString Store::uniqueName(const QString& name, const QString& exceptId) const
{
    const QString base = name.trimmed().isEmpty() ? tr("Preset") : name.trimmed();
    QString candidate = base;
    for (int n = 2;; ++n) {
        bool taken = false;
        for (const Preset& p : m_presets) {
            if (p.id != exceptId && p.name.compare(candidate, Qt::CaseInsensitive) == 0)
                taken = true;
        }
        if (!taken)
            return candidate;
        candidate = QStringLiteral("%1 %2").arg(base).arg(n);
    }
}

QString Store::add(Preset preset)
{
    preset.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    preset.name = uniqueName(preset.name, {});
    const QString id = preset.id;
    m_presets.append(std::move(preset));
    save();
    return id;
}

bool Store::update(const Preset& preset)
{
    for (Preset& p : m_presets) {
        if (p.id != preset.id)
            continue;
        p = preset;
        p.name = uniqueName(preset.name, preset.id);
        save();
        return true;
    }
    return false;
}

bool Store::remove(const QString& id)
{
    const qsizetype before = m_presets.size();
    m_presets.removeIf([&id](const Preset& p) { return p.id == id; });
    if (m_presets.size() == before)
        return false;
    save();
    return true;
}

bool Store::rename(const QString& id, const QString& name)
{
    if (name.trimmed().isEmpty())
        return false;
    for (Preset& p : m_presets) {
        if (p.id != id)
            continue;
        p.name = uniqueName(name, id);
        save();
        return true;
    }
    return false;
}

// ---- Builder ----

Builder::Builder(Level level, const QString& target)
{
    m_preset.level = level;
    m_preset.target = target;
}

void Builder::addParam(const ClipData& clip, const ParamRef& ref, const QString& group)
{
    Entry e;
    e.scope = ref.scope;
    e.group = group;
    e.key = ref.key;
    switch (ref.scope) {
    case ParamScope::Effect:
        if (const EffectInstance* fx = paramaccess::effect(clip, ref.effectId)) {
            e.owner = fx->type;
            e.ordinal = quint64(ordinalOfEffect(clip, ref.effectId));
        } else {
            return;
        }
        break;
    case ParamScope::TransitionIn:
    case ParamScope::TransitionOut:
        if (const TransitionData* t = paramaccess::transition(clip, ref.scope))
            e.owner = t->type;
        else
            return;
        break;
    case ParamScope::TitleLayer:
        e.ordinal = ref.effectId;
        break;
    case ParamScope::Mask:
    case ParamScope::CompNode:
        return; // shapes and node graphs belong to their clip
    default:
        break;
    }
    if (ref.key == paramaccess::kTransitionDuration) {
        if (const TransitionData* t = paramaccess::transition(clip, ref.scope))
            e.value = AnimatedValue(double(t->duration));
    } else if (ref.scope == ParamScope::SolidColor) {
        e.staticValue = QVariant(clip.solidColor);
    } else if (const ParamSet* set = paramaccess::paramSet(clip, ref)) {
        if (const auto it = set->values.constFind(ref.key); it != set->values.cend())
            e.value = *it;
        if (const auto it = set->statics.constFind(ref.key); it != set->statics.cend())
            e.staticValue = *it;
    }
    m_preset.entries.append(std::move(e));
}

void Builder::addSection(
    const ClipData& clip, const EffectDescriptor& desc, ParamScope scope, quint64 effectId)
{
    for (const ParamDescriptor& p : desc.params)
        addParam(clip, ParamRef {clip.id, scope, effectId, p.key}, desc.id);
}

void Builder::addEffect(const ClipData& clip, quint64 effectId)
{
    const EffectInstance* fx = paramaccess::effect(clip, effectId);
    if (!fx)
        return;
    m_preset.effectOrdinal = ordinalOfEffect(clip, effectId);
    m_preset.shell.effects.append(*fx);
}

void Builder::addStack(const ClipData& clip, EffectCategory category)
{
    const EffectRegistry& registry = EffectRegistry::instance();
    for (const EffectInstance& fx : clip.effects) {
        const EffectDescriptor* d = registry.find(fx.type);
        if (d && d->category == category)
            m_preset.shell.effects.append(fx);
    }
    m_preset.stacks |= category == EffectCategory::AudioEffect ? kAudioStack : kVideoStack;
}

void Builder::addTransition(const ClipData& clip, bool head)
{
    const auto& t = head ? clip.transitionIn : clip.transitionOut;
    if (!t)
        return;
    (head ? m_preset.shell.transitionIn : m_preset.shell.transitionOut) = t;
}

bool Builder::isEmpty() const
{
    return m_preset.entries.isEmpty() && m_preset.shell.effects.isEmpty()
        && !m_preset.shell.transitionIn && !m_preset.shell.transitionOut && m_preset.stacks == 0;
}

Preset Builder::take()
{
    return std::move(m_preset);
}

// ---- Applying ----

namespace {

void addNote(Result& r, const QString& note)
{
    if (!r.notes.contains(note))
        r.notes.append(note);
}

QString effectName(const QString& type)
{
    const EffectDescriptor* d = EffectRegistry::instance().find(type);
    return d ? d->name : type;
}

/// The descriptor of effect @p type if the application can run it (a plugin may be missing).
const EffectDescriptor* usableEffect(const QString& type)
{
    const EffectDescriptor* d = EffectRegistry::instance().find(type);
    return d && !d->unavailable ? d : nullptr;
}

void replaceStack(const Preset& preset, EffectCategory category, ClipData* clip,
    TimelineData& data, Result& r)
{
    if (!clip)
        return;
    const EffectRegistry& registry = EffectRegistry::instance();
    // The other stack's effects (and any that cannot be classified) stay where they are.
    QVector<EffectInstance> next;
    for (const EffectInstance& fx : std::as_const(clip->effects)) {
        const EffectDescriptor* d = registry.find(fx.type);
        if (!d || d->category != category)
            next.append(fx);
    }
    for (const EffectInstance& fx : preset.shell.effects) {
        const EffectDescriptor* d = registry.find(fx.type);
        if (!d || d->category != category)
            continue;
        if (d->unavailable) {
            addNote(r, tr("%1 is not installed and was skipped.").arg(effectName(fx.type)));
            continue;
        }
        EffectInstance copy = fx;
        copy.setId(data.allocateId());
        next.append(std::move(copy));
    }
    // Already the same (ids apart): leave the clip's instances as they are.
    if (next.size() == clip->effects.size()) {
        bool same = true;
        for (qsizetype i = 0; i < next.size() && same; ++i) {
            EffectInstance probe = next[i];
            probe.setId(clip->effects[i].id);
            same = probe == clip->effects[i];
        }
        if (same)
            return;
    }
    clip->effects = next;
}

void applyEffect(const Preset& preset, ClipData* video, ClipData* audio, TimelineData& data,
    const Options& options, Result& r)
{
    const EffectInstance& src = preset.shell.effects.first();
    const EffectDescriptor* d = usableEffect(src.type);
    if (!d) {
        addNote(r, tr("%1 is not installed and was skipped.").arg(effectName(src.type)));
        return;
    }
    ClipData* clip = d->category == EffectCategory::AudioEffect ? audio : video;
    if (!clip)
        return;
    const int ordinal = options.effectOrdinal >= 0 ? options.effectOrdinal : preset.effectOrdinal;
    if (EffectInstance* existing = nthEffect(*clip, src.type, ordinal)) {
        EffectInstance copy = src;
        copy.setId(existing->id);
        *existing = std::move(copy);
        return;
    }
    EffectInstance copy = src;
    copy.setId(data.allocateId());
    clip->effects.append(std::move(copy));
}

void applyTransition(const Preset& preset, bool head, ClipData* video, ClipData* audio,
    Result& r)
{
    const auto& src = head ? preset.shell.transitionIn : preset.shell.transitionOut;
    if (!src)
        return;
    ClipData* clip = video ? video : audio;
    if (!clip)
        return;
    auto& dst = head ? clip->transitionIn : clip->transitionOut;
    if (!dst) {
        addNote(r,
            head ? tr("The clip has no transition at its start; Transition In was skipped.")
                 : tr("The clip has no transition at its end; Transition Out was skipped."));
        return;
    }
    const EffectDescriptor* d = usableEffect(src->type);
    // Video transitions on video clips, audio transitions on audio clips (an audio clip may
    // still hold a video id, see InspectorPanel::addTransitionGroup()).
    const bool fits = d
        && (video ? d->category == EffectCategory::Transition
                  : (d->category == EffectCategory::AudioTransition
                      || d->category == EffectCategory::Transition));
    if (!fits) {
        addNote(r, tr("The transition %1 does not fit this clip and was skipped.")
                       .arg(effectName(src->type)));
        return;
    }
    TransitionData next = *src;
    next.duration = std::clamp<int64_t>(src->duration, 1, std::max<int64_t>(1, clip->duration));
    dst = std::move(next);
}

} // namespace

Result apply(const Preset& preset, Target target, TimelineData& data, const Options& options)
{
    Result r;
    ClipData* video = target.video;
    ClipData* audio = target.audio;
    const std::optional<ClipData> videoBefore
        = video ? std::optional<ClipData>(*video) : std::nullopt;
    const std::optional<ClipData> audioBefore
        = audio ? std::optional<ClipData>(*audio) : std::nullopt;

    for (const Entry& e : preset.entries) {
        if (e.scope == ParamScope::Effect && !usableEffect(e.owner)) {
            addNote(r, tr("%1 is not installed and was skipped.").arg(effectName(e.owner)));
            continue;
        }
        const Slot slot = locate(video, audio, e, options.effectOrdinal);
        if (!slot.clip)
            continue; // the clip has no such part (an audio clip for a video setting ...)
        if (!slot.set && !slot.transition && e.scope != ParamScope::SolidColor) {
            if (e.scope == ParamScope::Effect)
                addNote(r, tr("The clip has no %1; its setting was skipped.").arg(effectName(e.owner)));
            else if (isTransitionScope(e.scope))
                addNote(r, tr("The clip has no matching transition; its setting was skipped."));
            continue;
        }
        writeEntry(e, slot);
    }

    if (preset.stacks & kVideoStack)
        replaceStack(preset, EffectCategory::VideoEffect, video, data, r);
    if (preset.stacks & kAudioStack)
        replaceStack(preset, EffectCategory::AudioEffect, audio, data, r);
    if (preset.stacks == 0 && preset.level == Level::Category && preset.shell.effects.size() == 1)
        applyEffect(preset, video, audio, data, options, r);

    applyTransition(preset, true, video, audio, r);
    applyTransition(preset, false, video, audio, r);

    const auto touch = [&](ClipData* clip, const std::optional<ClipData>& before) {
        if (!clip || !before)
            return;
        const bool differs = *clip != *before;
        if (differs && !clip->presetIds.contains(preset.id))
            clip->presetIds.append(preset.id);
        r.changed = r.changed || differs;
    };
    touch(video, videoBefore);
    touch(audio, audioBefore);
    return r;
}

Item itemOf(const TimelineData& data, quint64 clipId)
{
    Item item;
    const auto loc = editops::findClip(data, clipId);
    if (!loc)
        return item;
    const ClipData& c = data.track(loc->track)->clips[size_t(loc->clipIndex)];
    if (loc->track.type == TrackType::Audio) {
        if (c.linkGroup != 0) {
            for (quint64 linked : editops::linkedClips(data, clipId)) {
                const auto l = editops::findClip(data, linked);
                if (l && l->track.type == TrackType::Video) {
                    item.video = linked;
                    item.audio = clipId;
                    return item;
                }
            }
        }
        item.audio = clipId;
        return item;
    }
    if (loc->track.type == TrackType::Subtitle) {
        item.video = clipId;
        return item;
    }
    item.video = clipId;
    if (c.linkGroup != 0) {
        for (quint64 linked : editops::linkedClips(data, clipId)) {
            const auto l = editops::findClip(data, linked);
            if (l && l->track.type == TrackType::Audio) {
                item.audio = linked;
                break;
            }
        }
    }
    return item;
}

Result applyToClips(const Preset& preset, TimelineData& data, const QVector<quint64>& clipIds,
    const Options& options)
{
    Result total;
    QVector<Item> done;
    for (quint64 id : clipIds) {
        const Item item = itemOf(data, id);
        if (item.video == 0 && item.audio == 0)
            continue;
        const bool seen = std::any_of(done.begin(), done.end(), [&item](const Item& d) {
            return d.video == item.video && d.audio == item.audio;
        });
        if (seen)
            continue;
        done.append(item);
        ClipData* video = item.video ? editops::clipById(data, item.video) : nullptr;
        ClipData* audio = item.audio ? editops::clipById(data, item.audio) : nullptr;
        if (const auto loc = editops::findClip(data, item.video ? item.video : item.audio);
            loc && data.track(loc->track)->locked)
            continue;
        const Result r = apply(preset, Target {video, audio}, data, options);
        total.changed = total.changed || r.changed;
        for (const QString& n : r.notes)
            addNote(total, n);
    }
    return total;
}

QVector<quint64> clipsUsing(const TimelineData& data, const QString& presetId)
{
    QVector<quint64> out;
    const auto scan = [&](const std::vector<TrackData>& tracks) {
        for (const TrackData& t : tracks) {
            for (const ClipData& c : t.clips) {
                if (c.presetIds.contains(presetId))
                    out.append(c.id);
            }
        }
    };
    scan(data.videoTracks);
    scan(data.audioTracks);
    scan(data.subtitleTracks);
    return out;
}

int updateClipsUsing(const Preset& preset, TimelineData& data)
{
    const QVector<quint64> ids = clipsUsing(data, preset.id);
    int count = 0;
    for (quint64 id : ids) {
        ClipData* clip = editops::clipById(data, id);
        if (!clip)
            continue;
        const auto loc = editops::findClip(data, id);
        const bool isAudio = loc && loc->track.type == TrackType::Audio;
        Target target = isAudio ? Target {nullptr, clip} : Target {clip, nullptr};
        apply(preset, target, data);
        ++count;
    }
    return count;
}

namespace {
ClipHooks g_hooks;
} // namespace

void setClipHooks(ClipHooks hooks)
{
    g_hooks = std::move(hooks);
}

const ClipHooks& clipHooks()
{
    return g_hooks;
}

// ---- Presets page ----

ClipData standIn(const Preset& preset)
{
    ClipData c;
    c.id = 1;
    c.kind = ClipKind::Title; // title parameters have a home
    c.duration = 1000000;
    quint64 nextId = 1;
    for (const EffectInstance& fx : preset.shell.effects) {
        EffectInstance copy = fx;
        copy.setId(nextId++);
        c.effects.append(std::move(copy));
    }
    c.transitionIn = preset.shell.transitionIn;
    c.transitionOut = preset.shell.transitionOut;
    // Setting level presets of an effect or transition need the thing they belong to.
    for (const Entry& e : preset.entries) {
        if (e.scope == ParamScope::Effect && !nthEffect(c, e.owner, qsizetype(e.ordinal))) {
            EffectInstance fx;
            fx.type = e.owner;
            fx.setId(nextId++);
            c.effects.append(std::move(fx));
        } else if (isTransitionScope(e.scope)) {
            auto& slot = e.scope == ParamScope::TransitionIn ? c.transitionIn : c.transitionOut;
            if (!slot) {
                slot = TransitionData();
                slot->type = e.owner;
            }
        } else if (e.scope == ParamScope::TitleLayer) {
            const bool have = std::any_of(c.titleLayers.begin(), c.titleLayers.end(),
                [&e](const TitleLayer& l) { return l.id == e.ordinal; });
            if (!have) {
                TitleLayer layer;
                layer.id = e.ordinal;
                c.titleLayers.append(layer);
            }
        }
        const Slot slot = locate(&c, &c, e, -1);
        if (slot.clip)
            writeEntry(e, slot);
    }
    return c;
}

void readBack(Preset& preset, const ClipData& edited)
{
    ClipData work = edited;
    for (Entry& e : preset.entries) {
        const Slot slot = locate(&work, &work, e, -1);
        if (slot.clip)
            readEntry(e, slot);
    }
    if (preset.level == Level::Setting)
        return;
    preset.shell.effects = edited.effects;
    if (preset.shell.transitionIn)
        preset.shell.transitionIn = edited.transitionIn;
    if (preset.shell.transitionOut)
        preset.shell.transitionOut = edited.transitionOut;
}

QVector<Section> sections(const Preset& preset)
{
    const EffectRegistry& registry = EffectRegistry::instance();
    ClipData c = standIn(preset);
    ClipData& work = c;
    QVector<Section> out;
    for (const Entry& e : preset.entries) {
        const auto it = std::find_if(out.begin(), out.end(), [&e](const Section& s) {
            return s.descriptorId == e.group && s.scope == e.scope;
        });
        if (it != out.end()) {
            it->keys.append(e.key);
            continue;
        }
        Section s;
        s.descriptorId = e.group;
        s.scope = e.scope;
        const EffectDescriptor* d = registry.find(e.group);
        s.title = d ? d->name : e.group;
        s.keys.append(e.key);
        if (e.scope == ParamScope::Effect) {
            if (const EffectInstance* fx = nthEffect(work, e.owner, qsizetype(e.ordinal)))
                s.effectId = fx->id;
            s.descriptorId = e.owner;
            s.title = effectName(e.owner);
        } else if (e.scope == ParamScope::TitleLayer) {
            s.effectId = e.ordinal;
        } else if (isTransitionScope(e.scope)) {
            s.descriptorId = e.owner;
            s.title = e.scope == ParamScope::TransitionIn ? tr("Transition In")
                                                          : tr("Transition Out");
        }
        out.append(std::move(s));
    }
    if (preset.level != Level::Setting) {
        for (const EffectInstance& fx : c.effects) {
            Section s;
            s.descriptorId = fx.type;
            s.scope = ParamScope::Effect;
            s.effectId = fx.id;
            s.title = effectName(fx.type);
            out.append(std::move(s));
        }
        for (const bool head : {true, false}) {
            const auto& t = head ? c.transitionIn : c.transitionOut;
            if (!t)
                continue;
            Section s;
            s.descriptorId = t->type;
            s.scope = head ? ParamScope::TransitionIn : ParamScope::TransitionOut;
            s.title = head ? tr("Transition In") : tr("Transition Out");
            s.transitionDuration = true;
            out.append(std::move(s));
        }
    }
    return out;
}

} // namespace kk::inspectorpresets
