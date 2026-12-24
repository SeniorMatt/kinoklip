// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/color/ShotMatch.h"

#include "core/EditOps.h"
#include "core/GradeGroups.h"
#include "core/Project.h"
#include "render/ColorMatch.h"
#include "ui/color/ColorFrameSource.h"

#include <QCoreApplication>

#include <algorithm>

namespace kk::shotmatch {

namespace {

QString nodeLabel()
{
    return QCoreApplication::translate("kk::ShotMatch", "Shot Match");
}

/// The clip's own picture as it enters the new node: its Group Pre-Clip and clip grades,
/// without the Group Post-Clip and timeline grades that come after.
std::shared_ptr<const TimelineData> judged(
    const TimelineData& data, quint64 clipId, const QString& label)
{
    const auto isolated = ColorFrameSource::isolatedTimeline(data, clipId);
    if (!isolated)
        return nullptr;
    auto copy = std::make_shared<TimelineData>(*isolated);
    copy->grade = {};
    copy->toneMap = {};
    copy->outputSizing = {};
    for (GradeGroup& g : copy->gradeGroups)
        g.post = {};
    for (TrackData& track : copy->videoTracks) {
        for (ClipData& c : track.clips) {
            if (c.id == clipId)
                removeLastNode(c.grade, label);
        }
    }
    return copy;
}

} // namespace

void removeLastNode(ClipGrade& grade, const QString& label)
{
    const GradeNode* last = grade.node(grade.output);
    if (last && last->label == label)
        gradeops::removeNode(grade, last->id);
}

bool sampleClip(const TimelineData& data, quint64 clipId, const QString& label,
    const RenderFn& render, std::vector<colormatch::Rgb>& samples,
    const std::function<bool()>& frameDone)
{
    const ClipData* c = editops::clipById(data, clipId);
    const auto timeline = c ? judged(data, clipId, label) : nullptr;
    for (int i = 0; i < colormatch::kFramesPerClip; ++i) {
        if (frameDone && !frameDone())
            return false;
        if (!timeline)
            continue;
        // Spread over the clip, away from its very ends (fades, transitions).
        const int64_t frame
            = c->start + c->duration * (2 * i + 1) / (2 * colormatch::kFramesPerClip);
        colormatch::addFrame(render(timeline, frame), samples);
    }
    return true;
}

Result run(Project& project, quint64 timelineUid, quint64 referenceId,
    const QVector<quint64>& clipIds, const RenderFn& render, const ProgressFn& progress)
{
    Result result;
    const auto data = project.timelineData(timelineUid);
    if (!data || !render || !editops::clipById(*data, referenceId))
        return result;
    QVector<quint64> targets = clipIds;
    targets.removeAll(referenceId);
    const int total = int(targets.size() + 1) * colormatch::kFramesPerClip;
    int done = 0;
    const auto sample = [&](quint64 id, std::vector<colormatch::Rgb>& out) {
        return sampleClip(*data, id, nodeLabel(), render, out,
            [&] { return !progress || progress(done++, total); });
    };
    std::vector<colormatch::Rgb> reference;
    if (!sample(referenceId, reference)) {
        result.cancelled = true;
        return result;
    }
    QVector<std::pair<quint64, ClipGrade>> grades;
    for (const quint64 id : std::as_const(targets)) {
        std::vector<colormatch::Rgb> samples;
        if (!sample(id, samples)) {
            result.cancelled = true;
            return result;
        }
        const colormatch::Correction c = colormatch::solve(samples, reference);
        if (!c.valid) {
            ++result.skipped;
            continue;
        }
        ClipGrade grade = project.clipGrade(timelineUid, id);
        removeLastNode(grade, nodeLabel());
        if (grade.isEmpty())
            gradeops::initialize(grade);
        const quint64 node = gradeops::addSerialNode(grade, grade.output);
        if (GradeNode* n = grade.node(node)) {
            n->label = nodeLabel();
            colormatch::write(c, *n);
            grades.append({id, grade});
        }
    }
    if (progress)
        progress(total, total);
    if (grades.isEmpty())
        return result;
    project.beginEdit(nodeLabel());
    for (const auto& [id, grade] : std::as_const(grades)) {
        if (project.setClipGrades(timelineUid, {id}, grade, nodeLabel()) == 1)
            ++result.matched;
        else
            ++result.skipped;
    }
    project.endEdit();
    return result;
}

} // namespace kk::shotmatch
