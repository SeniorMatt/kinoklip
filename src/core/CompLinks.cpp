// SPDX-License-Identifier: GPL-3.0-or-later
// Parameter links: resolving, cycle checks and Connect To. See CompLinks.h.
#include "core/CompLinks.h"

#include "core/CompGroups.h"
#include "core/Expression.h"
#include "core/Modifiers.h"
#include "core/NodeRegistry.h"
#include "core/TextExpression.h"

#include <QSet>

#include <algorithm>
#include <cmath>
#include <functional>

namespace kk::complinks {

namespace {

QString squeezed(const QString& s)
{
    QString out;
    for (const QChar c : s) {
        if (!c.isSpace() && c != QLatin1Char('.'))
            out.append(c.toLower());
    }
    return out;
}

const CompNode* nodeByName(const Composition& comp, const QString& name)
{
    for (const CompNode& n : comp.nodes) {
        if (n.name.compare(name, Qt::CaseInsensitive) == 0)
            return &n;
    }
    return nullptr;
}

/// The references of a modifier as ParamTargets (unknown ones are skipped).
QVector<std::pair<QString, ParamTarget>> referencesOf(
    const Composition& comp, const CompNode& node, const ParamModifier& m)
{
    QVector<std::pair<QString, ParamTarget>> out;
    if (!m.enabled)
        return out;
    if (m.kind == ModifierKind::Connect) {
        if (m.targetNode != 0)
            out.append({QString(), ParamTarget {m.targetNode, m.targetKey}});
    } else if (m.kind == ModifierKind::Expression) {
        if (const auto program = expr::Program::compile(m.text)) {
            for (const QString& ref : program->references()) {
                if (const auto t = findReference(comp, node, ref))
                    out.append({ref, *t});
            }
        }
    }
    return out;
}

struct Resolver
{
    Composition& comp;
    double frame;
    QSet<QString> done, active; // "node:key"
    double fps = 25.0;
    double timecodeOffset = 0.0;

    /// Fills every text formula of @p node with its text for this frame.
    void resolveText(CompNode& node)
    {
        const QStringList keys = node.params.statics.keys();
        for (const QString& ekey : keys) {
            if (!textexpr::isExpressionKey(ekey))
                continue;
            const QString text = node.params.statics.value(ekey).toString();
            const auto program = textexpr::Program::compile(text);
            if (!program)
                continue; // an invalid formula: the stored text stays
            QVector<double> values;
            bool ok = true;
            for (const QString& ref : program->references()) {
                const auto target = findReference(comp, node, ref);
                CompNode* other = target ? comp.node(target->node) : nullptr;
                if (!other) {
                    ok = false; // a reference that does not exist: the stored text stays
                    break;
                }
                resolve(*other, target->key);
                values.append(other->params.valueAtTime(target->key, frame, 0.0));
            }
            if (!ok)
                continue;
            textexpr::Context ctx;
            ctx.time = frame;
            ctx.fps = fps;
            ctx.timecodeOffset = timecodeOffset;
            node.params.statics.insert(
                textexpr::parameterOf(ekey), program->evaluate(ctx, values.constData()));
        }
    }

    void resolve(CompNode& node, const QString& key)
    {
        const QString token = QString::number(node.id) + QLatin1Char(':') + key;
        if (done.contains(token) || active.contains(token))
            return;
        const auto it = node.params.values.constFind(key);
        if (it == node.params.values.cend() || it->modifiers.isEmpty()) {
            done.insert(token);
            return;
        }
        active.insert(token);
        const QVector<ParamModifier> mods = it->modifiers;
        for (const ParamModifier& m : mods) {
            for (const auto& [ref, target] : referencesOf(comp, node, m)) {
                CompNode* other = comp.node(target.node);
                if (!other)
                    continue;
                const QString otherToken
                    = QString::number(other->id) + QLatin1Char(':') + target.key;
                if (active.contains(otherToken))
                    continue; // a cycle: this reference stays unfilled
                resolve(*other, target.key);
                const double v = other->params.valueAtTime(target.key, frame, 0.0);
                const QString bkey = ref.isEmpty() ? m.id : m.id + QLatin1Char('/') + ref;
                node.params.bound.values.insert(bkey, v);
            }
        }
        active.remove(token);
        done.insert(token);
    }
};

} // namespace

QString paramLabel(const CompNode& node, const QString& key)
{
    for (const MacroControl& c : node.controls) {
        if (c.key == key)
            return c.label;
    }
    if (const NodeDescriptor* d = NodeRegistry::instance().find(node.type)) {
        if (const ParamDescriptor* p = d->param(key))
            return p->label;
    }
    return key;
}

QString pointPartner(const CompNode& node, const QString& key)
{
    const NodeDescriptor* d = NodeRegistry::instance().find(node.type);
    if (!d || key.size() < 2)
        return {};
    const QChar last = key.back();
    if (last != QLatin1Char('X') && last != QLatin1Char('Y'))
        return {};
    const QString other = key.left(key.size() - 1) + (last == QLatin1Char('X') ? QLatin1Char('Y') : QLatin1Char('X'));
    const ParamDescriptor* p = d->param(other);
    const ParamDescriptor* self = d->param(key);
    return p && p->isScalar() && self && self->isScalar() ? other : QString();
}

QStringList addModifier(Composition& comp, quint64 node, const QString& key, ModifierKind kind, int64_t frame)
{
    CompNode* n = comp.node(node);
    if (!n || key.isEmpty() || modifiers::isControlKey(key))
        return {};
    if (kind == ModifierKind::Expression && modifiers::first(n->params, key, kind))
        return {};
    QStringList keys {key};
    const bool pair = kind == ModifierKind::Perturb || kind == ModifierKind::Wiggle
        || kind == ModifierKind::Path;
    const QString partner = pair ? pointPartner(*n, key) : QString();
    if (!partner.isEmpty())
        keys.append(partner);
    QStringList ids;
    for (const QString& k : keys) {
        if (kind == ModifierKind::Path && modifiers::first(n->params, k, kind))
            continue;
        const QString id = modifiers::add(n->params, k, kind);
        if (kind == ModifierKind::Path)
            modifiers::seedPath(n->params, k, id, frame);
        ids.append(id);
    }
    return ids;
}

std::optional<ParamTarget> findReference(
    const Composition& comp, const CompNode& self, const QString& ref)
{
    const CompNode* node = &self;
    QString param = ref;
    const qsizetype dot = ref.indexOf(QLatin1Char('.'));
    if (dot > 0) {
        node = nodeByName(comp, ref.left(dot));
        param = ref.mid(dot + 1);
    }
    if (!node)
        return std::nullopt;
    const QString want = squeezed(param);
    const NodeDescriptor* d = NodeRegistry::instance().find(node->type);
    if (d) {
        for (const ParamDescriptor& p : d->params) {
            if (!p.isScalar())
                continue;
            if (squeezed(p.key) == want || squeezed(p.label) == want)
                return ParamTarget {node->id, p.key};
        }
    }
    for (const MacroControl& c : node->controls) {
        if (squeezed(c.label) == want || squeezed(c.key) == want)
            return ParamTarget {node->id, c.key};
    }
    for (auto it = node->params.values.cbegin(); it != node->params.values.cend(); ++it) {
        if (!modifiers::isControlKey(it.key()) && squeezed(it.key()) == want)
            return ParamTarget {node->id, it.key()};
    }
    return std::nullopt;
}

void expandMultiMerge(Composition& comp)
{
    const QVector<quint64> ids = [&] {
        QVector<quint64> v;
        for (const CompNode& n : comp.nodes)
            if (n.type == nodetypes::MultiMerge)
                v << n.id;
        return v;
    }();
    for (const quint64 id : ids) {
        const CompNode multi = *comp.node(id);
        // The layers that are connected and on, lowest first.
        QVector<int> layers;
        for (int i = 1; i <= multimerge::kLayers; ++i) {
            const auto it = multi.inputs.constFind(multimerge::port(i));
            const auto on = multi.params.statics.constFind(multimerge::key(i, "on"));
            if (it != multi.inputs.cend() && it->isConnected()
                && (on == multi.params.statics.cend() || on->toBool()))
                layers << i;
        }
        // The Merge that takes layer @p i over the picture @p below.
        const auto mergeOf = [&](CompNode& m, int i, NodeLink below) {
            m.type = nodetypes::Merge;
            m.inputs.clear();
            m.inputs.insert(nodeports::Background, below);
            m.inputs.insert(nodeports::Foreground, multi.inputs.value(multimerge::port(i)));
            m.params = ParamSet {};
            const auto copy = [&](const char* from, const QString& to) {
                const auto v = multi.params.values.constFind(multimerge::key(i, from));
                if (v != multi.params.values.cend())
                    m.params.values.insert(to, *v);
            };
            copy("opacity", nodekeys::Opacity);
            copy("cx", nodekeys::CenterX);
            copy("cy", nodekeys::CenterY);
            copy("size", nodekeys::Size);
            copy("angle", nodekeys::Angle);
            const auto mode = multi.params.statics.constFind(multimerge::key(i, "blend"));
            if (mode != multi.params.statics.cend())
                m.params.statics.insert(nodekeys::BlendMode, *mode);
        };
        const NodeLink background = multi.inputs.value(nodeports::Background);
        if (layers.isEmpty()) { // just the background
            CompNode* self = comp.node(id);
            self->type = nodetypes::Merge;
            self->inputs.clear();
            self->inputs.insert(nodeports::Background, background);
            self->params = ParamSet {};
            continue;
        }
        NodeLink below = background;
        for (int n = 0; n + 1 < layers.size(); ++n) {
            CompNode step;
            step.id = comp.allocateId();
            step.type = nodetypes::Merge;
            step.name = multi.name + QStringLiteral("_%1").arg(layers[n]);
            step.group = multi.group;
            mergeOf(step, layers[n], below);
            below = NodeLink {step.id, 0};
            comp.nodes.append(step);
        }
        CompNode* self = comp.node(id); // the last layer replaces the node itself (same id)
        mergeOf(*self, layers.last(), below);
    }
}

namespace {

/// A repeatable random number in [-1, 1] for copy @p copy, jitter channel @p channel and @p seed
/// (splitmix64, so the same seed always gives the same placement on every machine).
double dupRandom(int seed, int copy, int channel)
{
    quint64 z = quint64(seed) * 0x9E3779B97F4A7C15ull + quint64(copy) * 0xBF58476D1CE4E5B9ull
        + quint64(channel + 1) * 0x94D049BB133111EBull;
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    z ^= z >> 31;
    return double(z >> 11) / double(1ull << 53) * 2.0 - 1.0;
}

} // namespace

void expandDuplicate(Composition& comp)
{
    namespace k = nodekeys;
    QVector<quint64> ids;
    for (const CompNode& n : comp.nodes)
        if (n.type == nodetypes::Duplicate)
            ids << n.id;
    for (const quint64 id : ids) {
        const CompNode dup = *comp.node(id);
        const ParamSet& P = dup.params;
        const NodeLink fg = dup.inputs.value(nodeports::Foreground);
        const NodeLink background = dup.inputs.value(nodeports::Background);
        if (!fg.isConnected()) { // nothing to copy: the background passes through
            CompNode* self = comp.node(id);
            self->type = nodetypes::Merge;
            self->inputs.clear();
            self->inputs.insert(nodeports::Background, background);
            self->params = ParamSet {};
            continue;
        }
        const int copies = std::clamp(int(std::lround(P.value(k::DupCopies, 0, 3.0))), 1,
            k::kDupMaxCopies);
        const bool firstAtZero = P.staticValue(k::DupFirstAtZero, true).toBool();
        const int seed = int(std::lround(P.value(k::DupSeed, 0, 1.0)));
        // The keyframeable value built from @p keys: sampled at every key frame of those
        // parameters (linear between), or a plain value when none is animated.
        const auto build = [&](const QStringList& keys, const std::function<double(int64_t)>& fn) {
            QSet<int64_t> frames;
            for (const QString& key : keys) {
                const auto it = P.values.constFind(key);
                if (it != P.values.cend())
                    for (const Keyframe& kf : it->keys)
                        frames.insert(kf.frame);
            }
            AnimatedValue v(fn(0));
            QList<int64_t> sorted = frames.values();
            std::sort(sorted.begin(), sorted.end());
            for (const int64_t f : sorted)
                v.setKey(f, fn(f), Interp::Linear);
            return v;
        };
        NodeLink below = background;
        for (int c = 0; c < copies; ++c) {
            const int steps = firstAtZero ? c : c + 1;
            NodeLink source = fg;
            const auto delay = P.values.constFind(k::DupTimeOffset);
            if (delay != P.values.cend() && (delay->isAnimated() || delay->base != 0.0)
                && steps != 0) {
                CompNode t;
                t.id = comp.allocateId();
                t.type = nodetypes::TimeSpeed;
                t.name = dup.name + QStringLiteral("_t%1").arg(c + 1);
                t.group = dup.group;
                t.inputs.insert(nodeports::Input, fg);
                t.params.values.insert(k::TimeDelay,
                    build({k::DupTimeOffset}, [&](int64_t f) {
                        return steps * P.value(k::DupTimeOffset, f, 0.0);
                    }));
                t.params.setBase(k::TimeSpeedKey, 1.0);
                comp.nodes.append(t);
                source = NodeLink {t.id, 0};
            }
            CompNode step;
            CompNode* m = &step;
            if (c + 1 == copies) {
                m = comp.node(id); // the last copy replaces the node itself (same id)
            } else {
                step.id = comp.allocateId();
                step.name = dup.name + QStringLiteral("_%1").arg(c + 1);
                step.group = dup.group;
            }
            m->type = nodetypes::Merge;
            m->inputs.clear();
            m->params = ParamSet {};
            m->inputs.insert(nodeports::Background, below);
            m->inputs.insert(nodeports::Foreground, source);
            const auto r = [&](int channel) { return dupRandom(seed, c, channel); };
            const auto at = [&](const QString& key, int64_t f, double def) {
                return P.value(key, f, def);
            };
            const auto put = [&](const QString& key, const QStringList& keys,
                                 const std::function<double(int64_t)>& fn) {
                m->params.values.insert(key, build(keys, fn));
            };
            put(k::CenterX, {k::CenterX, k::DupJitterCx}, [&](int64_t f) {
                return 0.5 + steps * (at(k::CenterX, f, 0.5) - 0.5) + at(k::DupJitterCx, f, 0) * r(0);
            });
            put(k::CenterY, {k::CenterY, k::DupJitterCy}, [&](int64_t f) {
                return 0.5 + steps * (at(k::CenterY, f, 0.5) - 0.5) + at(k::DupJitterCy, f, 0) * r(1);
            });
            put(k::PivotX, {k::PivotX, k::DupJitterPx}, [&](int64_t f) {
                return at(k::PivotX, f, 0.5) + at(k::DupJitterPx, f, 0) * r(2);
            });
            put(k::PivotY, {k::PivotY, k::DupJitterPy}, [&](int64_t f) {
                return at(k::PivotY, f, 0.5) + at(k::DupJitterPy, f, 0) * r(3);
            });
            put(k::Size, {k::Size, k::DupJitterSize}, [&](int64_t f) {
                return std::max(0.0, std::pow(at(k::Size, f, 1.0), steps)
                                         * (1.0 + at(k::DupJitterSize, f, 0) * r(4)));
            });
            put(k::Angle, {k::Angle, k::DupJitterAngle}, [&](int64_t f) {
                return steps * at(k::Angle, f, 0.0) + at(k::DupJitterAngle, f, 0) * r(5);
            });
            put(k::Opacity, {k::Opacity, k::DupJitterGain}, [&](int64_t f) {
                return std::clamp(std::pow(at(k::Opacity, f, 1.0), steps)
                        * (1.0 + at(k::DupJitterGain, f, 0) * std::min(0.0, r(6))),
                    0.0, 1.0);
            });
            for (const QString& key : {k::SubAdd, k::BurnIn}) {
                const auto v = P.values.constFind(key);
                if (v != P.values.cend())
                    m->params.values.insert(key, *v);
            }
            for (const QString& key : {k::BlendMode, k::Operation}) {
                const auto v = P.statics.constFind(key);
                if (v != P.statics.cend())
                    m->params.statics.insert(key, *v);
            }
            const bool odd = steps % 2 != 0;
            if (odd && P.staticValue(k::FlipH, false).toBool())
                m->params.statics.insert(k::FlipH, true);
            if (odd && P.staticValue(k::FlipV, false).toBool())
                m->params.statics.insert(k::FlipV, true);
            if (c + 1 < copies) {
                below = NodeLink {step.id, 0};
                comp.nodes.append(step);
            }
        }
    }
}

bool hasLinks(const Composition& comp)
{
    if (compgroups::hasInstances(comp))
        return true;
    for (const CompNode& n : comp.nodes)
        if (n.type == nodetypes::MultiMerge || n.type == nodetypes::Duplicate)
            return true; // expanded into Merge nodes for evaluation
    for (const CompNode& n : comp.nodes) {
        for (auto it = n.params.values.cbegin(); it != n.params.values.cend(); ++it) {
            for (const ParamModifier& m : it->modifiers) {
                if (!m.enabled)
                    continue;
                if (m.kind == ModifierKind::Connect)
                    return true;
                if (m.kind == ModifierKind::Expression) {
                    const auto program = expr::Program::compile(m.text);
                    if (program && !program->references().isEmpty())
                        return true;
                }
            }
        }
        if (textexpr::hasExpressions(n.params))
            return true;
    }
    return false;
}

Composition resolved(const Composition& comp, double frame, double fps, double timecodeOffset)
{
    Composition out = comp;
    compgroups::applyInstances(out);
    Resolver r {out, frame, {}, {}, fps > 0.0 ? fps : 25.0, timecodeOffset};
    for (CompNode& n : out.nodes) {
        for (const QString& key : modifiers::modifiedKeys(n.params))
            r.resolve(n, key);
    }
    for (CompNode& n : out.nodes)
        r.resolveText(n); // after the numbers: a text formula only reads them
    expandMultiMerge(out);
    expandDuplicate(out);
    return out;
}

bool dependsOn(const Composition& comp, const ParamTarget& from, const ParamTarget& to)
{
    QSet<QString> seen;
    const std::function<bool(const ParamTarget&)> visit = [&](const ParamTarget& t) {
        if (t == to)
            return true;
        const QString token = QString::number(t.node) + QLatin1Char(':') + t.key;
        if (seen.contains(token))
            return false;
        seen.insert(token);
        const CompNode* n = comp.node(t.node);
        if (!n)
            return false;
        const auto it = n->params.values.constFind(t.key);
        if (it == n->params.values.cend())
            return false;
        for (const ParamModifier& m : it->modifiers) {
            for (const auto& ref : referencesOf(comp, *n, m)) {
                if (visit(ref.second))
                    return true;
            }
        }
        return false;
    };
    // `from` itself is not the answer: ask about what it reads.
    const CompNode* n = comp.node(from.node);
    if (!n)
        return false;
    const auto it = n->params.values.constFind(from.key);
    if (it == n->params.values.cend())
        return false;
    seen.insert(QString::number(from.node) + QLatin1Char(':') + from.key);
    for (const ParamModifier& m : it->modifiers) {
        for (const auto& ref : referencesOf(comp, *n, m)) {
            if (visit(ref.second))
                return true;
        }
    }
    return false;
}

LinkError connectParam(
    Composition& comp, quint64 node, const QString& key, const ParamTarget& target)
{
    CompNode* n = comp.node(node);
    const CompNode* t = comp.node(target.node);
    if (!n || !t)
        return LinkError::Missing;
    if (node == target.node && key == target.key)
        return LinkError::ToItself;
    const NodeDescriptor* td = NodeRegistry::instance().find(t->type);
    const ParamDescriptor* tp = td ? td->param(target.key) : nullptr;
    const bool macroControl = t->macro
        && std::any_of(t->controls.cbegin(), t->controls.cend(),
            [&](const MacroControl& c) { return c.key == target.key; });
    if (!macroControl && (!tp || !tp->isScalar()))
        return LinkError::NotNumber;
    if (dependsOn(comp, target, ParamTarget {node, key}))
        return LinkError::Cycle;
    // Replace an earlier Connect To.
    if (const ParamModifier* old = modifiers::first(n->params, key, ModifierKind::Connect)) {
        const QString id = old->id;
        modifiers::remove(n->params, key, id);
    }
    const QString id = modifiers::add(n->params, key, ModifierKind::Connect);
    ParamModifier* m = modifiers::find(n->params, key, id);
    m->targetNode = target.node;
    m->targetKey = target.key;
    return LinkError::None;
}

bool disconnectParam(Composition& comp, quint64 node, const QString& key, double frame)
{
    CompNode* n = comp.node(node);
    if (!n)
        return false;
    const ParamModifier* old = modifiers::first(n->params, key, ModifierKind::Connect);
    if (!old)
        return false;
    const QString id = old->id;
    const Composition shown = resolved(comp, frame);
    const double value = shown.node(node) ? shown.node(node)->params.valueAtTime(key, frame, 0.0) : 0.0;
    modifiers::remove(n->params, key, id);
    // Constant value: what it showed, no keys left under it.
    AnimatedValue& av = n->params.animated(key, value);
    av.keys.clear();
    av.base = value;
    return true;
}

QVector<PublishedParam> published(const Composition& comp)
{
    QVector<PublishedParam> out;
    for (const CompNode& n : comp.nodes) {
        for (auto it = n.params.values.cbegin(); it != n.params.values.cend(); ++it) {
            if (modifiers::first(n.params, it.key(), ModifierKind::Publish))
                out.append({n.id, it.key(), n.name + QStringLiteral(" > ") + paramLabel(n, it.key())});
        }
    }
    return out;
}

} // namespace kk::complinks
