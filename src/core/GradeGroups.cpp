// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/GradeGroups.h"

namespace kk::gradegroups {

const GradeGroup* find(const TimelineData& timeline, quint64 id)
{
    for (const GradeGroup& g : timeline.gradeGroups) {
        if (g.id == id && id != 0)
            return &g;
    }
    return nullptr;
}

ClipGrade chain(const ClipGrade& pre, const ClipGrade& clip, const ClipGrade& post)
{
    ClipGrade out;
    for (const ClipGrade* stage : {&pre, &clip, &post}) {
        if (!stage->isEmpty() && stage->output != 0)
            gradeops::appendGraph(out, *stage);
    }
    out.motion = clip.motion;
    return out;
}

const ClipGrade& renderGrade(
    const TimelineData& timeline, const ClipData& clip, ClipGrade& storage)
{
    const GradeGroup* g = clip.group ? find(timeline, clip.group) : nullptr;
    if (!g || (g->pre.isEmpty() && g->post.isEmpty()))
        return clip.grade;
    storage = chain(g->pre, clip.grade, g->post);
    return storage;
}

bool setRemote(ClipData& clip, bool on, const ClipGrade& remote)
{
    if (clip.gradeRemote == on)
        return false;
    ClipGrade other = std::move(clip.grade);
    clip.grade = on ? remote : clip.gradeStash;
    clip.gradeStash = std::move(other);
    clip.gradeRemote = on;
    return true;
}

} // namespace kk::gradegroups
