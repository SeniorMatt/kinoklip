// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/ProjectMerge.h"

#include "core/Project.h"
#include "pack/ProjectPackage.h"

#include <QCoreApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMap>
#include <QSet>

#include <algorithm>
#include <functional>
#include <optional>

namespace kk::merge {

namespace {

QString tr(const char* text)
{
    return QCoreApplication::translate("kk::merge", text);
}

const QStringList kTrackLists {QStringLiteral("videoTracks"), QStringLiteral("audioTracks"),
    QStringLiteral("subtitleTracks")};
/// Where a clip is and what part of its source it shows: these only make sense together.
const QStringList kTiming {QStringLiteral("@track"), QStringLiteral("start"),
    QStringLiteral("duration"), QStringLiteral("sourceInUs"), QStringLiteral("sourceDurationUs"),
    QStringLiteral("retime"), QStringLiteral("loop"), QStringLiteral("transitionIn"),
    QStringLiteral("transitionOut"), QStringLiteral("fadeIn"), QStringLiteral("fadeOut")};

quint64 asId(const QJsonValue& v)
{
    return quint64(v.toInteger());
}

/// The things of one kind, by key, in their order.
struct Keyed
{
    QStringList order;
    QHash<QString, QJsonObject> map;

    void add(const QString& key, const QJsonObject& value)
    {
        if (!map.contains(key))
            order << key;
        map.insert(key, value);
    }
    [[nodiscard]] bool has(const QString& key) const { return map.contains(key); }
};

Keyed keyed(const QJsonArray& array, const char* key)
{
    Keyed out;
    for (const QJsonValue& v : array) {
        const QJsonObject o = v.toObject();
        out.add(o.value(QLatin1String(key)).toVariant().toString(), o);
    }
    return out;
}

/// The keys of all three: mine's order, then what only theirs has after its neighbour there, then
/// what only base has.
QStringList keyOrder(const Keyed& base, const Keyed& mine, const Keyed& theirs)
{
    QStringList order = mine.order;
    for (qsizetype i = 0; i < theirs.order.size(); ++i) {
        const QString& key = theirs.order.at(i);
        if (order.contains(key))
            continue;
        qsizetype at = 0;
        for (qsizetype j = i - 1; j >= 0; --j) {
            if (const qsizetype found = order.indexOf(theirs.order.at(j)); found >= 0) {
                at = found + 1;
                break;
            }
        }
        order.insert(at, key);
    }
    for (const QString& key : base.order)
        if (!order.contains(key))
            order << key;
    return order;
}

struct Context
{
    const Choices& choices;
    Result& result;

    bool takeTheirs(const QString& id, const QString& where, const QString& mine,
        const QString& theirs)
    {
        const bool listed = std::any_of(result.conflicts.cbegin(), result.conflicts.cend(),
            [&id](const Conflict& c) { return c.id == id; });
        if (!listed)
            result.conflicts.append({id, where, mine, theirs});
        return choices.value(id, false);
    }
};

QString describeKeys(const QStringList& keys)
{
    QStringList words;
    for (const QString& k : keys) {
        const QString word = kTiming.contains(k) ? tr("position or length")
            : k == QLatin1String("grade")        ? tr("grade")
            : k == QLatin1String("effects")      ? tr("effects")
            : k == QLatin1String("name")         ? tr("name")
                                                 : k;
        if (!words.contains(word))
            words << word;
    }
    return tr("changed: %1").arg(words.join(QStringLiteral(", ")));
}

QStringList changedKeys(const QJsonObject& from, const QJsonObject& to)
{
    QStringList keys = from.keys() + to.keys();
    keys.removeDuplicates();
    keys.removeIf([&](const QString& k) { return from.value(k) == to.value(k); });
    return keys;
}

/// Three-way merge of one thing; empty optional = the thing is not there.
std::optional<QJsonObject> mergeThing(Context& ctx, const QString& id, const QString& where,
    const std::optional<QJsonObject>& base, const std::optional<QJsonObject>& mine,
    const std::optional<QJsonObject>& theirs, const QStringList& group = {})
{
    if (mine == theirs || theirs == base)
        return mine;
    if (mine == base) {
        ctx.result.changes << (!theirs ? tr("%1: removed").arg(where)
                : !mine                ? tr("%1: added").arg(where)
                                       : tr("%1: %2").arg(
                                             where, describeKeys(changedKeys(*mine, *theirs))));
        ctx.result.changes.removeDuplicates();
        return theirs;
    }
    if (!base || !mine || !theirs) {
        // Removed on one side and changed on the other, or two different new things.
        auto words = [&](const std::optional<QJsonObject>& side) {
            if (!side)
                return tr("removed");
            return base ? describeKeys(changedKeys(*base, *side)) : tr("added");
        };
        return ctx.takeTheirs(id, where, words(mine), words(theirs)) ? theirs : mine;
    }
    // Both changed it: property by property (the group as one).
    QJsonObject out = *mine;
    QStringList keys = base->keys() + mine->keys() + theirs->keys();
    keys.removeDuplicates();
    QList<QStringList> units;
    if (!group.isEmpty())
        units << group;
    for (const QString& k : std::as_const(keys))
        if (!group.contains(k))
            units << QStringList {k};
    QStringList clashMine;
    QStringList clashTheirs;
    QList<QStringList> clashes;
    QStringList taken;
    for (const QStringList& unit : std::as_const(units)) {
        auto part = [&unit](const QJsonObject& o) {
            QJsonObject p;
            for (const QString& k : unit)
                if (o.contains(k))
                    p.insert(k, o.value(k));
            return p;
        };
        const QJsonObject b = part(*base);
        const QJsonObject m = part(*mine);
        const QJsonObject t = part(*theirs);
        if (m == t || t == b)
            continue;
        if (m != b) {
            clashes << unit;
            clashMine += changedKeys(b, m);
            clashTheirs += changedKeys(b, t);
            continue;
        }
        taken += changedKeys(m, t);
        for (const QString& k : unit) {
            if (t.contains(k))
                out.insert(k, t.value(k));
            else
                out.remove(k);
        }
    }
    if (!taken.isEmpty())
        ctx.result.changes << tr("%1: %2").arg(where, describeKeys(taken));
    if (!clashes.isEmpty()
        && ctx.takeTheirs(id, where, describeKeys(clashMine), describeKeys(clashTheirs))) {
        for (const QStringList& unit : std::as_const(clashes)) {
            for (const QString& k : unit) {
                if (theirs->contains(k))
                    out.insert(k, theirs->value(k));
                else
                    out.remove(k);
            }
        }
    }
    return out;
}

std::optional<QJsonObject> find(const Keyed& k, const QString& key)
{
    const auto it = k.map.constFind(key);
    return it == k.map.constEnd() ? std::nullopt : std::optional<QJsonObject>(*it);
}

/// Three-way merge of a list of things with a key.
QJsonArray mergeList(Context& ctx, const QString& idPrefix,
    const std::function<QString(const QJsonObject&)>& where, const Keyed& base, const Keyed& mine,
    const Keyed& theirs)
{
    QJsonArray out;
    for (const QString& key : keyOrder(base, mine, theirs)) {
        const auto b = find(base, key);
        const auto m = find(mine, key);
        const auto t = find(theirs, key);
        const QJsonObject sample = m ? *m : t ? *t : *b;
        if (const auto merged
            = mergeThing(ctx, idPrefix + key, where(sample), b, m, t))
            out.append(*merged);
    }
    return out;
}

// ---- Timelines ------------------------------------------------------------------------------

struct Parts
{
    QJsonObject head; ///< the timeline without tracks, markers and nextId
    Keyed tracks; ///< by id; each without "clips", with "@list"
    Keyed clips; ///< by id, each with "@track"
    Keyed markers; ///< by frame
};

Parts split(const QJsonObject& timeline)
{
    Parts p;
    p.head = timeline;
    for (const QString& list : kTrackLists) {
        for (const QJsonValue& v : timeline.value(list).toArray()) {
            QJsonObject track = v.toObject();
            const QString id = track.value(QLatin1String("id")).toVariant().toString();
            for (const QJsonValue& c : track.value(QLatin1String("clips")).toArray()) {
                QJsonObject clip = c.toObject();
                clip.insert(QLatin1String("@track"), track.value(QLatin1String("id")));
                p.clips.add(clip.value(QLatin1String("id")).toVariant().toString(), clip);
            }
            track.remove(QLatin1String("clips"));
            track.insert(QLatin1String("@list"), list);
            p.tracks.add(id, track);
        }
        p.head.remove(list);
    }
    p.markers = keyed(timeline.value(QLatin1String("markers")).toArray(), "frame");
    p.head.remove(QLatin1String("markers"));
    p.head.remove(QLatin1String("nextId"));
    return p;
}

qint64 startOf(const QJsonObject& clip)
{
    return clip.value(QLatin1String("start")).toInteger();
}

qint64 endOf(const QJsonObject& clip)
{
    return startOf(clip) + clip.value(QLatin1String("duration")).toInteger();
}

bool overlaps(const QJsonObject& a, const QJsonObject& b)
{
    return a.value(QLatin1String("@track")) == b.value(QLatin1String("@track"))
        && startOf(a) < endOf(b) && startOf(b) < endOf(a);
}

bool overlapIn(const Keyed& side, const QString& a, const QString& b)
{
    return side.has(a) && side.has(b) && overlaps(side.map[a], side.map[b]);
}

bool samePlace(const Keyed& side, const QString& id, const QJsonObject& clip)
{
    if (!side.has(id))
        return false;
    const QJsonObject& other = side.map[id];
    return other.value(QLatin1String("@track")) == clip.value(QLatin1String("@track"))
        && startOf(other) == startOf(clip) && endOf(other) == endOf(clip);
}

QString clipName(const QString& timeline, const QJsonObject& clip)
{
    return tr("%1, clip \"%2\" at frame %3")
        .arg(timeline, clip.value(QLatin1String("name")).toString())
        .arg(startOf(clip));
}

/// Two clips that each side put there on its own cannot both stay: one side's goes back.
void resolveOverlaps(Context& ctx, const QString& timelineKey, const QString& timeline,
    Keyed& clips, const Parts& mine, const Parts& theirs)
{
    for (int round = 0; round < 1000; ++round) {
        QList<QString> ids = clips.order;
        std::sort(ids.begin(), ids.end(), [&clips](const QString& a, const QString& b) {
            const QJsonObject& x = clips.map[a];
            const QJsonObject& y = clips.map[b];
            const qint64 tx = x.value(QLatin1String("@track")).toInteger();
            const qint64 ty = y.value(QLatin1String("@track")).toInteger();
            return tx != ty ? tx < ty : startOf(x) != startOf(y) ? startOf(x) < startOf(y) : a < b;
        });
        QString first;
        QString second;
        for (qsizetype i = 0; i + 1 < ids.size() && first.isEmpty(); ++i) {
            for (qsizetype j = i + 1; j < ids.size(); ++j) {
                const QString& a = ids.at(i);
                const QString& b = ids.at(j);
                if (!overlaps(clips.map[a], clips.map[b]))
                    break;
                // An overlap one of the documents already had is how it was meant.
                if (!overlapIn(mine.clips, a, b) && !overlapIn(theirs.clips, a, b)) {
                    first = a;
                    second = b;
                    break;
                }
            }
        }
        if (first.isEmpty())
            return;
        const bool takeTheirs = ctx.takeTheirs(
            QStringLiteral("overlap:%1:%2:%3").arg(timelineKey, first, second),
            clipName(timeline, clips.map[first]) + QStringLiteral(" / ")
                + clipName(timeline, clips.map[second]),
            tr("keep my clip in this place"), tr("keep their clip in this place"));
        const Keyed& keep = takeTheirs ? theirs.clips : mine.clips;
        bool changed = false;
        for (const QString& id : {first, second}) {
            if (samePlace(keep, id, clips.map[id]))
                continue;
            if (keep.has(id)) {
                clips.map.insert(id, keep.map[id]);
            } else {
                clips.map.remove(id);
                clips.order.removeAll(id);
            }
            changed = true;
        }
        if (!changed) { // both are where the kept side has them: the second one goes
            clips.map.remove(second);
            clips.order.removeAll(second);
        }
    }
}

QJsonObject mergeTimeline(Context& ctx, const QString& key, const QJsonObject& base,
    const QJsonObject& mine, const QJsonObject& theirs)
{
    const QString name = mine.value(QLatin1String("name")).toString();
    const Parts b = split(base);
    const Parts m = split(mine);
    const Parts t = split(theirs);
    const QString prefix = key + QLatin1Char(':');

    QJsonObject out = mergeThing(ctx, QStringLiteral("timeline:") + key, name, b.head, m.head,
        t.head)
                          .value_or(m.head);

    Keyed tracks = keyed(mergeList(
                             ctx, QStringLiteral("track:") + prefix,
                             [&name](const QJsonObject& o) {
                                 return tr("%1, track %2").arg(
                                     name, o.value(QLatin1String("name")).toString());
                             },
                             b.tracks, m.tracks, t.tracks),
        "id");

    Keyed clips;
    for (const QString& id : keyOrder(b.clips, m.clips, t.clips)) {
        const auto bc = find(b.clips, id);
        const auto mc = find(m.clips, id);
        const auto tc = find(t.clips, id);
        const QJsonObject sample = mc ? *mc : tc ? *tc : *bc;
        if (const auto merged = mergeThing(ctx, QStringLiteral("clip:") + prefix + id,
                clipName(name, sample), bc, mc, tc, kTiming))
            clips.add(id, *merged);
    }

    // A clip on a track that one side removed: the track comes back, or the clip goes.
    const QStringList clipIds = clips.order;
    for (const QString& id : clipIds) {
        const QString track = clips.map[id].value(QLatin1String("@track")).toVariant().toString();
        if (tracks.has(track))
            continue;
        const bool mineHas = m.tracks.has(track);
        const bool theirsHas = t.tracks.has(track);
        const QJsonObject kept = mineHas ? m.tracks.map[track] : t.tracks.map.value(track);
        const bool theirsWins = ctx.takeTheirs(QStringLiteral("trackremoved:") + prefix + track,
            tr("%1, track %2").arg(name, kept.value(QLatin1String("name")).toString()),
            mineHas ? tr("changed") : tr("removed"), theirsHas ? tr("changed") : tr("removed"));
        if ((theirsWins ? theirsHas : mineHas) && !kept.isEmpty()) {
            tracks.add(track, kept);
        } else {
            clips.map.remove(id);
            clips.order.removeAll(id);
        }
    }

    resolveOverlaps(ctx, key, name, clips, m, t);

    for (const QString& list : kTrackLists) {
        QJsonArray array;
        for (const QString& id : std::as_const(tracks.order)) {
            QJsonObject track = tracks.map[id];
            if (track.value(QLatin1String("@list")).toString() != list)
                continue;
            QList<QJsonObject> inside;
            for (const QString& c : std::as_const(clips.order))
                if (clips.map[c].value(QLatin1String("@track")).toVariant().toString() == id)
                    inside << clips.map[c];
            std::stable_sort(inside.begin(), inside.end(),
                [](const QJsonObject& x, const QJsonObject& y) { return startOf(x) < startOf(y); });
            QJsonArray items;
            for (QJsonObject clip : std::as_const(inside)) {
                clip.remove(QLatin1String("@track"));
                items.append(clip);
            }
            track.remove(QLatin1String("@list"));
            track.insert(QLatin1String("clips"), items);
            array.append(track);
        }
        if (!array.isEmpty() || mine.contains(list))
            out.insert(list, array);
    }

    QJsonArray markers = mergeList(
        ctx, QStringLiteral("marker:") + prefix,
        [&name](const QJsonObject& o) {
            return tr("%1, marker at frame %2")
                .arg(name)
                .arg(o.value(QLatin1String("frame")).toInteger());
        },
        b.markers, m.markers, t.markers);
    QList<QJsonValue> sorted(markers.begin(), markers.end());
    std::sort(sorted.begin(), sorted.end(), [](const QJsonValue& x, const QJsonValue& y) {
        return x.toObject().value(QLatin1String("frame")).toInteger()
            < y.toObject().value(QLatin1String("frame")).toInteger();
    });
    markers = {};
    for (const QJsonValue& v : std::as_const(sorted))
        markers.append(v);
    out.insert(QLatin1String("markers"), markers);
    out.insert(QLatin1String("nextId"),
        std::max(mine.value(QLatin1String("nextId")).toInteger(),
            theirs.value(QLatin1String("nextId")).toInteger()));
    return out;
}

/// The media pool of @p doc with one item per timeline and nothing derived from the timeline in
/// it: a timeline item's "info" (length, size) follows the edit and is worked out again on load,
/// so it must never count as a change.
void settlePool(QJsonObject& doc)
{
    QJsonObject pool = doc.value(QLatin1String("mediaPool")).toObject();
    QJsonArray items;
    QSet<quint64> seen;
    for (const QJsonValue& v : pool.value(QLatin1String("items")).toArray()) {
        QJsonObject item = v.toObject();
        if (const quint64 uid = asId(item.value(QLatin1String("timelineUid")))) {
            if (seen.contains(uid))
                continue;
            seen << uid;
            item.remove(QLatin1String("info"));
        }
        items.append(item);
    }
    pool.insert(QLatin1String("items"), items);
    doc.insert(QLatin1String("mediaPool"), pool);
}

// ---- Ids both sides gave to different things ------------------------------------------------

/// Both sides count from where base stopped: a new clip, track, link group of theirs that has the
/// number of a different new one of mine gets a fresh number.
QJsonObject renumber(const QJsonObject& base, const QJsonObject& mine, QJsonObject theirs)
{
    const Parts b = split(base);
    const Parts m = split(mine);
    const Parts t = split(theirs);
    auto groups = [](const Parts& p) {
        QSet<quint64> set;
        for (const QJsonObject& c : p.clips.map)
            if (const quint64 g = asId(c.value(QLatin1String("linkGroup"))))
                set << g;
        return set;
    };
    QSet<quint64> used;
    for (const Parts* p : {&b, &m}) {
        for (const QString& id : p->tracks.order)
            used << id.toULongLong();
        for (const QString& id : p->clips.order)
            used << id.toULongLong();
        used += groups(*p);
    }
    quint64 next = std::max(asId(mine.value(QLatin1String("nextId"))),
        asId(theirs.value(QLatin1String("nextId"))));
    QHash<quint64, quint64> map;
    for (const QString& id : t.tracks.order)
        if (!b.tracks.has(id) && used.contains(id.toULongLong())
            && find(m.tracks, id) != find(t.tracks, id))
            map.insert(id.toULongLong(), next++);
    QSet<quint64> sharedGroups; // groups of clips both sides have unchanged: the same group
    for (const QString& id : t.clips.order) {
        const quint64 number = id.toULongLong();
        if (b.clips.has(id))
            continue;
        const QJsonObject& clip = t.clips.map[id];
        if (m.clips.has(id) && m.clips.map[id] == clip && !map.contains(asId(clip.value(
                QLatin1String("@track"))))) {
            sharedGroups << asId(clip.value(QLatin1String("linkGroup")));
            continue;
        }
        if (used.contains(number))
            map.insert(number, next++);
    }
    const QSet<quint64> baseGroups = groups(b);
    for (const quint64 g : groups(t))
        if (!baseGroups.contains(g) && !sharedGroups.contains(g) && used.contains(g)
            && !map.contains(g))
            map.insert(g, next++);
    if (map.isEmpty())
        return theirs;
    auto fresh = [&map](const QJsonValue& v) {
        const quint64 old = asId(v);
        return QJsonValue(qint64(map.value(old, old)));
    };
    for (const QString& list : kTrackLists) {
        if (!theirs.contains(list))
            continue;
        QJsonArray tracks = theirs.value(list).toArray();
        for (qsizetype i = 0; i < tracks.size(); ++i) {
            QJsonObject track = tracks.at(i).toObject();
            track.insert(QLatin1String("id"), fresh(track.value(QLatin1String("id"))));
            QJsonArray clips = track.value(QLatin1String("clips")).toArray();
            for (qsizetype j = 0; j < clips.size(); ++j) {
                QJsonObject clip = clips.at(j).toObject();
                clip.insert(QLatin1String("id"), fresh(clip.value(QLatin1String("id"))));
                if (clip.contains(QLatin1String("linkGroup")))
                    clip.insert(QLatin1String("linkGroup"),
                        fresh(clip.value(QLatin1String("linkGroup"))));
                clips.replace(j, clip);
            }
            track.insert(QLatin1String("clips"), clips);
            tracks.replace(i, track);
        }
        theirs.insert(list, tracks);
    }
    theirs.insert(QLatin1String("nextId"), qint64(next));
    return theirs;
}

/// @p value with every "uid" / "nestedUid" / "timelineUid" in @p map replaced.
QJsonValue withUids(const QJsonValue& value, const QHash<quint64, quint64>& map)
{
    if (value.isArray()) {
        QJsonArray out;
        for (const QJsonValue& v : value.toArray())
            out.append(withUids(v, map));
        return out;
    }
    if (!value.isObject())
        return value;
    QJsonObject out = value.toObject();
    for (auto it = out.begin(); it != out.end(); ++it) {
        const QString key = it.key();
        if (key == QLatin1String("uid") || key == QLatin1String("nestedUid")
            || key == QLatin1String("timelineUid")) {
            const quint64 old = asId(it.value());
            if (map.contains(old))
                it.value() = qint64(map.value(old));
        } else if (it.value().isArray() || it.value().isObject()) {
            it.value() = withUids(it.value(), map);
        }
    }
    return out;
}

void strings(const QJsonValue& value, QSet<QString>& out, QSet<quint64>& nested)
{
    if (value.isString()) {
        out << value.toString();
    } else if (value.isArray()) {
        for (const QJsonValue& v : value.toArray())
            strings(v, out, nested);
    } else if (value.isObject()) {
        const QJsonObject o = value.toObject();
        if (const quint64 uid = asId(o.value(QLatin1String("nestedUid"))))
            nested << uid;
        for (const QJsonValue& v : o)
            strings(v, out, nested);
    }
}

} // namespace

QByteArray readDocument(const QString& file, const QString& as, QString* error)
{
    if (pack::isContainerFile(file)) {
        if (error)
            *error = tr("A single-file project cannot be merged; unpack it first.");
        return {};
    }
    Project project;
    if (!project.load(file, error))
        return {};
    return project.documentJson(as);
}

Result merge(const QByteArray& base, const QByteArray& mine, const QByteArray& theirs,
    const Choices& choices)
{
    Result result;
    QJsonObject b = QJsonDocument::fromJson(base).object();
    QJsonObject m = QJsonDocument::fromJson(mine).object();
    QJsonObject t = QJsonDocument::fromJson(theirs).object();
    for (const QJsonObject* doc : {&b, &m, &t}) {
        if (!doc->value(QLatin1String("timelines")).isArray()) {
            result.error = tr("One of the files is not a Kinoklip project.");
            return result;
        }
    }
    for (QJsonObject* doc : {&b, &m, &t})
        settlePool(*doc);
    Context ctx {choices, result};

    // New timelines of both sides with the same number.
    Keyed bt = keyed(b.value(QLatin1String("timelines")).toArray(), "uid");
    Keyed mt = keyed(m.value(QLatin1String("timelines")).toArray(), "uid");
    Keyed tt = keyed(t.value(QLatin1String("timelines")).toArray(), "uid");
    quint64 top = 0;
    for (const Keyed* k : {&bt, &mt, &tt})
        for (const QString& uid : k->order)
            top = std::max(top, uid.toULongLong());
    QHash<quint64, quint64> uids;
    for (const QString& uid : std::as_const(tt.order)) {
        if (!bt.has(uid) && mt.has(uid)
            && mt.map[uid].value(QLatin1String("name")) != tt.map[uid].value(QLatin1String("name")))
            uids.insert(uid.toULongLong(), ++top);
    }
    if (!uids.isEmpty()) {
        t = withUids(t, uids).toObject();
        tt = keyed(t.value(QLatin1String("timelines")).toArray(), "uid");
    }

    Keyed merged;
    for (const QString& uid : keyOrder(bt, mt, tt)) {
        const auto bl = find(bt, uid);
        const auto ml = find(mt, uid);
        auto tl = find(tt, uid);
        if (bl && ml && tl)
            tl = renumber(*bl, *ml, *tl);
        const QString name = (ml ? *ml : tl ? *tl : *bl).value(QLatin1String("name")).toString();
        if (bl && ml && tl && *ml != *tl && *ml != *bl && *tl != *bl) {
            merged.add(uid, mergeTimeline(ctx, uid, *bl, *ml, *tl));
        } else if (const auto whole = mergeThing(
                       ctx, QStringLiteral("timeline:") + uid, name, bl, ml, tl)) {
            merged.add(uid, *whole);
        }
    }

    // The media pool.
    const QJsonObject bp = b.value(QLatin1String("mediaPool")).toObject();
    const QJsonObject mp = m.value(QLatin1String("mediaPool")).toObject();
    const QJsonObject tp = t.value(QLatin1String("mediaPool")).toObject();
    auto poolList = [&](const char* list, const char* prefix, const QString& label) {
        return keyed(mergeList(
                         ctx, QLatin1String(prefix),
                         [&label](const QJsonObject& o) {
                             return label.arg(o.value(QLatin1String("name")).toString());
                         },
                         keyed(bp.value(QLatin1String(list)).toArray(), "id"),
                         keyed(mp.value(QLatin1String(list)).toArray(), "id"),
                         keyed(tp.value(QLatin1String(list)).toArray(), "id")),
            "id");
    };
    Keyed bins = poolList("bins", "bin:", tr("Bin \"%1\""));
    Keyed items = poolList("items", "media:", tr("Media \"%1\""));
    const Keyed smart = poolList("smartBins", "smartbin:", tr("Smart bin \"%1\""));

    // What the merged timelines use must still be there, whichever side removed it.
    auto fromAny = [](const char* list, const QString& id, const QJsonObject& a,
                       const QJsonObject& c, const QJsonObject& d) -> std::optional<QJsonObject> {
        for (const QJsonObject* pool : {&a, &c, &d}) {
            const Keyed k = keyed(pool->value(QLatin1String(list)).toArray(), "id");
            if (k.has(id))
                return k.map.value(id);
        }
        return std::nullopt;
    };
    for (bool again = true; again;) {
        again = false;
        QSet<QString> named;
        QSet<quint64> nested;
        for (const QJsonObject& timeline : std::as_const(merged.map))
            strings(timeline, named, nested);
        for (const quint64 uid : std::as_const(nested)) {
            const QString key = QString::number(uid);
            const Keyed* source = mt.has(key) ? &mt : tt.has(key) ? &tt : &bt;
            if (!merged.has(key) && source->has(key)) {
                merged.add(key, source->map.value(key));
                again = true;
            }
        }
        for (const QString& id : std::as_const(named)) {
            if (items.has(id))
                continue;
            if (const auto item = fromAny("items", id, mp, tp, bp)) {
                items.add(id, *item);
                again = true;
            }
        }
    }
    // Items of timelines: none for a timeline that is gone.
    const QStringList itemIds = items.order;
    for (const QString& id : itemIds) {
        const quint64 uid = asId(items.map[id].value(QLatin1String("timelineUid")));
        if (uid && !merged.has(QString::number(uid))) {
            items.map.remove(id);
            items.order.removeAll(id);
        }
    }
    // Every bin that is named exists.
    for (bool again = true; again;) {
        again = false;
        QStringList wanted;
        for (const QJsonObject& item : std::as_const(items.map))
            wanted << item.value(QLatin1String("binId")).toString();
        for (const QJsonObject& bin : std::as_const(bins.map))
            wanted << bin.value(QLatin1String("parentId")).toString();
        for (const QString& id : std::as_const(wanted)) {
            if (id.isEmpty() || bins.has(id))
                continue;
            if (const auto bin = fromAny("bins", id, mp, tp, bp)) {
                bins.add(id, *bin);
                again = true;
            }
        }
    }

    auto array = [](const Keyed& k) {
        QJsonArray out;
        for (const QString& key : k.order)
            out.append(k.map.value(key));
        return out;
    };
    QJsonObject root = m;
    QJsonObject pool = mp;
    pool.insert(QLatin1String("bins"), array(bins));
    pool.insert(QLatin1String("items"), array(items));
    if (!smart.order.isEmpty())
        pool.insert(QLatin1String("smartBins"), array(smart));
    else
        pool.remove(QLatin1String("smartBins"));
    root.insert(QLatin1String("mediaPool"), pool);
    root.insert(QLatin1String("timelines"), array(merged));
    // The newest format of the three: theirs may use something mine did not yet.
    root.insert(QLatin1String("formatVersion"),
        std::max(m.value(QLatin1String("formatVersion")).toInteger(),
            t.value(QLatin1String("formatVersion")).toInteger()));
    if (!merged.has(QString::number(m.value(QLatin1String("activeTimeline")).toInteger()))
        && !merged.order.isEmpty())
        root.insert(QLatin1String("activeTimeline"), merged.order.first().toLongLong());
    result.document = QJsonDocument(root).toJson(QJsonDocument::Indented);
    result.ok = true;
    return result;
}

} // namespace kk::merge
