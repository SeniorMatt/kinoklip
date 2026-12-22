// SPDX-License-Identifier: GPL-3.0-or-later
// Project: the Color page's undoable entry points (clip grades, the timeline grade).
#include <algorithm>
#include <QRandomGenerator>
#include <QSet>

#include "core/EditOps.h"
#include "core/GradeGroups.h"
#include "core/Project.h"

namespace kk {

namespace {

/// The grade slot of clip @p clipId in @p data, or nullptr (unknown clip, locked track).
ClipGrade* mutableClipGrade(TimelineData& data, quint64 clipId)
{
    const auto loc = editops::findClip(data, clipId);
    TrackData* track = loc ? data.track(loc->track) : nullptr;
    if (!track || track->locked)
        return nullptr;
    return &track->clips[size_t(loc->clipIndex)].grade;
}

} // namespace

void Project::notifyLiveGrade()
{
    // Inside a drag (wheel, curve, qualifier...) the outer edit tells the timeline's listeners
    // only at its end, so the viewer showed the grade only after the release. Tell them now:
    // the engine keeps the latest snapshot and drops what it has in flight; the undo step stays
    // one (pushed by the outer endEdit).
    if (m_editDepth > 0)
        m_timeline->notifyChanged();
}

bool Project::setClipGrade(
    quint64 timelineUid, quint64 clipId, const ClipGrade& grade, const QString& label)
{
    return setClipGrades(timelineUid, {clipId}, grade, label) == 1
        || clipGrade(timelineUid, clipId) == grade;
}

int Project::setClipGrades(quint64 timelineUid, const QVector<quint64>& clipIds,
    const ClipGrade& grade, const QString& label)
{
    const auto source = timelineData(timelineUid);
    if (!source)
        return 0;
    // Which clips change (unknown / locked / already equal ones are skipped).
    QVector<quint64> changing;
    for (const quint64 id : clipIds) {
        const auto loc = editops::findClip(*source, id);
        const TrackData* track = loc ? source->track(loc->track) : nullptr;
        if (!track || track->locked || changing.contains(id))
            continue;
        if (track->clips[size_t(loc->clipIndex)].grade != grade)
            changing.append(id);
    }
    if (changing.isEmpty())
        return 0;
    // The media whose remote grade this changes: every other remote clip of it follows.
    QSet<QString> remote;
    for (const quint64 id : std::as_const(changing)) {
        const ClipData* c = editops::clipById(*source, id);
        if (c && c->gradeRemote && !c->mediaId.isEmpty())
            remote.insert(c->mediaId);
    }
    beginEdit(label);
    if (timelineUid == m_activeUid) {
        for (const quint64 id : std::as_const(changing)) {
            if (ClipGrade* slot = mutableClipGrade(m_timeline->mutableData(), id))
                *slot = grade;
        }
    } else {
        auto copy = std::make_shared<TimelineData>(*source);
        for (const quint64 id : std::as_const(changing)) {
            if (ClipGrade* slot = mutableClipGrade(*copy, id))
                *slot = grade;
        }
        replaceTimeline(timelineUid, std::move(copy));
    }
    if (!remote.isEmpty()) {
        editEveryTimeline(label, [&](TimelineData& data) {
            bool any = false;
            for (TrackData& track : data.videoTracks) {
                if (track.locked)
                    continue;
                for (ClipData& c : track.clips) {
                    if (c.gradeRemote && remote.contains(c.mediaId) && c.grade != grade) {
                        c.grade = grade;
                        any = true;
                    }
                }
            }
            return any;
        });
    }
    endEdit();
    notifyLiveGrade();
    return int(changing.size());
}

bool Project::editEveryTimeline(
    const QString& label, const std::function<bool(TimelineData&)>& change)
{
    bool any = false;
    beginEdit(label);
    const QVector<quint64> uids = timelineUids();
    for (const quint64 uid : uids) {
        const auto source = timelineData(uid);
        if (!source)
            continue;
        // Try on a copy first: an untouched timeline stays the same snapshot.
        auto copy = std::make_shared<TimelineData>(*source);
        if (!change(*copy))
            continue;
        any = true;
        if (uid == m_activeUid)
            change(m_timeline->mutableData());
        else
            replaceTimeline(uid, std::move(copy));
    }
    endEdit();
    return any;
}

QVector<GradeGroup> Project::gradeGroups() const
{
    return m_timeline->data().gradeGroups;
}

quint64 Project::addGradeGroup(
    quint64 timelineUid, const QVector<quint64>& clipIds, const QString& name)
{
    const auto source = timelineData(timelineUid);
    if (!source)
        return 0;
    const bool any = std::any_of(clipIds.begin(), clipIds.end(), [&](quint64 id) {
        const auto loc = editops::findClip(*source, id);
        return loc && loc->track.type == TrackType::Video
            && !source->track(loc->track)->locked;
    });
    if (!any)
        return 0;
    const QVector<GradeGroup> groups = gradeGroups();
    const auto taken = [&](const QString& n) {
        return std::any_of(
            groups.begin(), groups.end(), [&](const GradeGroup& g) { return g.name == n; });
    };
    GradeGroup group;
    group.name = name.trimmed();
    for (int n = 1; group.name.isEmpty() || taken(group.name); ++n)
        group.name = tr("Group %1").arg(n);
    // A random id below 2^52: exact in JSON, and two projects' groups do not collide.
    do {
        group.id = QRandomGenerator::global()->generate64() >> 12;
    } while (group.id == 0 || gradegroups::find(m_timeline->data(), group.id));
    beginEdit(tr("Add into a New Group"));
    editEveryTimeline(tr("Add into a New Group"), [&](TimelineData& data) {
        data.gradeGroups.append(group);
        return true;
    });
    setClipsGradeGroup(timelineUid, clipIds, group.id);
    endEdit();
    return group.id;
}

int Project::setClipsGradeGroup(
    quint64 timelineUid, const QVector<quint64>& clipIds, quint64 groupId)
{
    const auto source = timelineData(timelineUid);
    if (!source || (groupId != 0 && !gradegroups::find(*source, groupId)))
        return 0;
    QVector<quint64> changing;
    for (const quint64 id : clipIds) {
        const auto loc = editops::findClip(*source, id);
        if (!loc || loc->track.type != TrackType::Video || changing.contains(id))
            continue;
        const TrackData* track = source->track(loc->track);
        if (!track->locked && track->clips[size_t(loc->clipIndex)].group != groupId)
            changing.append(id);
    }
    if (changing.isEmpty())
        return 0;
    const auto change = [&](TimelineData& data) {
        for (TrackData& track : data.videoTracks) {
            for (ClipData& c : track.clips) {
                if (changing.contains(c.id))
                    c.group = groupId;
            }
        }
    };
    beginEdit(groupId ? tr("Assign to Group") : tr("Remove from Group"));
    if (timelineUid == m_activeUid) {
        change(m_timeline->mutableData());
    } else {
        auto copy = std::make_shared<TimelineData>(*source);
        change(*copy);
        replaceTimeline(timelineUid, std::move(copy));
    }
    endEdit();
    notifyLiveGrade();
    return int(changing.size());
}

bool Project::renameGradeGroup(quint64 groupId, const QString& name)
{
    const QString trimmed = name.trimmed();
    const QVector<GradeGroup> groups = gradeGroups();
    if (trimmed.isEmpty() || !gradegroups::find(m_timeline->data(), groupId)
        || std::any_of(groups.begin(), groups.end(), [&](const GradeGroup& g) {
               return g.id != groupId && g.name == trimmed;
           }))
        return false;
    editEveryTimeline(tr("Rename Group"), [&](TimelineData& data) {
        bool any = false;
        for (GradeGroup& g : data.gradeGroups) {
            if (g.id == groupId && g.name != trimmed) {
                g.name = trimmed;
                any = true;
            }
        }
        return any;
    });
    return true;
}

bool Project::dissolveGradeGroup(quint64 groupId)
{
    if (!gradegroups::find(m_timeline->data(), groupId))
        return false;
    return editEveryTimeline(tr("Dissolve Group"), [&](TimelineData& data) {
        bool any = data.gradeGroups.removeIf(
                       [&](const GradeGroup& g) { return g.id == groupId; })
            > 0;
        for (TrackData& track : data.videoTracks) {
            for (ClipData& c : track.clips) {
                if (c.group == groupId) {
                    c.group = 0;
                    any = true;
                }
            }
        }
        return any;
    });
}

bool Project::setGroupGrade(
    quint64 groupId, bool post, const ClipGrade& grade, const QString& label)
{
    if (!gradegroups::find(m_timeline->data(), groupId))
        return false;
    editEveryTimeline(label, [&](TimelineData& data) {
        for (GradeGroup& g : data.gradeGroups) {
            ClipGrade& slot = post ? g.post : g.pre;
            if (g.id == groupId && slot != grade) {
                slot = grade;
                return true;
            }
        }
        return false;
    });
    notifyLiveGrade();
    return true;
}

bool Project::setClipRemoteGrade(quint64 timelineUid, quint64 clipId, bool on)
{
    const auto source = timelineData(timelineUid);
    const ClipData* clip = source ? editops::clipById(*source, clipId) : nullptr;
    if (!clip || clip->kind != ClipKind::Media || clip->mediaId.isEmpty()
        || clip->gradeRemote == on)
        return false;
    // The media's remote grade: what its remote clips show, else what one of them last showed,
    // else this clip's grade.
    ClipGrade remote = clip->grade;
    if (on) {
        bool found = false;
        for (const bool live : {true, false}) {
            const QVector<quint64> uids = timelineUids();
            for (const quint64 uid : uids) {
                const auto data = timelineData(uid);
                for (const TrackData& track : data->videoTracks) {
                    for (const ClipData& c : track.clips) {
                        if (found || c.mediaId != clip->mediaId || c.gradeRemote != live
                            || (!live && c.gradeStash.isEmpty()))
                            continue;
                        remote = live ? c.grade : c.gradeStash;
                        found = true;
                    }
                }
            }
        }
    }
    return editClipLocal(timelineUid, clipId,
        on ? tr("Use Remote Version") : tr("Use Local Version"),
        [&](ClipData& c) { return gradegroups::setRemote(c, on, remote); });
}

bool Project::editClipLocal(quint64 timelineUid, quint64 clipId, const QString& label,
    const std::function<bool(ClipData&)>& change)
{
    const auto source = timelineData(timelineUid);
    if (!source)
        return false;
    const auto locate = [&](TimelineData& data) -> ClipData* {
        const auto loc = editops::findClip(data, clipId);
        TrackData* track = loc ? data.track(loc->track) : nullptr;
        return track && !track->locked ? &track->clips[size_t(loc->clipIndex)] : nullptr;
    };
    // Try on a copy first: no undo step for a change that does nothing.
    TimelineData probe = *source;
    ClipData* probed = locate(probe);
    if (!probed || !change(*probed))
        return false;
    if (timelineUid == m_activeUid) {
        beginEdit(label);
        if (ClipData* c = locate(m_timeline->mutableData()))
            change(*c);
        endEdit();
        notifyLiveGrade();
        return true;
    }
    auto copy = std::make_shared<TimelineData>(*source);
    change(*locate(*copy));
    beginEdit(label);
    replaceTimeline(timelineUid, std::move(copy));
    endEdit();
    return true;
}

ClipGrade Project::clipGrade(quint64 timelineUid, quint64 clipId) const
{
    const auto data = timelineData(timelineUid);
    const ClipData* clip = data ? editops::clipById(*data, clipId) : nullptr;
    return clip ? clip->grade : ClipGrade {};
}

bool Project::setTimelineGrade(quint64 timelineUid, const ClipGrade& grade, const QString& label)
{
    const auto source = timelineData(timelineUid);
    if (!source)
        return false;
    if (source->grade == grade)
        return true; // nothing to do (and no empty undo step)
    if (timelineUid == m_activeUid) {
        beginEdit(label);
        m_timeline->mutableData().grade = grade;
        endEdit();
        notifyLiveGrade();
        return true;
    }
    auto copy = std::make_shared<TimelineData>(*source);
    copy->grade = grade;
    beginEdit(label);
    replaceTimeline(timelineUid, std::move(copy));
    endEdit();
    return true;
}

ClipGrade Project::timelineGrade(quint64 timelineUid) const
{
    const auto data = timelineData(timelineUid);
    return data ? data->grade : ClipGrade {};
}

bool Project::setOutputBlanking(quint64 timelineUid, double aspect, const QString& label)
{
    const auto source = timelineData(timelineUid);
    if (!source)
        return false;
    aspect = aspect > 0.0 ? std::min(aspect, 10.0) : 0.0;
    if (source->outputBlanking == aspect)
        return true;
    if (timelineUid == m_activeUid) {
        beginEdit(label);
        m_timeline->mutableData().outputBlanking = aspect;
        endEdit();
        return true;
    }
    auto copy = std::make_shared<TimelineData>(*source);
    copy->outputBlanking = aspect;
    beginEdit(label);
    replaceTimeline(timelineUid, std::move(copy));
    endEdit();
    return true;
}

double Project::outputBlanking(quint64 timelineUid) const
{
    const auto data = timelineData(timelineUid);
    return data ? data->outputBlanking : 0.0;
}

bool Project::setClipTransform(
    quint64 timelineUid, quint64 clipId, const ParamSet& transform, const QString& label)
{
    const auto source = timelineData(timelineUid);
    if (!source)
        return false;
    const auto loc = editops::findClip(*source, clipId);
    const TrackData* track = loc ? source->track(loc->track) : nullptr;
    if (!track || track->locked)
        return false;
    if (track->clips[size_t(loc->clipIndex)].transform == transform)
        return true;
    auto slot = [&](TimelineData& data) -> ParamSet* {
        const auto l = editops::findClip(data, clipId);
        TrackData* t = l ? data.track(l->track) : nullptr;
        return t ? &t->clips[size_t(l->clipIndex)].transform : nullptr;
    };
    if (timelineUid == m_activeUid) {
        beginEdit(label);
        if (ParamSet* p = slot(m_timeline->mutableData()))
            *p = transform;
        endEdit();
        notifyLiveGrade();
        return true;
    }
    auto copy = std::make_shared<TimelineData>(*source);
    if (ParamSet* p = slot(*copy))
        *p = transform;
    beginEdit(label);
    replaceTimeline(timelineUid, std::move(copy));
    endEdit();
    return true;
}

ParamSet Project::clipTransform(quint64 timelineUid, quint64 clipId) const
{
    const auto data = timelineData(timelineUid);
    const ClipData* clip = data ? editops::clipById(*data, clipId) : nullptr;
    return clip ? clip->transform : ParamSet {};
}

bool Project::setOutputSizing(quint64 timelineUid, const ParamSet& sizing, const QString& label)
{
    const auto source = timelineData(timelineUid);
    if (!source)
        return false;
    if (source->outputSizing == sizing)
        return true;
    if (timelineUid == m_activeUid) {
        beginEdit(label);
        m_timeline->mutableData().outputSizing = sizing;
        endEdit();
        notifyLiveGrade();
        return true;
    }
    auto copy = std::make_shared<TimelineData>(*source);
    copy->outputSizing = sizing;
    beginEdit(label);
    replaceTimeline(timelineUid, std::move(copy));
    endEdit();
    return true;
}

ParamSet Project::outputSizing(quint64 timelineUid) const
{
    const auto data = timelineData(timelineUid);
    return data ? data->outputSizing : ParamSet {};
}

} // namespace kk
