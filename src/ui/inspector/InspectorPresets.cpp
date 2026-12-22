// SPDX-License-Identifier: GPL-3.0-or-later
// InspectorPresets implementation (see the header).
#include "ui/inspector/InspectorPresets.h"

#include "core/EditOps.h"
#include "core/Serialization.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSettings>
#include <QUuid>

#include <algorithm>
#include <cmath>
#include <tuple>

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
    case ParamScope::TransitionOut: {
        const EffectDescriptor* d = EffectRegistry::instance().find(e.owner);
        return d && d->category == EffectCategory::AudioTransition ? Side::Audio : Side::Primary;
    }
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

// ---- Links (spec 344) ----
//
// A link fingerprints every value its preset gave the clip, one "item" per value:
//   p|<scope>|<effect or transition type>|<ordinal or layer>|<key>   one parameter
//   fx|<type>|<ordinal>     the rest of an effect (enabled, mask)
//   tr|in, tr|out           the rest of a transition (type, alignment)
//   stack|video, stack|audio    which effects a stack holds, in order
// A link lives while every item still matches, or is held by a live link higher in the
// hierarchy (which then decides that value).

using Items = QMap<QString, QString>;

struct Link
{
    QString id;
    int rank = 0; ///< smaller = higher in the hierarchy
    QString target;
    Items items; ///< empty: applied before links had fingerprints
};

int rankOf(Level level, const QString& target)
{
    switch (level) {
    case Level::Setting:
        return 0;
    case Level::Category: // a single transition end is closer than the section of both
        return target == kVideoTransitionsTarget || target == kAudioTransitionsTarget ? 3 : 2;
    case Level::Tab:
        return 4;
    case Level::Clip:
        break;
    }
    return 6;
}

/// The target a link is stored under: an effect's setting or category names the instance.
QString linkTarget(const QString& target, int effectOrdinal)
{
    return target.startsWith(QLatin1String("effect:"))
        ? QStringLiteral("%1#%2").arg(target).arg(std::max(0, effectOrdinal))
        : target;
}

QString paramItem(const Entry& e)
{
    return QStringLiteral("p|%1|%2|%3|%4")
        .arg(scopeId(e.scope), e.owner, QString::number(e.ordinal), e.key);
}

std::optional<Entry> paramOfItem(const QString& item)
{
    const QStringList parts = item.split(QLatin1Char('|'));
    if (parts.size() != 5 || parts[0] != QLatin1String("p"))
        return std::nullopt;
    const auto scope = scopeFromId(parts[1]);
    if (!scope)
        return std::nullopt;
    Entry e;
    e.scope = *scope;
    e.owner = parts[2];
    e.ordinal = parts[3].toULongLong();
    e.key = parts[4];
    return e;
}

QString fingerprint(const QJsonObject& o)
{
    return QString::fromLatin1(QCryptographicHash::hash(
        QJsonDocument(o).toJson(QJsonDocument::Compact), QCryptographicHash::Sha1)
                                   .toHex()
                                   .left(12));
}

/// The fingerprint of item @p item as @p clip has it now.
QString itemState(const ClipData& clip, const QString& item)
{
    // locate() hands out mutable pointers; nothing here writes through them.
    ClipData& c = const_cast<ClipData&>(clip);
    if (auto e = paramOfItem(item)) {
        const Slot slot = locate(&c, &c, *e, -1);
        if (!slot.clip
            || (!slot.set && !slot.transition && e->scope != ParamScope::SolidColor))
            return {};
        readEntry(*e, slot);
        // Keys count from the first one, so trimming the clip's head keeps the link.
        if (e->value && !e->value->keys.isEmpty())
            e->value->shiftKeys(-e->value->keys.first().frame);
        return fingerprint(entryToJson(*e));
    }
    const QStringList parts = item.split(QLatin1Char('|'));
    ClipData shell;
    if (parts[0] == QLatin1String("fx")) {
        const EffectInstance* fx = nthEffect(c, parts.value(1), parts.value(2).toLongLong());
        if (!fx)
            return {};
        EffectInstance copy = *fx;
        copy.setId(0);
        copy.params = ParamSet();
        shell.effects.append(std::move(copy));
    } else if (parts[0] == QLatin1String("tr")) {
        const auto& t = parts.value(1) == QLatin1String("in") ? c.transitionIn : c.transitionOut;
        if (!t)
            return {};
        shell.transitionIn = t;
        shell.transitionIn->params = ParamSet();
        shell.transitionIn->duration = 1;
    } else {
        const EffectCategory category = parts.value(1) == QLatin1String("audio")
            ? EffectCategory::AudioEffect
            : EffectCategory::VideoEffect;
        QStringList types;
        for (const EffectInstance& fx : c.effects) {
            const EffectDescriptor* d = EffectRegistry::instance().find(fx.type);
            if (d && d->category == category)
                types << fx.type;
        }
        return QStringLiteral("=") + types.join(QLatin1Char(','));
    }
    return fingerprint(serialization::clipToJson(shell));
}

/// The links of @p clip that still hold, highest in the hierarchy first.
QVector<Link> liveLinks(const ClipData& clip)
{
    QVector<Link> all;
    for (const QString& id : clip.presetIds) {
        Link link;
        link.id = id;
        const QJsonObject meta = clip.presetLinks.value(id).toObject();
        if (!meta.isEmpty()) {
            link.rank = meta.value(QLatin1String("rank")).toInt();
            link.target = meta.value(QLatin1String("target")).toString();
            const QJsonObject items = meta.value(QLatin1String("items")).toObject();
            for (auto it = items.begin(); it != items.end(); ++it)
                link.items.insert(it.key(), it.value().toString());
        } else if (const Preset* p = Store::instance().find(id)) {
            link.rank = rankOf(p->level, p->target);
            link.target = linkTarget(p->target, p->effectOrdinal);
        } else {
            continue;
        }
        all.append(std::move(link));
    }
    std::stable_sort(all.begin(), all.end(),
        [](const Link& a, const Link& b) { return a.rank < b.rank; });
    QVector<Link> live;
    for (const Link& link : std::as_const(all)) {
        bool holds = true;
        for (auto it = link.items.cbegin(); it != link.items.cend() && holds; ++it) {
            holds = itemState(clip, it.key()) == it.value()
                || std::any_of(live.cbegin(), live.cend(), [&](const Link& higher) {
                       return higher.rank < link.rank && higher.items.contains(it.key());
                   });
        }
        if (holds)
            live.append(link);
    }
    return live;
}

/// True when a transition of type @p type goes to the audio clip of a linked pair.
bool transitionsToAudio(const QString& type, const Options& options)
{
    const EffectDescriptor* d = EffectRegistry::instance().find(type);
    return options.audioTransitions || (d && d->category == EffectCategory::AudioTransition);
}

/// The items @p preset covers on @p clip, its video or audio part (@p audioPart) after the
/// preset was written to it.
QStringList coveredItems(const Preset& preset, const ClipData& clip, bool audioPart,
    bool otherPart, const Options& options)
{
    QStringList out;
    const EffectRegistry& registry = EffectRegistry::instance();
    ClipData& c = const_cast<ClipData&>(clip);
    ClipData* video = audioPart ? nullptr : &c;
    ClipData* audio = audioPart ? &c : nullptr;
    // A stand-in for the other half of a linked pair, so the side of an entry is decided as
    // when it was written.
    ClipData partner;
    if (otherPart)
        (audioPart ? video : audio) = &partner;

    const auto addEffectItems = [&](const QString& type, int ordinal) {
        const EffectInstance* fx = nthEffect(c, type, ordinal);
        if (!fx)
            return;
        out << QStringLiteral("fx|%1|%2").arg(type).arg(ordinal);
        QStringList keys;
        if (const EffectDescriptor* d = registry.find(type)) {
            for (const ParamDescriptor& p : d->params)
                keys << p.key;
        }
        keys << fx->params.values.keys() << fx->params.statics.keys();
        keys.removeDuplicates();
        for (const QString& key : std::as_const(keys)) {
            Entry e;
            e.scope = ParamScope::Effect;
            e.owner = type;
            e.ordinal = quint64(ordinal);
            e.key = key;
            out << paramItem(e);
        }
    };

    for (Entry e : preset.entries) {
        if (e.scope == ParamScope::Effect && options.effectOrdinal >= 0)
            e.ordinal = quint64(options.effectOrdinal);
        const Slot slot = locate(isTransitionScope(e.scope) && options.audioTransitions && audio
                ? nullptr : video, audio, e, -1);
        if (slot.clip == &c
            && (slot.set || slot.transition || e.scope == ParamScope::SolidColor))
            out << paramItem(e);
    }

    for (const auto& [bit, category, name] :
        {std::tuple {kVideoStack, EffectCategory::VideoEffect, "video"},
            std::tuple {kAudioStack, EffectCategory::AudioEffect, "audio"}}) {
        if (!(preset.stacks & bit) || (bit == kAudioStack) != audioPart)
            continue;
        out << QStringLiteral("stack|%1").arg(QLatin1String(name));
        QHash<QString, int> seen;
        for (const EffectInstance& fx : clip.effects) {
            const EffectDescriptor* d = registry.find(fx.type);
            if (d && d->category == category)
                addEffectItems(fx.type, seen[fx.type]++);
        }
    }
    if (preset.stacks == 0 && preset.level == Level::Category && preset.shell.effects.size() == 1) {
        const EffectInstance& src = preset.shell.effects.first();
        const EffectDescriptor* d = registry.find(src.type);
        if (d && !d->unavailable && (d->category == EffectCategory::AudioEffect) == audioPart)
            addEffectItems(src.type,
                options.effectOrdinal >= 0 ? options.effectOrdinal : preset.effectOrdinal);
    }

    for (const bool head : {true, false}) {
        const auto& src = head ? preset.shell.transitionIn : preset.shell.transitionOut;
        const auto& dst = head ? clip.transitionIn : clip.transitionOut;
        if (!src || !dst || dst->type != src->type
            || (otherPart && transitionsToAudio(src->type, options) != audioPart))
            continue;
        out << (head ? QStringLiteral("tr|in") : QStringLiteral("tr|out"));
        QStringList keys {paramaccess::kTransitionDuration};
        if (const EffectDescriptor* d = registry.find(dst->type)) {
            for (const ParamDescriptor& p : d->params)
                keys << p.key;
        }
        keys << dst->params.values.keys() << dst->params.statics.keys();
        keys.removeDuplicates();
        for (const QString& key : std::as_const(keys)) {
            Entry e;
            e.scope = head ? ParamScope::TransitionIn : ParamScope::TransitionOut;
            e.owner = dst->type;
            e.key = key;
            out << paramItem(e);
        }
    }
    return out;
}

/// Puts back what @p items name as @p before had it (a higher link decides those).
void restoreItems(const QStringList& items, const ClipData& before, ClipData& after)
{
    ClipData& old = const_cast<ClipData&>(before);
    for (const QString& item : items) { // whole effects and transitions first
        const QStringList parts = item.split(QLatin1Char('|'));
        if (parts[0] == QLatin1String("fx")) {
            const qsizetype n = parts.value(2).toLongLong();
            const EffectInstance* was = nthEffect(old, parts.value(1), n);
            if (!was)
                continue;
            if (EffectInstance* is = nthEffect(after, parts.value(1), n)) {
                is->enabled = was->enabled;
                is->mask = was->mask;
            } else {
                after.effects.append(*was);
            }
        } else if (parts[0] == QLatin1String("tr")) {
            const bool head = parts.value(1) == QLatin1String("in");
            const auto& was = head ? before.transitionIn : before.transitionOut;
            auto& is = head ? after.transitionIn : after.transitionOut;
            if (!was || !is)
                continue;
            TransitionData next = *was;
            if (next.type == is->type) {
                next.duration = is->duration;
                next.params = is->params;
            }
            is = next;
        }
    }
    for (const QString& item : items) {
        auto e = paramOfItem(item);
        if (!e)
            continue;
        const Slot from = locate(&old, &old, *e, -1);
        const Slot to = locate(&after, &after, *e, -1);
        if (!from.clip || !to.clip || (!from.set && !from.transition && e->scope != ParamScope::SolidColor))
            continue;
        readEntry(*e, from);
        writeEntry(*e, to);
    }
}

/// Links @p clip (which held @p before until now) to @p preset for @p items: the preset takes
/// the place of the one of its level and target, and links that no longer hold are dropped.
void linkClip(ClipData& clip, const ClipData& before, const Preset& preset,
    const QStringList& items, const Options& options)
{
    const int rank = rankOf(preset.level, preset.target);
    const int ordinal = options.effectOrdinal >= 0 ? options.effectOrdinal : preset.effectOrdinal;
    const QString target = linkTarget(preset.target, ordinal);
    QStringList drop = before.presetIds;
    for (const Link& link : liveLinks(before)) {
        if (link.rank != rank || link.target != target)
            drop.removeOne(link.id);
    }
    drop.removeOne(preset.id);
    for (const QString& id : std::as_const(drop)) {
        clip.presetIds.removeAll(id);
        clip.presetLinks.remove(id);
    }
    QJsonObject states;
    for (const QString& item : items)
        states.insert(item, itemState(clip, item));
    if (!clip.presetIds.contains(preset.id))
        clip.presetIds.append(preset.id);
    clip.presetLinks.insert(preset.id,
        QJsonObject {{QStringLiteral("rank"), rank}, {QStringLiteral("target"), target},
            {QStringLiteral("items"), states}});
    // What this apply overwrote further up no longer holds.
    const QVector<Link> live = liveLinks(clip);
    const QStringList ids = clip.presetIds;
    for (const QString& id : ids) {
        const bool holds = std::any_of(
            live.cbegin(), live.cend(), [&id](const Link& l) { return l.id == id; });
        if (!holds && id != preset.id && before.presetIds.contains(id)) {
            clip.presetIds.removeAll(id);
            clip.presetLinks.remove(id);
        }
    }
}

} // namespace

bool isLinked(const ClipData& clip, const QString& presetId, Level level, const QString& target,
    int effectOrdinal)
{
    const QString wanted = linkTarget(target, effectOrdinal);
    const int rank = rankOf(level, target);
    const QVector<Link> live = liveLinks(clip);
    return std::any_of(live.cbegin(), live.cend(), [&](const Link& l) {
        return l.id == presetId && l.rank == rank && l.target == wanted;
    });
}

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
    const Options& options, Result& r)
{
    const auto& src = head ? preset.shell.transitionIn : preset.shell.transitionOut;
    if (!src)
        return;
    const bool toAudio = audio && (!video || transitionsToAudio(src->type, options));
    ClipData* clip = toAudio ? audio : video;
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
        && (!toAudio ? d->category == EffectCategory::Transition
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
        const Slot slot = locate(
            isTransitionScope(e.scope) && options.audioTransitions && audio ? nullptr : video,
            audio, e, options.effectOrdinal);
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

    applyTransition(preset, true, video, audio, options, r);
    applyTransition(preset, false, video, audio, options, r);

    const auto touch = [&](ClipData* clip, const std::optional<ClipData>& before, bool audioPart) {
        if (!clip || !before)
            return;
        if (const QStringList skip = audioPart ? options.keepAudio : options.keepVideo;
            !skip.isEmpty())
            restoreItems(skip, *before, *clip);
        const QStringList items = coveredItems(
            preset, *clip, audioPart, audioPart ? video != nullptr : audio != nullptr, options);
        if (!items.isEmpty())
            linkClip(*clip, *before, preset, items, options);
        r.changed = r.changed || *clip != *before;
    };
    touch(video, videoBefore, false);
    touch(audio, audioBefore, true);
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
                if (!c.presetIds.contains(presetId))
                    continue;
                const QVector<Link> live = liveLinks(c);
                if (std::any_of(live.cbegin(), live.cend(),
                        [&presetId](const Link& l) { return l.id == presetId; }))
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
        // What a link higher up holds stays; the instance is the one the clip was linked on.
        const QVector<Link> live = liveLinks(*clip);
        Options options;
        QStringList keep;
        for (const Link& own : live) {
            if (own.id != preset.id)
                continue;
            if (const qsizetype at = own.target.lastIndexOf(QLatin1Char('#')); at >= 0)
                options.effectOrdinal = own.target.mid(at + 1).toInt();
            for (const Link& higher : live) {
                if (higher.rank < own.rank)
                    keep += higher.items.keys();
            }
        }
        (isAudio ? options.keepAudio : options.keepVideo) = keep;
        apply(preset, target, data, options);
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
