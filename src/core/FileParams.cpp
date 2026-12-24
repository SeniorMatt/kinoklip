// SPDX-License-Identifier: GPL-3.0-or-later
// FileParams implementation: walks every clip effect's File parameters (by descriptor).
#include "core/FileParams.h"

#include "core/EffectRegistry.h"
#include "core/NodeRegistry.h"

#include <QFileInfo>
#include <QVariantMap>

namespace kk::fileparams {

namespace {

/// Calls @p fn(value) for every File parameter static of every effect in @p timeline.
template<typename Timeline, typename Fn>
void forEachFileParam(Timeline& timeline, Fn&& fn)
{
    const EffectRegistry& registry = EffectRegistry::instance();
    const auto visit = [&fn](const EffectDescriptor* d, auto& params) {
        if (!d)
            return;
        for (const ParamDescriptor& p : d->params) {
            if (p.type != ParamType::File)
                continue;
            auto it = params.statics.find(p.key);
            if (it != params.statics.end())
                fn(*it);
        }
    };
    const auto visitComposition = [&](auto& comp) {
        for (auto& node : comp.nodes) {
            if (node.type.startsWith(QLatin1String("fx:")))
                visit(registry.find(node.type.mid(3)), node.params);
            else if (node.type == nodetypes::Loader) {
                // The Loader's file (spec 128) is the only File parameter of a node of its own.
                auto it = node.params.statics.find(nodekeys::LoaderPath);
                if (it != node.params.statics.end())
                    fn(*it);
            }
        }
    };
    for (auto* tracks : {&timeline.videoTracks, &timeline.audioTracks}) {
        for (auto& track : *tracks) {
            for (auto& clip : track.clips) {
                for (auto& effect : clip.effects)
                    visit(registry.find(effect.type), effect.params);
                // Effects used as Compositing page nodes ("fx:<id>") have the same parameters.
                if (clip.composition)
                    visitComposition(*clip.composition);
                // A transition built on the Compositing page has its own graph (spec 128).
                if (clip.transitionIn && clip.transitionIn->composition)
                    visitComposition(*clip.transitionIn->composition);
                if (clip.transitionOut && clip.transitionOut->composition)
                    visitComposition(*clip.transitionOut->composition);
            }
        }
    }
}

} // namespace

namespace {

/// Calls @p fn on every Model 3D node's parameters.
template<typename Timeline, typename Fn>
void forEachModel(Timeline& timeline, Fn&& fn)
{
    const auto visit = [&fn](auto& comp) {
        for (auto& node : comp.nodes)
            if (node.type == nodetypes::Model3D)
                fn(node.params);
    };
    for (auto* tracks : {&timeline.videoTracks, &timeline.audioTracks}) {
        for (auto& track : *tracks) {
            for (auto& clip : track.clips) {
                if (clip.composition)
                    visit(*clip.composition);
                if (clip.transitionIn && clip.transitionIn->composition)
                    visit(*clip.transitionIn->composition);
                if (clip.transitionOut && clip.transitionOut->composition)
                    visit(*clip.transitionOut->composition);
            }
        }
    }
}

/// Key of the model file's path relative to the project; older versions pass over it.
const QString kModelRelative = QStringLiteral("modelPathRelative");

} // namespace

bool hasFileParams(const TimelineData& timeline)
{
    bool any = false;
    forEachFileParam(timeline, [&any](const QVariant& v) {
        any = any || v.typeId() == QMetaType::QVariantMap || !v.toString().isEmpty();
    });
    forEachModel(timeline, [&any](const auto& params) {
        any = any || !params.staticValue(nodekeys::ModelPath).toString().isEmpty();
    });
    return any;
}

void encodeForSave(TimelineData& timeline, const QDir& projectDir)
{
    forEachFileParam(timeline, [&projectDir](QVariant& v) {
        if (v.typeId() == QMetaType::QVariantMap)
            return; // already encoded
        const QString path = v.toString();
        if (path.isEmpty())
            return;
        const QString absolute
            = QFileInfo(path).isAbsolute() ? path : projectDir.absoluteFilePath(path);
        QVariantMap stored;
        stored.insert(QLatin1String(kFileKey), absolute);
        stored.insert(QLatin1String(kRelativeKey), projectDir.relativeFilePath(absolute));
        v = stored;
    });
    forEachModel(timeline, [&projectDir](auto& params) {
        const QString path = params.staticValue(nodekeys::ModelPath).toString();
        if (!path.isEmpty() && QFileInfo(path).isAbsolute())
            params.statics.insert(kModelRelative, projectDir.relativeFilePath(path));
    });
}

void decodeAfterLoad(TimelineData& timeline, const QDir& projectDir)
{
    forEachModel(timeline, [&projectDir](auto& params) {
        const QString relative = params.staticValue(kModelRelative).toString();
        const QString path = params.staticValue(nodekeys::ModelPath).toString();
        if (relative.isEmpty() || path.isEmpty() || QFileInfo::exists(path))
            return;
        const QString candidate = QDir::cleanPath(projectDir.absoluteFilePath(relative));
        if (QFileInfo::exists(candidate))
            params.statics.insert(nodekeys::ModelPath, candidate);
    });
    forEachFileParam(timeline, [&projectDir](QVariant& v) {
        QString absolute, relative;
        if (v.typeId() == QMetaType::QVariantMap) {
            const QVariantMap stored = v.toMap();
            absolute = stored.value(QLatin1String(kFileKey)).toString();
            relative = stored.value(QLatin1String(kRelativeKey)).toString();
        } else {
            absolute = v.toString();
            if (absolute.isEmpty())
                return;
            if (!QFileInfo(absolute).isAbsolute()) {
                relative = absolute;
                absolute = projectDir.absoluteFilePath(relative);
            }
        }
        if (!absolute.isEmpty() && QFileInfo::exists(absolute)) {
            v = absolute;
            return;
        }
        if (!relative.isEmpty()) {
            const QString candidate = QDir::cleanPath(projectDir.absoluteFilePath(relative));
            if (QFileInfo::exists(candidate)) {
                v = candidate;
                return;
            }
        }
        v = absolute.isEmpty() ? QDir::cleanPath(projectDir.absoluteFilePath(relative)) : absolute;
    });
}


} // namespace kk::fileparams
