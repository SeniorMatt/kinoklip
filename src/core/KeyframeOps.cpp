// SPDX-License-Identifier: GPL-3.0-or-later
// KeyframeOps implementation: path resolution, grouped listing and keyframe edits.
#include "core/KeyframeOps.h"

#include "core/EditOps.h"
#include "core/EffectRegistry.h"
#include "core/ParamKeys.h"
#include "core/TitleLayers.h"
#include "core/TitlePresets.h"

#include <QCoreApplication>
#include <QHash>
#include <QSet>

#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

namespace kk::keyframeops {

namespace {

const QString kTransform = QStringLiteral("transform");
const QString kAudio = QStringLiteral("audio");
const QString kTitle = QStringLiteral("title");
const QString kEffect = QStringLiteral("effect");
const QString kLayer = QStringLiteral("layer");
const QString kRetime = QStringLiteral("retime");
const QString kMask = QStringLiteral("mask");
const QString kGrade = QStringLiteral("grade");
const QString kGradeWindow = QStringLiteral("gradewin");
const QString kNode = QStringLiteral("node");

// Parses "<head>/<id>/<key>" (effect and mask paths). Returns false for malformed paths.
bool splitIdPath(const QString& path, qsizetype slash, quint64* id, QString* key)
{
    const qsizetype slash2 = path.indexOf(QLatin1Char('/'), slash + 1);
    if (slash2 < 0)
        return false;
    bool ok = false;
    *id = QStringView(path).mid(slash + 1, slash2 - slash - 1).toULongLong(&ok);
    if (!ok)
        return false;
    *key = path.mid(slash2 + 1);
    return true;
}

// Splits a path into the ParamSet it lives in and the key inside it. Returns nullptr for
// unknown paths. Template so the const and mutable lookups share one implementation.
template<typename Clip>
auto resolveSet(Clip& clip, const QString& path, QString* key) -> decltype(&clip.transform)
{
    const qsizetype slash = path.indexOf(QLatin1Char('/'));
    if (slash <= 0)
        return nullptr;
    const QStringView head = QStringView(path).left(slash);
    if (head == kMask) {
        quint64 id = 0;
        if (!splitIdPath(path, slash, &id, key) || *key == maskkeys::Shape)
            return nullptr; // the shape is not in a ParamSet (see findValue)
        for (auto& mask : clip.masks) {
            if (mask.id == id)
                return &mask.params;
        }
        for (auto& fx : clip.effects) { // the shape of a Mask effect (its id is the effect's)
            if (fx.id == id && fx.mask)
                return &fx.mask->params;
        }
        return nullptr;
    }
    if (head == kGrade || head == kGradeWindow) {
        quint64 id = 0;
        if (!splitIdPath(path, slash, &id, key))
            return nullptr;
        if (head == kGradeWindow) {
            auto* w = clip.grade.window(id);
            return w ? &w->params : nullptr;
        }
        auto* node = clip.grade.node(id);
        return node ? &node->params : nullptr;
    }
    if (head == kNode) {
        quint64 id = 0;
        if (!splitIdPath(path, slash, &id, key) || !clip.composition)
            return nullptr;
        auto* node = clip.composition->node(id);
        return node ? &node->params : nullptr;
    }
    if (head == kLayer) {
        quint64 id = 0;
        if (!splitIdPath(path, slash, &id, key))
            return nullptr;
        for (auto& layer : clip.titleLayers) {
            if (layer.id == id)
                return &layer.params;
        }
        return nullptr;
    }
    if (head == kEffect) {
        const qsizetype slash2 = path.indexOf(QLatin1Char('/'), slash + 1);
        if (slash2 < 0)
            return nullptr;
        bool ok = false;
        const quint64 id = QStringView(path).mid(slash + 1, slash2 - slash - 1).toULongLong(&ok);
        if (!ok)
            return nullptr;
        for (auto& fx : clip.effects) {
            if (fx.id == id) {
                *key = path.mid(slash2 + 1);
                return &fx.params;
            }
        }
        return nullptr;
    }
    *key = path.mid(slash + 1);
    if (head == kTransform)
        return &clip.transform;
    if (head == kAudio)
        return &clip.audio;
    if (head == kTitle)
        return &clip.title;
    if (head == kRetime)
        return &clip.retime;
    return nullptr;
}

// Default base value of a parameter created by a paste.
double defaultBase(const ClipData& clip, const QString& path, const QString& key)
{
    if (path.startsWith(kMask))
        return maskkeys::defaultValue(key);
    if (path.startsWith(kNode + QLatin1Char('/')))
        return 0.0;
    if (path.startsWith(kGradeWindow + QLatin1Char('/')))
        return gradewindowkeys::defaultValue(key);
    if (path.startsWith(kGrade + QLatin1Char('/')))
        return gradekeys::defaultValue(key);
    if (path.startsWith(kEffect)) {
        for (const EffectInstance& fx : clip.effects) {
            if (path.startsWith(effectPath(fx.id, QString()))) {
                if (const EffectDescriptor* d = EffectRegistry::instance().find(fx.type)) {
                    if (const ParamDescriptor* pd = d->param(key))
                        return pd->def;
                }
            }
        }
        return 0.0;
    }
    return keys::defaultValue(key);
}

// Appends the animated parameters of @p set in descriptor order (then the rest).
void appendGroup(QVector<AnimatedParam>& out, QSet<QString>& listed, const ParamSet& set,
    const QString& pathPrefix, const QString& groupId, const EffectDescriptor* desc,
    bool includeUndescribed)
{
    const QString groupName = desc ? desc->name : groupId;
    if (desc) {
        for (const ParamDescriptor& pd : desc->params) {
            if (!pd.isScalar())
                continue;
            const auto it = set.values.constFind(pd.key);
            if (it == set.values.cend() || !it->isAnimated() || listed.contains(pd.key))
                continue;
            listed.insert(pd.key);
            out.append({pathPrefix + pd.key, groupId, groupName, pd.label, pd.min, pd.max,
                pd.displayNegated});
        }
    }
    if (!includeUndescribed)
        return;
    for (auto it = set.values.cbegin(); it != set.values.cend(); ++it) {
        if (!it->isAnimated() || listed.contains(it.key()))
            continue;
        listed.insert(it.key());
        out.append({pathPrefix + it.key(), groupId, groupName, it.key(), 0.0, 1.0});
    }
}

// Visits every AnimatedValue of a clip with its path.
template<typename F>
void forEachValue(const ClipData& clip, F&& fn)
{
    auto visit = [&](const ParamSet& set, const QString& prefix) {
        for (auto it = set.values.cbegin(); it != set.values.cend(); ++it)
            fn(prefix + it.key(), *it);
    };
    visit(clip.transform, kTransform + QLatin1Char('/'));
    visit(clip.title, kTitle + QLatin1Char('/'));
    for (const TitleLayer& layer : clip.titleLayers)
        visit(layer.params, layerPath(layer.id, QString()));
    visit(clip.audio, kAudio + QLatin1Char('/'));
    for (const MaskData& mask : clip.masks) {
        visit(mask.params, maskPath(mask.id, QString()));
        fn(maskPath(mask.id, maskkeys::Shape), mask.path.timing);
    }
    for (const EffectInstance& fx : clip.effects) {
        visit(fx.params, effectPath(fx.id, QString()));
        if (fx.mask) {
            visit(fx.mask->params, maskPath(fx.id, QString()));
            fn(maskPath(fx.id, maskkeys::Shape), fx.mask->path.timing);
        }
    }
    for (const GradeNode& node : clip.grade.nodes) {
        visit(node.params, gradePath(node.id, QString()));
        for (const GradeWindow& w : node.windows)
            visit(w.params, gradeWindowPath(w.id, QString()));
    }
    visit(clip.retime, kRetime + QLatin1Char('/'));
}

// The animated shape addressed by a "mask/<id>/shape" path, or nullptr.
template<typename Clip>
auto resolveShape(Clip& clip, const QString& path) -> decltype(&clip.masks[0].path)
{
    if (!path.startsWith(kMask))
        return nullptr;
    const qsizetype slash = path.indexOf(QLatin1Char('/'));
    quint64 id = 0;
    QString key;
    if (slash != kMask.size() || !splitIdPath(path, slash, &id, &key) || key != maskkeys::Shape)
        return nullptr;
    for (auto& mask : clip.masks) {
        if (mask.id == id)
            return &mask.path;
    }
    for (auto& fx : clip.effects) {
        if (fx.id == id && fx.mask)
            return &fx.mask->path;
    }
    return nullptr;
}

// Restores the AnimatedPath invariant of every shape in @p refs after their timing changed.
void normalizeShapes(TimelineData& data, const QVector<KeyframeRef>& refs)
{
    for (const KeyframeRef& r : refs) {
        if (!isShapePath(r.paramPath))
            continue;
        if (ClipData* clip = editops::clipById(data, r.clipId)) {
            if (AnimatedPath* p = resolveShape(*clip, r.paramPath))
                p->normalize();
        }
    }
}

} // namespace

// ---- Paths ----

QString memberPath(const QString& member, const QString& key)
{
    return member + QLatin1Char('/') + key;
}

QString effectPath(quint64 effectId, const QString& key)
{
    return kEffect + QLatin1Char('/') + QString::number(effectId) + QLatin1Char('/') + key;
}

QString layerPath(quint64 layerId, const QString& key)
{
    return kLayer + QLatin1Char('/') + QString::number(layerId) + QLatin1Char('/') + key;
}

QString gradePath(quint64 nodeId, const QString& key)
{
    return kGrade + QLatin1Char('/') + QString::number(nodeId) + QLatin1Char('/') + key;
}

QString gradeWindowPath(quint64 windowId, const QString& key)
{
    return kGradeWindow + QLatin1Char('/') + QString::number(windowId) + QLatin1Char('/') + key;
}

QString nodePath(quint64 nodeId, const QString& key)
{
    return kNode + QLatin1Char('/') + QString::number(nodeId) + QLatin1Char('/') + key;
}

QString maskPath(quint64 maskId, const QString& key)
{
    return kMask + QLatin1Char('/') + QString::number(maskId) + QLatin1Char('/') + key;
}

bool isShapePath(const QString& path)
{
    return path.startsWith(kMask) && path.endsWith(QLatin1Char('/') + maskkeys::Shape);
}

const MaskData* findMask(const ClipData& clip, quint64 maskId)
{
    for (const MaskData& m : clip.masks) {
        if (m.id == maskId)
            return &m;
    }
    for (const EffectInstance& fx : clip.effects) {
        if (fx.id == maskId && fx.mask)
            return &*fx.mask;
    }
    return nullptr;
}

MaskData* findMask(ClipData& clip, quint64 maskId)
{
    for (MaskData& m : clip.masks) {
        if (m.id == maskId)
            return &m;
    }
    for (EffectInstance& fx : clip.effects) {
        if (fx.id == maskId && fx.mask)
            return &*fx.mask;
    }
    return nullptr;
}

const AnimatedValue* findValue(const ClipData& clip, const QString& path)
{
    if (const AnimatedPath* shape = resolveShape(clip, path))
        return &shape->timing;
    QString key;
    const ParamSet* set = resolveSet(clip, path, &key);
    if (!set)
        return nullptr;
    const auto it = set->values.constFind(key);
    return it == set->values.cend() ? nullptr : &*it;
}

AnimatedValue* findValue(ClipData& clip, const QString& path)
{
    if (AnimatedPath* shape = resolveShape(clip, path))
        return &shape->timing;
    QString key;
    ParamSet* set = resolveSet(clip, path, &key);
    if (!set)
        return nullptr;
    const auto it = set->values.find(key);
    return it == set->values.end() ? nullptr : &*it;
}

QVector<AnimatedParam> animatedParams(const ClipData& clip)
{
    QVector<AnimatedParam> out;
    const EffectRegistry& reg = EffectRegistry::instance();
    {
        // Transform, Cropping and Composite share ClipData::transform.
        QSet<QString> listed;
        const QString prefix = kTransform + QLatin1Char('/');
        appendGroup(out, listed, clip.transform, prefix, QString::fromLatin1(groups::Transform),
            reg.find(QString::fromLatin1(groups::Transform)), false);
        appendGroup(out, listed, clip.transform, prefix, QString::fromLatin1(groups::Composite),
            reg.find(QString::fromLatin1(groups::Composite)), false);
        appendGroup(out, listed, clip.transform, prefix, QString::fromLatin1(groups::Cropping),
            reg.find(QString::fromLatin1(groups::Cropping)), true);
        appendGroup(out, listed, clip.transform, prefix,
            QString::fromLatin1(groups::LensCorrection),
            reg.find(QString::fromLatin1(groups::LensCorrection)), true);
    }
    if (std::any_of(clip.masks.cbegin(), clip.masks.cend(),
            [](const MaskData& m) { return m.isAnimated(); })) {
        // One "Masks" group; the labels name the mask because several masks share keys.
        const QString groupId = QStringLiteral("builtin.masks");
        const EffectDescriptor* desc = reg.find(QStringLiteral("builtin.mask"));
        const QString groupName = desc ? desc->name : QStringLiteral("Masks");
        for (int i = 0; i < clip.masks.size(); ++i) {
            const MaskData& mask = clip.masks[i];
            if (!mask.isAnimated())
                continue;
            const QString name = maskDisplayName(mask, i);
            QVector<AnimatedParam> part;
            QSet<QString> listed;
            appendGroup(
                part, listed, mask.params, maskPath(mask.id, QString()), groupId, desc, true);
            if (mask.path.isAnimated()) {
                part.append({maskPath(mask.id, maskkeys::Shape), groupId, groupName,
                    QCoreApplication::translate("kk::KeyframeOps", "Shape"), 0.0,
                    double(std::max<qsizetype>(1, mask.path.timing.keys.size() - 1))});
            }
            for (AnimatedParam& p : part) {
                p.groupName = groupName;
                p.label = name + QStringLiteral(": ") + p.label;
                out.append(p);
            }
        }
    }
    if (clip.title.isAnimated()) {
        QSet<QString> listed;
        // Generator clips keep their parameters in ClipData::title too.
        const EffectDescriptor* titleDesc = clip.kind == ClipKind::Generator
            ? reg.find(clip.generator)
            : titles::descriptorOf(clip);
        appendGroup(out, listed, clip.title, kTitle + QLatin1Char('/'), kTitle, titleDesc, true);
    }
    for (const TitleLayer& layer : clip.titleLayers) {
        if (!layer.params.isAnimated())
            continue;
        QSet<QString> listed;
        const QString prefix = layerPath(layer.id, QString());
        const EffectRegistry& registry = EffectRegistry::instance();
        const EffectDescriptor* layerDesc = layer.kind == TitleLayerKind::Shape
            ? registry.find(QLatin1String(titlelayers::kShapeDescriptorId))
            : titles::descriptorOf(clip);
        const qsizetype first = out.size();
        appendGroup(out, listed, layer.params, prefix, prefix.chopped(1), layerDesc, true);
        const QString name = titlelayers::displayName(clip, layer.id);
        for (qsizetype i = first; i < out.size(); ++i)
            out[i].groupName = name;
    }
    if (clip.audio.isAnimated()) {
        QSet<QString> listed;
        appendGroup(out, listed, clip.audio, kAudio + QLatin1Char('/'),
            QString::fromLatin1(groups::Audio), reg.find(QString::fromLatin1(groups::Audio)), true);
    }
    for (const EffectInstance& fx : clip.effects) {
        if (fx.mask && fx.mask->isAnimated()) {
            // A Mask effect: its keys are the mask's (parameters and shape), under the effect's name.
            const EffectDescriptor* maskDesc = reg.find(QLatin1String(kMaskDescriptorId));
            const EffectDescriptor* fxDesc = reg.find(fx.type);
            const QString groupName = fxDesc ? fxDesc->name : fx.type;
            const QString groupId = QStringLiteral("fx:%1").arg(fx.id);
            QVector<AnimatedParam> part;
            QSet<QString> listed;
            appendGroup(part, listed, fx.mask->params, maskPath(fx.id, QString()), groupId,
                maskDesc, true);
            if (fx.mask->path.isAnimated()) {
                part.append({maskPath(fx.id, maskkeys::Shape), groupId, groupName,
                    QCoreApplication::translate("kk::KeyframeOps", "Shape"), 0.0,
                    double(std::max<qsizetype>(1, fx.mask->path.timing.keys.size() - 1))});
            }
            for (AnimatedParam& p : part) {
                p.groupName = groupName;
                out.append(p);
            }
        }
        if (!fx.params.isAnimated())
            continue;
        QSet<QString> listed;
        const QString prefix = effectPath(fx.id, QString());
        appendGroup(out, listed, fx.params, prefix, prefix.chopped(1), reg.find(fx.type), true);
    }
    // Color page grade: one group per node with keyframes ("Color 01", ...), node keys first,
    // then its windows' keys ("Window 1: Center X").
    for (int i = 0; i < clip.grade.nodes.size(); ++i) {
        const GradeNode& node = clip.grade.nodes[i];
        if (!node.isAnimated())
            continue;
        const QString groupId = gradePath(node.id, QString()).chopped(1);
        const QString groupName = QCoreApplication::translate("kk::keyframeops", "Color %1")
                                      .arg(gradeNodeName(clip.grade, i));
        for (const QString& key : gradekeys::allKeys()) {
            const auto it = node.params.values.constFind(key);
            if (it == node.params.values.cend() || !it->isAnimated())
                continue;
            const auto [lo, hi] = gradekeys::range(key);
            out.append(
                {gradePath(node.id, key), groupId, groupName, gradekeys::label(key), lo, hi});
        }
        for (int w = 0; w < node.windows.size(); ++w) {
            const GradeWindow& window = node.windows[w];
            const QString prefix
                = QCoreApplication::translate("kk::keyframeops", "Window %1: ").arg(w + 1);
            for (const QString& key : gradewindowkeys::allKeys()) {
                const auto it = window.params.values.constFind(key);
                if (it == window.params.values.cend() || !it->isAnimated())
                    continue;
                const bool angle = key == gradewindowkeys::Rotation;
                out.append({gradeWindowPath(window.id, key), groupId, groupName,
                    prefix + gradewindowkeys::label(key), angle ? -180.0 : 0.0,
                    angle ? 180.0 : 1.0});
            }
        }
    }
    // The retime curve (speed points, core/Retime.h): source frame over clip time.
    if (const auto it = clip.retime.values.constFind(keys::RetimeFrame);
        it != clip.retime.values.cend() && it->isAnimated()) {
        double lo = 0.0, hi = 1.0;
        for (const Keyframe& k : it->keys) {
            lo = std::min(lo, k.value);
            hi = std::max(hi, k.value);
        }
        out.append({memberPath(kRetime, keys::RetimeFrame), kRetime,
            QCoreApplication::translate("kk::keyframeops", "Retime"),
            QCoreApplication::translate("kk::keyframeops", "Retime Frame"), lo, hi});
    }
    return out;
}

// ---- Navigation ----

QVector<int64_t> allKeyFrames(const ClipData& clip)
{
    QVector<int64_t> frames;
    forEachValue(clip, [&](const QString&, const AnimatedValue& v) {
        for (const Keyframe& k : v.keys)
            frames.append(k.frame);
    });
    std::sort(frames.begin(), frames.end());
    frames.erase(std::unique(frames.begin(), frames.end()), frames.end());
    return frames;
}

void clipMarkFrames(const ClipData& clip, std::vector<int64_t>& out)
{
    // The sets of forEachValue() without the retime curve, but no paths are built.
    out.clear();
    auto add = [&out](const AnimatedValue& v) {
        for (const Keyframe& k : v.keys)
            out.push_back(k.frame);
    };
    auto visit = [&add](const ParamSet& set) {
        for (const AnimatedValue& v : set.values)
            add(v);
    };
    visit(clip.transform);
    visit(clip.title);
    for (const TitleLayer& layer : clip.titleLayers)
        visit(layer.params);
    visit(clip.audio);
    for (const MaskData& mask : clip.masks) {
        visit(mask.params);
        add(mask.path.timing);
    }
    for (const EffectInstance& fx : clip.effects) {
        visit(fx.params);
        if (fx.mask) {
            visit(fx.mask->params);
            add(fx.mask->path.timing);
        }
    }
    for (const GradeNode& node : clip.grade.nodes) {
        visit(node.params);
        for (const GradeWindow& w : node.windows)
            visit(w.params);
    }
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());
}

QVector<int64_t> clipMarkFrames(const ClipData& clip)
{
    const QString retime = kRetime + QLatin1Char('/');
    QVector<int64_t> frames;
    forEachValue(clip, [&](const QString& path, const AnimatedValue& v) {
        if (path.startsWith(retime))
            return;
        for (const Keyframe& k : v.keys)
            frames.append(k.frame);
    });
    std::sort(frames.begin(), frames.end());
    frames.erase(std::unique(frames.begin(), frames.end()), frames.end());
    return frames;
}

std::vector<int64_t> withKeySnapTargets(std::vector<int64_t> candidates, const TimelineData& data,
    const QVector<quint64>& clipIds, const QVector<KeyframeRef>& excludeKeys)
{
    const QString retime = kRetime + QLatin1Char('/');
    for (const quint64 id : clipIds) {
        const ClipData* clip = editops::clipById(data, id);
        if (!clip)
            continue;
        forEachValue(*clip, [&](const QString& path, const AnimatedValue& v) {
            if (path.startsWith(retime))
                return;
            for (const Keyframe& k : v.keys) {
                if (k.frame < 0 || k.frame >= clip->duration)
                    continue; // trimmed away: not on screen as a key of the clip's body
                if (!excludeKeys.isEmpty() && excludeKeys.contains(KeyframeRef {id, path, k.frame}))
                    continue;
                candidates.push_back(clip->start + k.frame);
            }
        });
    }
    std::sort(candidates.begin(), candidates.end());
    candidates.erase(std::unique(candidates.begin(), candidates.end()), candidates.end());
    return candidates;
}

std::optional<int64_t> adjacentKeyFrame(const ClipData& clip, int64_t localFrame, bool forward)
{
    std::optional<int64_t> best;
    forEachValue(clip, [&](const QString&, const AnimatedValue& v) {
        const auto f = forward ? v.nextKeyFrame(localFrame) : v.previousKeyFrame(localFrame);
        if (f && (!best || (forward ? *f < *best : *f > *best)))
            best = f;
    });
    return best;
}

QVector<KeyframeRef> keysAt(const ClipData& clip, int64_t localFrame)
{
    QVector<KeyframeRef> refs;
    forEachValue(clip, [&](const QString& path, const AnimatedValue& v) {
        if (v.hasKeyAt(localFrame))
            refs.append({clip.id, path, localFrame});
    });
    return refs;
}

QVector<KeyframeRef> allKeys(const ClipData& clip)
{
    QVector<KeyframeRef> refs;
    forEachValue(clip, [&](const QString& path, const AnimatedValue& v) {
        for (const Keyframe& k : v.keys)
            refs.append({clip.id, path, k.frame});
    });
    return refs;
}

QVector<KeyframeRef> keysInRange(
    const ClipData& clip, int64_t fromFrame, int64_t toFrame, const QVector<QString>& paths)
{
    QVector<KeyframeRef> refs;
    forEachValue(clip, [&](const QString& path, const AnimatedValue& v) {
        if (!paths.isEmpty() && !paths.contains(path))
            return;
        for (const Keyframe& k : v.keys) {
            if (k.frame >= fromFrame && k.frame <= toFrame)
                refs.append({clip.id, path, k.frame});
        }
    });
    // Compositing node parameters ("node/<id>/<key>"): the dope sheet of the Compositing page
    // box-selects them too (they are not part of forEachValue, so clip-wide commands stay).
    if (clip.composition) {
        for (const CompNode& node : clip.composition->nodes) {
            for (auto it = node.params.values.cbegin(); it != node.params.values.cend(); ++it) {
                const QString path = nodePath(node.id, it.key());
                if (!paths.isEmpty() && !paths.contains(path))
                    continue;
                for (const Keyframe& k : it->keys) {
                    if (k.frame >= fromFrame && k.frame <= toFrame)
                        refs.append({clip.id, path, k.frame});
                }
            }
        }
    }
    return refs;
}

// ---- Editing ----

int64_t clampMoveDelta(
    const TimelineData& data, const QVector<KeyframeRef>& refs, int64_t deltaFrames)
{
    int64_t lo = std::numeric_limits<int64_t>::min();
    int64_t hi = std::numeric_limits<int64_t>::max();
    for (const KeyframeRef& r : refs) {
        const ClipData* clip = editops::clipById(data, r.clipId);
        if (!clip)
            continue;
        // A key may stay outside the clip if it already is (trimmed edge), but never moves
        // further out.
        const int64_t first = std::min<int64_t>(0, r.frame);
        const int64_t last = std::max<int64_t>(clip->duration - 1, r.frame);
        lo = std::max(lo, first - r.frame);
        hi = std::min(hi, last - r.frame);
    }
    if (lo > hi)
        return 0;
    return std::clamp(deltaFrames, lo, hi);
}

QVector<KeyframeRef> moveKeys(
    TimelineData& data, const QVector<KeyframeRef>& refs, int64_t deltaFrames)
{
    if (deltaFrames == 0)
        return refs;
    // Group by (clip, path): all moving keys of one value are taken out first and put back at
    // their new frames afterwards, so a key moving onto another moving key's old frame never
    // overwrites it.
    QHash<std::pair<quint64, QString>, QVector<qsizetype>> groups;
    for (qsizetype i = 0; i < refs.size(); ++i)
        groups[{refs[i].clipId, refs[i].paramPath}].append(i);

    QVector<std::optional<KeyframeRef>> moved(refs.size());
    for (auto g = groups.cbegin(); g != groups.cend(); ++g) {
        ClipData* clip = editops::clipById(data, g.key().first);
        AnimatedValue* value = clip ? findValue(*clip, g.key().second) : nullptr;
        if (!value)
            continue;
        QVector<std::pair<qsizetype, Keyframe>> taken;
        for (qsizetype i : g.value()) {
            const qsizetype idx = value->indexOf(refs[i].frame);
            if (idx < 0)
                continue;
            taken.append({i, value->keys[idx]});
            value->keys.remove(idx);
        }
        for (auto& [i, key] : taken) {
            key.frame += deltaFrames;
            value->putKey(key);
            moved[i] = KeyframeRef {refs[i].clipId, refs[i].paramPath, key.frame};
        }
    }
    QVector<KeyframeRef> out;
    out.reserve(refs.size());
    for (const auto& m : moved) {
        if (m)
            out.append(*m);
    }
    normalizeShapes(data, out); // moved shape keys may have changed their order
    return out;
}

namespace {
// Calls fn(key) for every existing key of refs; returns how many were visited.
template<typename F>
int forEachKey(TimelineData& data, const QVector<KeyframeRef>& refs, F&& fn)
{
    int n = 0;
    for (const KeyframeRef& r : refs) {
        ClipData* clip = editops::clipById(data, r.clipId);
        AnimatedValue* value = clip ? findValue(*clip, r.paramPath) : nullptr;
        const qsizetype idx = value ? value->indexOf(r.frame) : -1;
        if (idx < 0)
            continue;
        fn(*value, idx);
        ++n;
    }
    return n;
}
} // namespace

int offsetKeyValues(TimelineData& data, const QVector<KeyframeRef>& refs, double deltaValue)
{
    int n = 0;
    for (const KeyframeRef& r : refs) {
        if (isShapePath(r.paramPath))
            continue; // shape key values are shape indices
        n += forEachKey(
            data, {r}, [&](AnimatedValue& v, qsizetype i) { v.keys[i].value += deltaValue; });
    }
    return n;
}

int deleteKeys(
    TimelineData& data, const QVector<KeyframeRef>& refs, std::optional<int64_t> playhead)
{
    // The value each touched parameter shows at the playhead before anything is removed: a
    // parameter whose every key goes keeps it (spec 49.1), whatever order the refs come in.
    QHash<QPair<quint64, QString>, double> shown;
    if (playhead) {
        for (const KeyframeRef& r : refs) {
            const QPair<quint64, QString> id(r.clipId, r.paramPath);
            const ClipData* clip = editops::clipById(data, r.clipId);
            const AnimatedValue* value = clip ? findValue(*clip, r.paramPath) : nullptr;
            if (!value || shown.contains(id) || isShapePath(r.paramPath))
                continue;
            const int64_t last = std::max<int64_t>(0, clip->duration - 1);
            shown.insert(id, value->valueAt(std::clamp<int64_t>(*playhead - clip->start, 0, last)));
        }
    }
    int n = 0;
    for (const KeyframeRef& r : refs) {
        ClipData* clip = editops::clipById(data, r.clipId);
        AnimatedValue* value = clip ? findValue(*clip, r.paramPath) : nullptr;
        if (value && value->hasKeyAt(r.frame)) {
            value->removeKey(r.frame); // the last key's value becomes the constant value
            const auto it = shown.constFind(QPair<quint64, QString>(r.clipId, r.paramPath));
            if (!value->isAnimated() && it != shown.cend())
                value->base = *it;
            ++n;
        }
    }
    normalizeShapes(data, refs);
    return n;
}

int setInterp(TimelineData& data, const QVector<KeyframeRef>& refs, Interp interp)
{
    return forEachKey(
        data, refs, [&](AnimatedValue& v, qsizetype i) { applyInterp(v.keys[i], interp); });
}

int flattenHandles(TimelineData& data, const QVector<KeyframeRef>& refs)
{
    return forEachKey(data, refs, [](AnimatedValue& v, qsizetype i) {
        Keyframe& k = v.keys[i];
        for (KeyHandle* h : {&k.in, &k.out}) {
            if (h->mode == KeyHandle::Mode::Free)
                h->dv = 0.0;
            else
                h->mode = KeyHandle::Mode::Ease;
        }
        k.hold = false;
        k.stepIn = false;
    });
}

int stepKeys(TimelineData& data, const QVector<KeyframeRef>& refs, bool stepIn)
{
    return forEachKey(data, refs, [&](AnimatedValue& v, qsizetype i) {
        Keyframe& k = v.keys[i];
        k.hold = !stepIn;
        k.stepIn = stepIn;
    });
}

namespace {
// The distinct (clip, path) parameters of refs, in order of first appearance, with their frames.
QVector<std::pair<std::pair<quint64, QString>, QVector<int64_t>>> groupByParam(
    const QVector<KeyframeRef>& refs)
{
    QVector<std::pair<std::pair<quint64, QString>, QVector<int64_t>>> out;
    for (const KeyframeRef& r : refs) {
        const std::pair<quint64, QString> id {r.clipId, r.paramPath};
        auto it
            = std::find_if(out.begin(), out.end(), [&](const auto& g) { return g.first == id; });
        if (it == out.end())
            out.append({id, {r.frame}});
        else
            it->second.append(r.frame);
    }
    return out;
}
} // namespace

QVector<KeyframeRef> reverseKeys(TimelineData& data, const QVector<KeyframeRef>& refs)
{
    QVector<KeyframeRef> out;
    for (const auto& [id, frames] : groupByParam(refs)) {
        ClipData* clip = editops::clipById(data, id.first);
        AnimatedValue* value = clip ? findValue(*clip, id.second) : nullptr;
        if (!value || isShapePath(id.second))
            continue;
        for (int64_t f : value->reverseKeys(frames))
            out.append({id.first, id.second, f});
    }
    return out;
}

QVector<KeyframeRef> stretchKeys(
    TimelineData& data, const QVector<KeyframeRef>& refs, double pivot, double factor)
{
    QVector<KeyframeRef> out;
    for (const auto& [id, frames] : groupByParam(refs)) {
        ClipData* clip = editops::clipById(data, id.first);
        AnimatedValue* value = clip ? findValue(*clip, id.second) : nullptr;
        if (!value || isShapePath(id.second))
            continue;
        for (int64_t f : value->stretchKeys(frames, pivot, factor))
            out.append({id.first, id.second, f});
    }
    return out;
}

int setExtrapolation(
    TimelineData& data, const QVector<KeyframeRef>& params, bool pre, bool post, Extrapolation mode)
{
    int n = 0;
    for (const auto& [id, frames] : groupByParam(params)) {
        ClipData* clip = editops::clipById(data, id.first);
        AnimatedValue* value = clip ? findValue(*clip, id.second) : nullptr;
        if (!value || !value->isAnimated() || isShapePath(id.second))
            continue;
        if (pre)
            value->pre = mode;
        if (post)
            value->post = mode;
        ++n;
    }
    return n;
}

bool setHandle(TimelineData& data, const KeyframeRef& ref, HandleSide side, double dtFrames,
    double dv, bool keepSmooth)
{
    ClipData* clip = editops::clipById(data, ref.clipId);
    AnimatedValue* value = clip ? findValue(*clip, ref.paramPath) : nullptr;
    const qsizetype idx = value ? value->indexOf(ref.frame) : -1;
    if (idx < 0)
        return false;
    dtFrames = std::max(dtFrames, 1e-3); // a zero-length handle has no direction
    // Geometry of the other handle before the change (resolved, so presets keep their look).
    const auto other = side == HandleSide::In ? value->outHandle(idx) : value->inHandle(idx);
    Keyframe& k = value->keys[idx];
    KeyHandle& h = side == HandleSide::In ? k.in : k.out;
    KeyHandle& o = side == HandleSide::In ? k.out : k.in;
    h = KeyHandle {KeyHandle::Mode::Free, dtFrames, dv};
    k.hold = false;
    k.stepIn = false;
    if (keepSmooth && o.mode != KeyHandle::Mode::Linear) {
        // Same slope on both sides (both dv conventions are slope * dt), other length kept.
        const double slope = dv / dtFrames;
        const double len = other.first > 0 ? other.first : dtFrames;
        o = KeyHandle {KeyHandle::Mode::Free, len, slope * len};
    }
    return true;
}

bool handleShown(const AnimatedValue& v, qsizetype i, bool out)
{
    if (i < 0 || i >= v.keys.size())
        return false;
    if (out && (i + 1 >= v.keys.size() || v.keys[i].hold || v.keys[i + 1].stepIn))
        return false;
    if (!out && (i == 0 || v.keys[i - 1].hold || v.keys[i].stepIn))
        return false;
    return (out ? v.keys[i].out.mode : v.keys[i].in.mode) != KeyHandle::Mode::Linear;
}

int moveHandles(TimelineData& data, const TimelineData& origin, const QVector<KeyframeRef>& refs,
    HandleSide side, double deltaFrames, const QVector<double>& deltaValues, bool keepSmooth)
{
    const bool out = side == HandleSide::Out;
    const double sign = out ? 1.0 : -1.0; // the in handle's dt / dv count towards the key
    int n = 0;
    for (qsizetype r = 0; r < refs.size(); ++r) {
        const ClipData* clip = editops::clipById(origin, refs[r].clipId);
        const AnimatedValue* value = clip ? findValue(*clip, refs[r].paramPath) : nullptr;
        const qsizetype idx = value ? value->indexOf(refs[r].frame) : -1;
        if (idx < 0 || !handleShown(*value, idx, out) || isShapePath(refs[r].paramPath))
            continue;
        const auto h = out ? value->outHandle(idx) : value->inHandle(idx);
        const double dv = r < deltaValues.size() ? deltaValues[r] : 0.0;
        if (setHandle(data, refs[r], side, h.first + sign * deltaFrames, h.second + sign * dv,
                keepSmooth))
            ++n;
    }
    return n;
}

KeyClipboard copyKeys(const TimelineData& data, const QVector<KeyframeRef>& refs)
{
    KeyClipboard board;
    if (refs.isEmpty())
        return board;
    const quint64 clipId = refs.front().clipId;
    const ClipData* clip = editops::clipById(data, clipId);
    if (!clip)
        return board;
    int64_t first = std::numeric_limits<int64_t>::max();
    for (const KeyframeRef& r : refs) {
        if (r.clipId == clipId)
            first = std::min(first, r.frame);
    }
    for (const KeyframeRef& r : refs) {
        const AnimatedValue* value = r.clipId == clipId ? findValue(*clip, r.paramPath) : nullptr;
        const qsizetype idx = value ? value->indexOf(r.frame) : -1;
        if (idx < 0)
            continue;
        KeyClipboard::Entry entry {r.paramPath, r.frame - first, value->keys[idx], {}};
        if (const AnimatedPath* shape = resolveShape(*clip, r.paramPath))
            entry.shape = shape->shapes.value(idx);
        board.entries.append(entry);
    }
    return board;
}

QVector<KeyframeRef> pasteKeys(
    TimelineData& data, quint64 clipId, const KeyClipboard& board, int64_t localFrame)
{
    QVector<KeyframeRef> out;
    ClipData* clip = editops::clipById(data, clipId);
    if (!clip)
        return out;
    for (const KeyClipboard::Entry& e : board.entries) {
        if (isShapePath(e.path)) {
            AnimatedPath* shape = resolveShape(*clip, e.path);
            if (!shape || (shape->pointCount() != e.shape.size() && shape->pointCount() != 0))
                continue; // another mask, or a different number of points
            const int64_t frame = localFrame + e.offset;
            shape->setKey(frame, e.shape);
            const qsizetype idx = shape->timing.indexOf(frame);
            if (idx >= 0) {
                // Keep the copied easing (setKey gave the new key the default preset).
                Keyframe& k = shape->timing.keys[idx];
                k.in = e.key.in;
                k.out = e.key.out;
                k.hold = e.key.hold;
                k.stepIn = e.key.stepIn;
            }
            out.append({clipId, e.path, frame});
            continue;
        }
        QString key;
        ParamSet* set = resolveSet(*clip, e.path, &key);
        if (!set || key.isEmpty())
            continue; // e.g. an effect instance this clip does not have
        AnimatedValue& value = set->animated(key, defaultBase(*clip, e.path, key));
        Keyframe k = e.key;
        k.frame = localFrame + e.offset;
        value.putKey(k);
        out.append({clipId, e.path, k.frame});
    }
    return out;
}

QVector<KeyframeRef> applyEasing(
    TimelineData& data, const QVector<KeyframeRef>& refs, const easing::Preset& preset)
{
    QVector<KeyframeRef> out = refs;
    for (const auto& [id, framesIn] : groupByParam(refs)) {
        ClipData* clip = editops::clipById(data, id.first);
        AnimatedValue* value = clip ? findValue(*clip, id.second) : nullptr;
        if (!value || isShapePath(id.second))
            continue;
        QVector<int64_t> frames = framesIn;
        std::sort(frames.begin(), frames.end());
        frames.erase(std::unique(frames.begin(), frames.end()), frames.end());
        // The segments, as (start frame, end frame) pairs, before any key is inserted.
        QVector<std::pair<int64_t, int64_t>> segments;
        if (frames.size() >= 2) {
            for (qsizetype i = 0; i + 1 < frames.size(); ++i)
                segments.append({frames[i], frames[i + 1]});
        } else if (const qsizetype idx = value->indexOf(frames.first());
                   idx >= 0 && idx + 1 < value->keys.size()) {
            segments.append({frames.first(), value->keys[idx + 1].frame});
        }
        for (const auto& [from, to] : segments) {
            // Selected keys need not be neighbours: ease every segment in between.
            QVector<int64_t> starts;
            for (const Keyframe& k : std::as_const(value->keys)) {
                if (k.frame >= from && k.frame < to)
                    starts.append(k.frame);
            }
            for (int64_t start : starts) {
                const qsizetype idx = value->indexOf(start);
                QVector<int64_t> added;
                if (idx >= 0 && easing::applyToSegment(*value, idx, preset, &added)) {
                    for (int64_t f : added)
                        out.append({id.first, id.second, f});
                }
            }
        }
    }
    return out;
}

std::optional<easing::Preset> segmentEasing(const TimelineData& data, const KeyframeRef& ref)
{
    const ClipData* clip = editops::clipById(data, ref.clipId);
    const AnimatedValue* value = clip ? findValue(*clip, ref.paramPath) : nullptr;
    if (!value || isShapePath(ref.paramPath))
        return std::nullopt;
    return easing::fromSegment(*value, value->indexOf(ref.frame));
}

} // namespace kk::keyframeops
