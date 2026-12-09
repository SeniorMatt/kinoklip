// SPDX-License-Identifier: GPL-3.0-or-later
// EffectRegistry lookup functions. The built-in catalogue is in BuiltinEffects.cpp.
#include "core/EffectRegistry.h"

#include <QCollator>
#include <algorithm>

#include "core/TransitionPresets.h"
#include "core/VideoEffectKeys.h"

#include <QCoreApplication>
#include <QFileInfo>
#include <QReadWriteLock>

#include <algorithm>

namespace kk {

namespace {
constexpr qsizetype kReservedDescriptors = 4096;

/// Plugin scans run in the background and add descriptors while the renderer calls find(): the
/// index is guarded (there is one registry per process).
QReadWriteLock& indexLock()
{
    static QReadWriteLock lock;
    return lock;
}
}

const ParamDescriptor* EffectDescriptor::param(const QString& key) const
{
    for (const ParamDescriptor& p : params) {
        if (p.key == key)
            return &p;
    }
    return nullptr;
}

EffectRegistry::EffectRegistry()
{
    // Room for plugin descriptors added later: appending below the capacity never moves the
    // descriptors, so the pointers find() gave out stay valid.
    m_descriptors.reserve(kReservedDescriptors);
    registerBuiltins();
}

EffectRegistry& EffectRegistry::instance()
{
    static EffectRegistry registry; // thread-safe initialisation (C++11 magic statics)
    return registry;
}

void EffectRegistry::add(EffectDescriptor descriptor)
{
    QWriteLocker lock(&indexLock());
    if (const auto it = m_index.constFind(descriptor.id); it != m_index.cend()) {
        m_descriptors[*it] = std::move(descriptor);
        return;
    }
    m_index.insert(descriptor.id, m_descriptors.size());
    m_descriptors.append(std::move(descriptor));
}

void EffectRegistry::markUnavailable(const QString& id)
{
    QReadLocker lock(&indexLock());
    if (const auto it = m_index.constFind(id); it != m_index.cend())
        m_descriptors[*it].unavailable = true;
}

void EffectRegistry::markAvailable(const QString& id)
{
    QReadLocker lock(&indexLock());
    if (const auto it = m_index.constFind(id); it != m_index.cend())
        m_descriptors[*it].unavailable = false;
}

void EffectRegistry::markPluginUnavailable(const QString& pluginId)
{
    for (EffectDescriptor& d : m_descriptors) {
        if (d.plugin == pluginId)
            d.unavailable = true;
    }
}

const EffectDescriptor* EffectRegistry::find(const QString& id) const
{
    if (id.startsWith(transitionpresets::kIdPrefix)) {
        if (!QFileInfo::exists(transitionpresets::directory() + QLatin1Char('/')
                + id.mid(transitionpresets::kIdPrefix.size()) + QLatin1String(".kktransition")))
            return nullptr;
        auto& cached = m_presetDescriptors[id];
        if (!cached) {
            const auto preset = transitionpresets::loadById(id);
            if (!preset) {
                m_presetDescriptors.remove(id);
                return nullptr;
            }
            cached = std::make_shared<EffectDescriptor>();
            cached->id = id;
            cached->name = preset->name;
            cached->category = EffectCategory::Transition;
            cached->group = QLatin1String(effectgroups::UserTransitions);
            cached->description
                = QCoreApplication::translate("kk::EffectRegistry", "A transition you saved from the Compositing page");
        }
        return cached.get();
    }
    QReadLocker lock(&indexLock());
    const auto it = m_index.constFind(id);
    return it == m_index.cend() ? nullptr : &m_descriptors[*it];
}

QVector<const EffectDescriptor*> EffectRegistry::byCategory(EffectCategory category) const
{
    QVector<const EffectDescriptor*> result;
    for (const EffectDescriptor& d : m_descriptors) {
        if (d.category == category && !d.unavailable)
            result.append(&d);
    }
    // Alphabetical by the translated name (case-insensitive, locale aware), so every menu and list
    // that groups these by folder shows its items in order; the folders keep their own order.
    QCollator collator;
    collator.setCaseSensitivity(Qt::CaseInsensitive);
    std::stable_sort(result.begin(), result.end(),
        [&collator](const EffectDescriptor* a, const EffectDescriptor* b) {
            return collator.compare(a->name, b->name) < 0;
        });
    return result;
}

ParamSet EffectRegistry::defaultParams(const QString& id) const
{
    ParamSet params;
    const EffectDescriptor* d = find(id);
    if (!d)
        return params;
    for (const ParamDescriptor& p : d->params) {
        if (p.isScalar())
            params.setBase(p.key, p.def);
        else
            params.setStatic(p.key, p.defStatic);
    }
    return params;
}

EffectInstance EffectRegistry::createEffect(const QString& id, quint64 instanceId) const
{
    EffectInstance fx;
    fx.id = instanceId;
    fx.type = id;
    fx.params = defaultParams(id);
    if (id == QLatin1String(fxid::Mask)) // a rectangle; the Inspector and the library resize it
        fx.mask = makeMask(MaskShape::Rectangle, instanceId, QSizeF(640, 360));
    return fx;
}

TransitionData EffectRegistry::createTransition(const QString& id, int64_t durationFrames) const
{
    if (id.startsWith(transitionpresets::kIdPrefix)) {
        if (const auto preset = transitionpresets::loadById(id))
            return transitionpresets::makeTransition(*preset, durationFrames);
        return createTransition(QStringLiteral("cross_dissolve"), durationFrames); // preset deleted
    }
    TransitionData t;
    t.type = id;
    t.duration = durationFrames;
    t.params = defaultParams(id);
    return t;
}

QString EffectRegistry::categoryName(EffectCategory category)
{
    switch (category) {
    case EffectCategory::VideoEffect:
        return QCoreApplication::translate("kk::EffectRegistry", "Video Effects");
    case EffectCategory::AudioEffect:
        return QCoreApplication::translate("kk::EffectRegistry", "Audio Effects");
    case EffectCategory::Transition:
        return QCoreApplication::translate("kk::EffectRegistry", "Transitions");
    case EffectCategory::Generator:
        return QCoreApplication::translate("kk::EffectRegistry", "Generators");
    case EffectCategory::Title:
        return QCoreApplication::translate("kk::EffectRegistry", "Titles");
    case EffectCategory::ClipProperties:
        return QCoreApplication::translate("kk::EffectRegistry", "Clip Properties");
    case EffectCategory::Effects:
        return QCoreApplication::translate("kk::EffectRegistry", "Effects");
    case EffectCategory::AudioTransition:
        return QCoreApplication::translate("kk::EffectRegistry", "Audio Transitions");
    }
    return {};
}

QString EffectRegistry::groupName(const QString& group)
{
    // Folder names as a Resolve user knows them from the effects library (general knowledge).
    static const struct
    {
        const char* id;
        const char* name;
    } kNames[] = {
        {effectgroups::Blur, QT_TRANSLATE_NOOP("kk::EffectRegistry", "Blur")},
        {effectgroups::Color, QT_TRANSLATE_NOOP("kk::EffectRegistry", "Color")},
        {effectgroups::Distort, QT_TRANSLATE_NOOP("kk::EffectRegistry", "Distort")},
        {effectgroups::Key, QT_TRANSLATE_NOOP("kk::EffectRegistry", "Key")},
        {effectgroups::Light, QT_TRANSLATE_NOOP("kk::EffectRegistry", "Light")},
        {effectgroups::Stylize, QT_TRANSLATE_NOOP("kk::EffectRegistry", "Stylize")},
        {effectgroups::Texture, QT_TRANSLATE_NOOP("kk::EffectRegistry", "Texture")},
        {effectgroups::Revival, QT_TRANSLATE_NOOP("kk::EffectRegistry", "Revival")},
        {effectgroups::Sharpen, QT_TRANSLATE_NOOP("kk::EffectRegistry", "Sharpen")},
        {effectgroups::Refine, QT_TRANSLATE_NOOP("kk::EffectRegistry", "Refine")},
        {effectgroups::Time, QT_TRANSLATE_NOOP("kk::EffectRegistry", "Time")},
        {effectgroups::Temporal, QT_TRANSLATE_NOOP("kk::EffectRegistry", "Temporal")},
        {effectgroups::Transform, QT_TRANSLATE_NOOP("kk::EffectRegistry", "Transform")},
        {effectgroups::Plugins, QT_TRANSLATE_NOOP("kk::EffectRegistry", "Plugins")},
        {effectgroups::OpenFX, QT_TRANSLATE_NOOP("kk::EffectRegistry", "OpenFX")},
        {effectgroups::Lv2, QT_TRANSLATE_NOOP("kk::EffectRegistry", "LV2")},
        {effectgroups::Clap, QT_TRANSLATE_NOOP("kk::EffectRegistry", "CLAP")},
        {effectgroups::Dissolve, QT_TRANSLATE_NOOP("kk::EffectRegistry", "Dissolve")},
        {effectgroups::Iris, QT_TRANSLATE_NOOP("kk::EffectRegistry", "Iris")},
        {effectgroups::Motion, QT_TRANSLATE_NOOP("kk::EffectRegistry", "Motion")},
        {effectgroups::Shape, QT_TRANSLATE_NOOP("kk::EffectRegistry", "Shape")},
        {effectgroups::Wipe, QT_TRANSLATE_NOOP("kk::EffectRegistry", "Wipe")},
        {effectgroups::FusionTransitions,
            QT_TRANSLATE_NOOP("kk::EffectRegistry", "Fusion Transitions")},
        {effectgroups::UserTransitions, QT_TRANSLATE_NOOP("kk::EffectRegistry", "User Presets")},
        {effectgroups::ResolveFxTransitions,
            QT_TRANSLATE_NOOP("kk::EffectRegistry", "Resolve FX Transitions")},
    };
    for (const auto& n : kNames) {
        if (group == QLatin1String(n.id))
            return QCoreApplication::translate("kk::EffectRegistry", n.name);
    }
    return group;
}

QStringList EffectRegistry::groups(EffectCategory category) const
{
    QStringList result;
    for (const EffectDescriptor& d : m_descriptors) {
        if (d.category == category && !d.unavailable && !d.group.isEmpty()
            && !result.contains(d.group))
            result.append(d.group);
    }
    std::sort(result.begin(), result.end(), [](const QString& a, const QString& b) {
        return groupName(a).localeAwareCompare(groupName(b)) < 0;
    });
    return result;
}

} // namespace kk
