// SPDX-License-Identifier: GPL-3.0-or-later
// Project, part 2: the timelines of a project (active timeline, tabs, view state), their media
// pool items, nesting and compound clips.
//
// Storage: m_slots lists every timeline in creation order. The active timeline's data lives
// in m_timeline (slot.data == nullptr); every other slot holds an immutable shared copy. A
// change to an inactive timeline replaces its pointer, so undo snapshots (TimelineSet) share
// unchanged timelines and compare them by pointer.
#include "core/Multicam.h"
#include "core/CompoundOps.h"
#include "core/EditOps.h"
#include "core/Logging.h"
#include "core/Project.h"

#include <QHash>
#include <QSet>

#include <algorithm>

namespace kk {

namespace {

/// (uid, name) of every timeline: a change means timelinesChanged().
QVector<QPair<quint64, QString>> signature(const Project::TimelineSet& set)
{
    QVector<QPair<quint64, QString>> result;
    result.reserve(qsizetype(set.size()));
    for (const auto& t : set)
        result.append({t->uid, t->name});
    return result;
}

MediaItemKind itemKindOf(const TimelineData& data)
{
    return data.multicam ? MediaItemKind::MulticamClip
        : data.fusion    ? MediaItemKind::FusionClip
        : data.compound  ? MediaItemKind::CompoundClip
                         : MediaItemKind::Timeline;
}

} // namespace

// ---- Lookup ----

Project::TimelineSlot* Project::slot(quint64 uid)
{
    for (TimelineSlot& s : m_slots) {
        if (s.uid == uid)
            return &s;
    }
    return nullptr;
}

const Project::TimelineSlot* Project::slot(quint64 uid) const
{
    for (const TimelineSlot& s : m_slots) {
        if (s.uid == uid)
            return &s;
    }
    return nullptr;
}

const TimelineData* Project::lookup(quint64 uid) const
{
    if (uid == m_activeUid)
        return &m_timeline->data();
    const TimelineSlot* s = slot(uid);
    return s ? s->data.get() : nullptr;
}

QVector<quint64> Project::timelineUids() const
{
    QVector<quint64> result;
    result.reserve(qsizetype(m_slots.size()));
    for (const TimelineSlot& s : m_slots)
        result.append(s.uid);
    return result;
}

bool Project::hasTimeline(quint64 uid) const
{
    return slot(uid) != nullptr;
}

std::shared_ptr<const TimelineData> Project::timelineData(quint64 uid) const
{
    if (uid == m_activeUid)
        return m_timeline->plainSnapshot();
    const TimelineSlot* s = slot(uid);
    return s ? s->data : nullptr;
}

QString Project::timelineItemId(quint64 uid) const
{
    for (const MediaItem& item : m_mediaPool->items()) {
        if (item.isTimeline() && item.timelineUid == uid)
            return item.id;
    }
    return {};
}

Project::TimelineSet Project::currentSet() const
{
    TimelineSet set;
    set.reserve(m_slots.size());
    for (const TimelineSlot& s : m_slots)
        set.push_back(timelineData(s.uid));
    return set;
}

void Project::replaceTimeline(quint64 uid, std::shared_ptr<const TimelineData> data)
{
    if (uid == m_activeUid) {
        // Inside an edit: endEdit() notifies (no signal per replaced timeline).
        m_timeline->mutableData() = *data;
        return;
    }
    if (TimelineSlot* s = slot(uid))
        s->data = std::move(data);
}

compound::TimelineLookup Project::timelineLookup() const
{
    return [this](quint64 uid) { return lookup(uid); };
}

NestedTimelines Project::nestedTimelinesFor(const TimelineData& data) const
{
    // Render snapshots carry every timeline their Nested clips reach. The inactive ones are
    // shared pointers already, so building the map costs one hash insert per timeline. The
    // walk starts at @p data itself (not its uid): the source viewer's private timelines
    // (uid 0) reach project timelines too.
    NestedTimelines nested;
    const compound::TimelineLookup lk = timelineLookup();
    QVector<quint64> reach;
    QSet<quint64> seen {data.uid};
    for (const quint64 child : compound::directReferences(data)) {
        if (seen.contains(child))
            continue;
        seen.insert(child);
        reach.append(child);
        for (const quint64 deeper : compound::reachableTimelines(child, lk)) {
            if (!seen.contains(deeper)) {
                seen.insert(deeper);
                reach.append(deeper);
            }
        }
    }
    if (reach.isEmpty())
        return nested;
    auto map = std::make_shared<NestedTimelineMap>();
    for (const quint64 uid : std::as_const(reach)) {
        if (uid == data.uid && uid != 0)
            continue; // cannot happen without a cycle; never render the root inside itself
        auto d = timelineData(uid);
        if (!d)
            continue;
        if (d->multicam) {
            // One entry per angle (multicamViewKey()); cached until the timeline changes.
            AngleViews& cache = m_angleViews[uid];
            if (cache.source != d) {
                cache.source = d;
                cache.views.clear();
                for (int a = 0; a < multicam::angleCount(*d); ++a)
                    cache.views.append(
                        std::make_shared<const TimelineData>(multicam::angleView(*d, a)));
            }
            for (qsizetype a = 0; a < cache.views.size(); ++a)
                map->insert(multicamViewKey(uid, int(a)), cache.views[a]);
        }
        map->insert(uid, std::move(d));
    }
    nested.map = std::move(map);
    return nested;
}

void Project::installResolver()
{
    m_timeline->setNestedResolver(
        [this](const TimelineData& data) { return nestedTimelinesFor(data); });
}

std::shared_ptr<const TimelineData> Project::renderSnapshot(quint64 uid) const
{
    if (uid > kTimelineUidMask) {
        // An angle view key (multicamViewKey()): that angle of the multicam timeline alone.
        const auto base = timelineData(uid & kTimelineUidMask);
        if (!base)
            return nullptr;
        auto view = std::make_shared<TimelineData>(multicam::angleView(*base, int(uid >> 40) - 1));
        view->nested = nestedTimelinesFor(*view);
        return view;
    }
    if (uid == m_activeUid)
        return m_timeline->snapshot();
    const auto plain = timelineData(uid);
    if (!plain)
        return nullptr;
    NestedTimelines nested = nestedTimelinesFor(*plain);
    if (!nested.map)
        return plain;
    auto copy = std::make_shared<TimelineData>(*plain);
    copy->nested = std::move(nested);
    return copy;
}

// ---- Derived data ----

void Project::syncDerived()
{
    // 0. Callers may assign a whole TimelineData to mutableData(): the uid stays the slot's.
    if (m_timeline->data().uid != m_activeUid)
        m_timeline->mutableData().uid = m_activeUid;
    const compound::TimelineLookup lk = [this](quint64 uid) { return lookup(uid); };
    // 1. Nested clips know the length of what they show (trim limits, like media).
    for (TimelineSlot& s : m_slots) {
        if (!compound::nestedSourcesOutdated(*lookup(s.uid), lk))
            continue;
        if (s.uid == m_activeUid) {
            compound::syncNestedSources(m_timeline->mutableData(), lk);
        } else {
            auto copy = std::make_shared<TimelineData>(*s.data);
            compound::syncNestedSources(*copy, lk);
            s.data = std::move(copy);
        }
    }
    // 1b. Media clips mirror the Clip Attributes of their media pool item (render snapshots
    //     carry them; the item is the single source of truth). One hash lookup per media
    //     clip; a timeline is only copied when one of its clips is out of date.
    QHash<QString, ClipAttributes> attributesOf;
    QMap<QString, QString> spaces;
    for (const MediaItem& item : m_mediaPool->items()) {
        if (m_format.colorManagement.managed && !item.attributes.inputColorSpace.isEmpty())
            spaces.insert(item.id, item.attributes.inputColorSpace);
        if (!item.attributes.isDefault())
            attributesOf.insert(item.id, item.attributes);
    }
    const auto effectiveAttributes = [&](const ClipData& c) {
        const ClipAttributes item = attributesOf.value(c.mediaId);
        return c.audioMapping ? withAudioMapping(item, *c.audioMapping) : item;
    };
    const auto attributesOutdated = [&](const TimelineData& t) {
        for (const auto* tracks : {&t.videoTracks, &t.audioTracks}) {
            for (const TrackData& track : *tracks) {
                for (const ClipData& c : track.clips) {
                    if (c.kind == ClipKind::Media
                        && !(c.attributes == effectiveAttributes(c)))
                        return true;
                }
            }
        }
        return t.mediaColorSpaces != spaces;
    };
    const auto syncAttributes = [&](TimelineData& t) {
        t.mediaColorSpaces = spaces;
        for (auto* tracks : {&t.videoTracks, &t.audioTracks}) {
            for (TrackData& track : *tracks) {
                for (ClipData& c : track.clips) {
                    if (c.kind == ClipKind::Media)
                        c.attributes = effectiveAttributes(c);
                }
            }
        }
    };
    for (TimelineSlot& s : m_slots) {
        if (!attributesOutdated(*lookup(s.uid)))
            continue;
        if (s.uid == m_activeUid) {
            syncAttributes(m_timeline->mutableData());
        } else {
            auto copy = std::make_shared<TimelineData>(*s.data);
            syncAttributes(*copy);
            s.data = std::move(copy);
        }
    }
    // 1c. Every timeline holds the same clip groups (core/GradeGroups.h), so a new timeline or
    //     a pasted clip finds its group; a clip of a group that no longer exists is in none.
    QVector<GradeGroup> groups;
    for (const TimelineSlot& s : m_slots) {
        for (const GradeGroup& g : lookup(s.uid)->gradeGroups) {
            if (std::none_of(groups.cbegin(), groups.cend(),
                    [&](const GradeGroup& have) { return have.id == g.id; }))
                groups.append(g);
        }
    }
    const auto known = [&](quint64 id) {
        return id == 0 || std::any_of(groups.cbegin(), groups.cend(), [&](const GradeGroup& g) {
            return g.id == id;
        });
    };
    const auto groupsOutdated = [&](const TimelineData& t) {
        if (t.gradeGroups.size() != groups.size())
            return true;
        for (const TrackData& track : t.videoTracks) {
            for (const ClipData& c : track.clips) {
                if (!known(c.group))
                    return true;
            }
        }
        return false;
    };
    const auto syncGroups = [&](TimelineData& t) {
        t.gradeGroups = groups;
        for (TrackData& track : t.videoTracks) {
            for (ClipData& c : track.clips) {
                if (!known(c.group))
                    c.group = 0;
            }
        }
    };
    for (TimelineSlot& s : m_slots) {
        if (!groupsOutdated(*lookup(s.uid)))
            continue;
        if (s.uid == m_activeUid) {
            syncGroups(m_timeline->mutableData());
        } else {
            auto copy = std::make_shared<TimelineData>(*s.data);
            syncGroups(*copy);
            s.data = std::move(copy);
        }
    }
    // 1d. Every timeline holds the same data burn-in (a new one takes it over), and clips
    //     know their source timecode while it is shown.
    BurnInSettings burnIn;
    bool wantsSourceTimecode = false;
    for (const TimelineSlot& s : m_slots) {
        const TimelineData& t = *lookup(s.uid);
        if (burnIn == BurnInSettings {})
            burnIn = t.burnIn;
        wantsSourceTimecode = wantsSourceTimecode || t.burnIn.field(BurnInItem::SourceTimecode).on;
        for (const TrackData& track : t.videoTracks) {
            for (const ClipData& c : track.clips) {
                wantsSourceTimecode = wantsSourceTimecode
                    || (c.burnIn && c.burnIn->field(BurnInItem::SourceTimecode).on);
            }
        }
    }
    const auto timecodeOf = [&](const ClipData& c) -> int64_t {
        if (!wantsSourceTimecode || c.kind != ClipKind::Media)
            return 0;
        const MediaItem* item = m_mediaPool->item(c.mediaId);
        if (!item || !item->info.frameRate.isValid())
            return 0;
        const Rational fps = item->info.frameRate;
        if (item->attributes.overrideTimecode)
            return framesToUs(item->attributes.startTimecodeFrames, fps);
        return multicam::timecodeToUs(item->info.startTimecode, fps).value_or(0);
    };
    const auto burnInOutdated = [&](const TimelineData& t) {
        if (t.burnIn != burnIn)
            return true;
        for (const TrackData& track : t.videoTracks) {
            for (const ClipData& c : track.clips) {
                if (c.sourceTimecodeUs != timecodeOf(c))
                    return true;
            }
        }
        return false;
    };
    const auto syncBurnIn = [&](TimelineData& t) {
        t.burnIn = burnIn;
        for (TrackData& track : t.videoTracks) {
            for (ClipData& c : track.clips)
                c.sourceTimecodeUs = timecodeOf(c);
        }
    };
    for (TimelineSlot& s : m_slots) {
        if (!burnInOutdated(*lookup(s.uid)))
            continue;
        if (s.uid == m_activeUid) {
            syncBurnIn(m_timeline->mutableData());
        } else {
            auto copy = std::make_shared<TimelineData>(*s.data);
            syncBurnIn(*copy);
            s.data = std::move(copy);
        }
    }
    // 2. One media pool item per timeline. The item's name is authoritative (renaming in the
    //    media pool renames the timeline), the info is derived from the timeline.
    QHash<quint64, QString> itemOf;
    QStringList orphans;
    for (const MediaItem& item : m_mediaPool->items()) {
        if (!item.isTimeline())
            continue;
        if (!slot(item.timelineUid) || itemOf.contains(item.timelineUid))
            orphans.append(item.id);
        else
            itemOf.insert(item.timelineUid, item.id);
    }
    for (const QString& id : std::as_const(orphans))
        m_mediaPool->removeItem(id);
    for (const TimelineSlot& s : m_slots) {
        const TimelineData* data = lookup(s.uid);
        const auto it = itemOf.constFind(s.uid);
        if (it == itemOf.constEnd()) {
            MediaItem item;
            item.kind = itemKindOf(*data);
            item.timelineUid = s.uid;
            item.name = data->name;
            item.info = compound::timelineInfo(*data);
            m_mediaPool->addItem(std::move(item));
            continue;
        }
        const MediaItem* item = m_mediaPool->item(*it);
        if (!item->name.isEmpty() && item->name != data->name) {
            auto copy = std::make_shared<TimelineData>(*data);
            copy->name = item->name;
            replaceTimeline(s.uid, std::move(copy));
            data = lookup(s.uid);
        }
        m_mediaPool->updateItem(*it, data->name, compound::timelineInfo(*data));
    }
}

void Project::notifyNestedChanges(const TimelineSet& before)
{
    // Inactive timelines that changed and are shown inside the active one: its render
    // snapshot must be rebuilt.
    QSet<quint64> changed;
    for (const auto& t : before) {
        if (t->uid != m_activeUid && timelineData(t->uid) != t)
            changed.insert(t->uid);
    }
    if (!changed.isEmpty()) {
        const QVector<quint64> reach = compound::reachableTimelines(
            m_activeUid, [this](quint64 uid) { return lookup(uid); });
        if (std::any_of(reach.begin(), reach.end(),
                [&changed](quint64 uid) { return changed.contains(uid); }))
            m_timeline->nestedContentChanged();
    }
    if (signature(before) != signature(currentSet()))
        emit timelinesChanged();
}

void Project::activateSlot(quint64 uid, bool storeCurrent)
{
    if (storeCurrent) {
        if (TimelineSlot* current = slot(m_activeUid)) {
            current->data = m_timeline->plainSnapshot();
            current->playhead = m_timeline->playhead();
        }
    }
    TimelineSlot* next = slot(uid);
    m_activeUid = uid;
    std::shared_ptr<const TimelineData> data = std::move(next->data);
    next->data = nullptr;
    m_timeline->setSharedData(std::move(data));
    m_timeline->setPlayhead(next->playhead);
}

void Project::applySet(const TimelineSet& set)
{
    if (set.empty())
        return;
    const TimelineSet before = currentSet();
    QSet<quint64> keep;
    for (const auto& t : set)
        keep.insert(t->uid);
    const bool activeKept = keep.contains(m_activeUid);
    const quint64 oldActive = m_activeUid;

    std::vector<TimelineSlot> timelineSlots;
    timelineSlots.reserve(set.size());
    for (const auto& t : set) {
        const TimelineSlot* existing = slot(t->uid);
        TimelineSlot s = existing ? *existing : TimelineSlot {t->uid, nullptr, 0, {}};
        if (activeKept && t->uid == m_activeUid) {
            s.data = nullptr;
            if (m_timeline->plainSnapshot() != t && !(m_timeline->data() == *t))
                m_timeline->setSharedData(t);
        } else {
            s.data = t;
        }
        timelineSlots.push_back(std::move(s));
    }
    m_slots = std::move(timelineSlots);
    m_nextTimelineUid = std::max(m_nextTimelineUid,
        (*std::max_element(set.begin(), set.end(),
             [](const auto& a, const auto& b) {
                 return a->uid < b->uid;
             }))->uid
            + 1);

    bool tabs = false;
    if (!activeKept) {
        // The active timeline no longer exists (undo of its creation): show an open tab, else
        // the first timeline.
        quint64 next = 0;
        for (const quint64 uid : std::as_const(m_tabs)) {
            if (keep.contains(uid)) {
                next = uid;
                break;
            }
        }
        if (next == 0)
            next = set.front()->uid;
        emit activeTimelineAboutToChange(oldActive);
        activateSlot(next, false);
    }
    const qsizetype tabCount = m_tabs.size();
    m_tabs.erase(std::remove_if(m_tabs.begin(), m_tabs.end(),
                     [&keep](quint64 uid) { return !keep.contains(uid); }),
        m_tabs.end());
    if (!m_tabs.contains(m_activeUid))
        m_tabs.append(m_activeUid);
    tabs = tabCount != m_tabs.size() || !activeKept;
    m_timeline->notifyChanged();
    notifyNestedChanges(before);
    if (tabs)
        emit tabsChanged();
    if (!activeKept)
        emit activeTimelineChanged(m_activeUid);
}

void Project::resetTimelines(
    std::vector<TimelineSlot> timelineSlots, quint64 active, QVector<quint64> tabs)
{
    // Before anything is replaced: views store their state into the old timeline's slot.
    emit activeTimelineAboutToChange(m_activeUid);
    m_angleViews.clear();
    m_slots = std::move(timelineSlots);
    m_nextTimelineUid = 1;
    for (const TimelineSlot& s : m_slots)
        m_nextTimelineUid = std::max(m_nextTimelineUid, s.uid + 1);
    m_activeUid = 0;
    activateSlot(active, false);
    m_tabs = std::move(tabs);
    if (!m_tabs.contains(active))
        m_tabs.append(active);
    syncDerived();
    m_timeline->notifyChanged();
    emit timelinesChanged();
    emit tabsChanged();
    emit activeTimelineChanged(m_activeUid);
}

void Project::addTimeline(TimelineData data, const QString& binId)
{
    const quint64 uid = data.uid;
    MediaItem item;
    item.kind = itemKindOf(data);
    item.timelineUid = uid;
    item.name = data.name;
    item.binId = binId;
    item.info = compound::timelineInfo(data);
    m_slots.push_back({uid, std::make_shared<const TimelineData>(std::move(data)), 0, {}});
    m_mediaPool->addItem(std::move(item));
}

// ---- Active timeline and tabs ----

bool Project::setActiveTimeline(quint64 uid)
{
    if (isEditing() || !slot(uid))
        return false;
    if (uid != m_activeUid) {
        const quint64 old = m_activeUid;
        emit activeTimelineAboutToChange(old);
        activateSlot(uid, true);
        if (!m_tabs.contains(uid)) {
            const qsizetype at = m_tabs.indexOf(old);
            m_tabs.insert(at < 0 ? m_tabs.size() : at + 1, uid);
        }
        emit tabsChanged();
        emit activeTimelineChanged(uid);
    } else if (!m_tabs.contains(uid)) {
        m_tabs.append(uid);
        emit tabsChanged();
    }
    return true;
}

bool Project::openTab(quint64 uid)
{
    return setActiveTimeline(uid);
}

bool Project::closeTab(quint64 uid)
{
    const qsizetype index = m_tabs.indexOf(uid);
    if (index < 0 || m_tabs.size() <= 1 || isEditing())
        return false;
    if (uid == m_activeUid) {
        const quint64 next = index + 1 < m_tabs.size() ? m_tabs[index + 1] : m_tabs[index - 1];
        if (!setActiveTimeline(next))
            return false;
    }
    m_tabs.removeAll(uid);
    emit tabsChanged();
    return true;
}

void Project::moveTab(int from, int to)
{
    if (from < 0 || to < 0 || from >= m_tabs.size() || to >= m_tabs.size() || from == to)
        return;
    m_tabs.move(from, to);
    emit tabsChanged();
}

void Project::setTabs(const QVector<quint64>& tabs)
{
    QVector<quint64> clean;
    for (const quint64 uid : tabs) {
        if (slot(uid) && !clean.contains(uid))
            clean.append(uid);
    }
    if (!clean.contains(m_activeUid))
        clean.append(m_activeUid);
    if (clean == m_tabs)
        return;
    m_tabs = std::move(clean);
    emit tabsChanged();
}

int64_t Project::timelinePlayhead(quint64 uid) const
{
    if (uid == m_activeUid)
        return m_timeline->playhead();
    const TimelineSlot* s = slot(uid);
    return s ? s->playhead : 0;
}

void Project::setTimelinePlayhead(quint64 uid, int64_t frame)
{
    if (uid == m_activeUid) {
        m_timeline->setPlayhead(frame);
        return;
    }
    TimelineSlot* s = slot(uid);
    if (!s || s->playhead == frame)
        return;
    s->playhead = std::max<int64_t>(0, frame);
    emit inactivePlayheadChanged(uid, s->playhead);
}

TimelineViewState Project::viewState(quint64 uid) const
{
    const TimelineSlot* s = slot(uid);
    return s ? s->view : TimelineViewState {};
}

void Project::setViewState(quint64 uid, const TimelineViewState& state)
{
    if (TimelineSlot* s = slot(uid))
        s->view = state;
}

// ---- Timeline management ----

QString Project::uniqueTimelineName(const QString& base) const
{
    QSet<QString> names;
    for (const TimelineSlot& s : m_slots)
        names.insert(lookup(s.uid)->name);
    for (int n = 1;; ++n) {
        const QString candidate = QStringLiteral("%1 %2").arg(base).arg(n);
        if (!names.contains(candidate))
            return candidate;
    }
}

quint64 Project::createTimeline(const QString& name, const QString& binId, int videoTracks,
    int audioTracks, std::optional<int64_t> startTimecode, bool monoAudio)
{
    TimelineData t = makeDefaultTimeline(name.isEmpty() ? uniqueTimelineName(tr("Timeline")) : name,
        m_format.fps, m_format.width, m_format.height, std::max(1, videoTracks),
        std::max(1, audioTracks));
    t.uid = m_nextTimelineUid++;
    t.retimeProcess = m_format.retimeProcess;
    t.toneMap = m_format.toneMap;
    t.colorManagement = m_format.colorManagement;
    if (monoAudio) {
        for (TrackData& track : t.audioTracks)
            track.mix.mono = true;
    }
    t.startTimecode = std::max<int64_t>(0, startTimecode.value_or(m_format.timelineStart));
    const quint64 uid = t.uid;
    beginEdit(tr("New Timeline"));
    addTimeline(std::move(t), binId);
    endEdit();
    return uid;
}

quint64 Project::importTimeline(TimelineData data, const QString& binId)
{
    data.uid = m_nextTimelineUid++;
    if (data.name.isEmpty())
        data.name = tr("Timeline");
    const bool nameTaken = std::any_of(m_slots.begin(), m_slots.end(),
        [&](const TimelineSlot& s) { return lookup(s.uid)->name == data.name; });
    if (nameTaken)
        data.name = uniqueTimelineName(data.name);
    data.width = m_format.width;
    data.height = m_format.height;
    data.retimeProcess = m_format.retimeProcess;
    data.toneMap = m_format.toneMap;
    data.colorManagement = m_format.colorManagement;
    data.useProjectSettings = data.fps == m_format.fps;
    const quint64 uid = data.uid;
    beginEdit(tr("Import Timeline"));
    addTimeline(std::move(data), binId);
    endEdit();
    return uid;
}

quint64 Project::duplicateTimeline(quint64 uid)
{
    const auto source = timelineData(uid);
    if (!source)
        return 0;
    return duplicateTimeline(
        uid, tr("%1 copy").arg(source->name), tr("Duplicate Timeline"), {});
}

quint64 Project::duplicateTimeline(quint64 uid, const QString& name, const QString& label,
    const std::function<void(TimelineData&)>& change)
{
    const auto source = timelineData(uid);
    if (!source)
        return 0;
    TimelineData t = *source;
    t.uid = m_nextTimelineUid++;
    t.name = name;
    if (change)
        change(t);
    const MediaItem* item = m_mediaPool->item(timelineItemId(uid));
    const quint64 newUid = t.uid;
    beginEdit(label);
    addTimeline(std::move(t), item ? item->binId : QString());
    endEdit();
    return newUid;
}

bool Project::renameTimeline(quint64 uid, const QString& name)
{
    const auto source = timelineData(uid);
    if (!source || name.isEmpty())
        return false;
    beginEdit(tr("Rename Timeline"));
    auto copy = std::make_shared<TimelineData>(*source);
    copy->name = name;
    replaceTimeline(uid, std::move(copy));
    m_mediaPool->renameItem(timelineItemId(uid), name);
    endEdit();
    return true;
}

bool Project::deleteTimeline(quint64 uid)
{
    const auto data = timelineData(uid);
    if (!data || isEditing())
        return false;
    if (!data->compound) {
        const auto regular = std::count_if(m_slots.begin(), m_slots.end(),
            [this](const TimelineSlot& s) { return !lookup(s.uid)->compound; });
        if (regular <= 1)
            return false; // a project always keeps one timeline
    }
    if (uid == m_activeUid) {
        // Another open tab, else the first other regular timeline.
        quint64 next = 0;
        const qsizetype index = m_tabs.indexOf(uid);
        if (m_tabs.size() > 1)
            next = index + 1 < m_tabs.size() ? m_tabs[index + 1] : m_tabs[index - 1];
        for (const TimelineSlot& s : m_slots) {
            if (next == 0 && s.uid != uid && !lookup(s.uid)->compound)
                next = s.uid;
        }
        if (next == 0 || !setActiveTimeline(next))
            return false;
    }
    beginEdit(data->fusion ? tr("Delete Fusion Clip")
                : data->compound ? tr("Delete Compound Clip")
                                 : tr("Delete Timeline"));
    m_slots.erase(std::remove_if(m_slots.begin(), m_slots.end(),
                      [uid](const TimelineSlot& s) { return s.uid == uid; }),
        m_slots.end());
    m_mediaPool->removeItem(timelineItemId(uid));
    endEdit();
    if (m_tabs.removeAll(uid) > 0)
        emit tabsChanged();
    return true;
}

int Project::timelineUseCount(quint64 uid) const
{
    int count = 0;
    for (const TimelineSlot& s : m_slots) {
        const TimelineData& t = *lookup(s.uid);
        for (TrackType type : {TrackType::Video, TrackType::Audio}) {
            for (const TrackData& track : t.tracks(type)) {
                count += int(
                    std::count_if(track.clips.begin(), track.clips.end(), [uid](const ClipData& c) {
                        return c.kind == ClipKind::Nested && c.nestedUid == uid;
                    }));
            }
        }
    }
    return count;
}

bool Project::setTimelineFormat(
    quint64 uid, bool useProjectSettings, int width, int height, Rational fps)
{
    const auto source = timelineData(uid);
    if (!source)
        return false;
    auto copy = std::make_shared<TimelineData>(*source);
    copy->useProjectSettings = useProjectSettings;
    if (useProjectSettings) {
        copy->width = m_format.width;
        copy->height = m_format.height;
        copy->fps = m_format.fps;
    } else {
        copy->width = std::max(16, width);
        copy->height = std::max(16, height);
        if (fps.isValid())
            copy->fps = fps;
    }
    copy->startTimecode = convertTimecode(source->startTimecode, source->fps, copy->fps);
    if (*copy == *source)
        return true;
    // TODO(core): changing fps does not rescale existing clip positions yet.
    beginEdit(tr("Timeline Settings"));
    replaceTimeline(uid, std::move(copy));
    endEdit();
    return true;
}

bool Project::setTimelineStartTimecode(quint64 uid, int64_t frames)
{
    const auto source = timelineData(uid);
    if (!source)
        return false;
    frames = std::max<int64_t>(0, frames);
    if (source->startTimecode == frames)
        return true;
    auto copy = std::make_shared<TimelineData>(*source);
    copy->startTimecode = frames;
    beginEdit(tr("Starting Timecode"));
    replaceTimeline(uid, std::move(copy));
    endEdit();
    return true;
}

bool Project::setTimelineBusFormat(quint64 uid, BusFormat format)
{
    const auto source = timelineData(uid);
    if (!source)
        return false;
    if (source->mixer.format == format)
        return true;
    auto copy = std::make_shared<TimelineData>(*source);
    copy->mixer.format = format;
    beginEdit(tr("Main Bus Format"));
    replaceTimeline(uid, std::move(copy));
    endEdit();
    return true;
}

// ---- Nesting / compound clips ----

bool Project::canNest(quint64 inner, quint64 outer) const
{
    return compound::canNest(inner, outer, [this](quint64 uid) { return lookup(uid); });
}

quint64 Project::createCompoundClip(
    const QVector<quint64>& clipIds, const QString& name, const QString& binId, QString* error)
{
    TimelineData parent = m_timeline->data();
    const quint64 uid = m_nextTimelineUid;
    const QString finalName = name.isEmpty() ? uniqueTimelineName(tr("Compound Clip")) : name;
    std::optional<compound::CollapseResult> result
        = compound::collapse(parent, clipIds, uid, finalName, error);
    if (!result)
        return 0;
    ++m_nextTimelineUid;
    beginEdit(tr("New Compound Clip"));
    m_timeline->mutableData() = std::move(parent);
    addTimeline(std::move(result->nested), binId);
    // The instances point at their media pool item too (name, reveal in the media pool).
    const QString itemId = timelineItemId(uid);
    for (const quint64 id : std::as_const(result->instanceIds)) {
        if (ClipData* c = editops::clipById(m_timeline->mutableData(), id))
            c->mediaId = itemId;
    }
    endEdit();
    return uid;
}

std::optional<QVector<quint64>> Project::decomposeCompoundClip(quint64 clipId, QString* error)
{
    const TimelineData& data = m_timeline->data();
    const ClipData* clip = editops::clipById(data, clipId);
    if (!clip || clip->kind != ClipKind::Nested) {
        if (error)
            *error = tr("Select a compound clip to decompose.");
        return std::nullopt;
    }
    const auto nested = timelineData(clip->nestedUid);
    if (!nested) {
        if (error)
            *error = tr("The compound clip is offline (its timeline was deleted).");
        return std::nullopt;
    }
    // The linked audio/video part of the same compound clip is decomposed with it.
    QVector<quint64> ids {clipId};
    for (const quint64 id : editops::linkedClips(data, clipId)) {
        const ClipData* c = editops::clipById(data, id);
        if (id != clipId && c && c->kind == ClipKind::Nested && c->nestedUid == clip->nestedUid)
            ids.append(id);
    }
    TimelineData copy = data;
    std::optional<QVector<quint64>> restored = compound::decompose(copy, ids, *nested, error);
    if (!restored)
        return std::nullopt;
    beginEdit(tr("Decompose in Place"));
    m_timeline->mutableData() = std::move(copy);
    endEdit();
    return restored;
}

} // namespace kk
