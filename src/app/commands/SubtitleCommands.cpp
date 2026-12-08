// SPDX-License-Identifier: GPL-3.0-or-later
// Commands: subtitle.track_list, subtitle.cue_list, subtitle.cue_add, subtitle.cue_set,
// subtitle.cue_delete: the native subtitle tracks (ST1, ST2, ...) and their cues, which are
// ClipKind::Subtitle clips (core/Subtitles.h). Times are timeline frames or timecode; a cue is
// [start, end) with `end` exclusive, like a clip. Edits go through ops::overwriteClip() and the
// same fields the timeline's caption editing changes, one undo step each.
#include "app/commands/Command.h"
#include "app/commands/CommandSupport.h"
#include "core/EditOps.h"
#include "core/ParamKeys.h"
#include "core/Project.h"
#include "core/Subtitles.h"
#include "core/Timeline.h"
#include "ui/common/TimecodeFormat.h"
#include "ui/timeline/TimelineEditUtil.h"

#include <algorithm>

namespace kk::commands {

namespace ops = editops;
using timelineedit::runEdit;

namespace {

QString subtitleTrackName(int index)
{
    return QStringLiteral("ST%1").arg(index + 1);
}

/// "ST1" (case does not matter) to a subtitle track index; -1 when not of that form or missing.
int parseSubtitleTrack(const TimelineData& data, const QString& name)
{
    const QString n = name.trimmed().toUpper();
    if (!n.startsWith(QLatin1String("ST")))
        return -1;
    bool ok = false;
    const int number = n.mid(2).toInt(&ok);
    return ok && number >= 1 && number <= int(data.subtitleTracks.size()) ? number - 1 : -1;
}

int64_t toMicroseconds(int64_t frames, Rational fps)
{
    return fps.isValid() ? int64_t(std::llround(double(frames) * 1e6 / fps.toDouble())) : 0;
}

QJsonObject cueJson(const TimelineData& data, int track, const ClipData& clip)
{
    return {{QStringLiteral("clip"), qint64(clip.id)},
        {QStringLiteral("track"), subtitleTrackName(track)},
        {QStringLiteral("start"), qint64(clip.start)},
        {QStringLiteral("end"), qint64(clip.end())},
        {QStringLiteral("startTimecode"), timecode::format(clip.start, data.fps)},
        {QStringLiteral("endTimecode"), timecode::format(clip.end(), data.fps)},
        {QStringLiteral("startUs"), qint64(toMicroseconds(clip.start, data.fps))},
        {QStringLiteral("endUs"), qint64(toMicroseconds(clip.end(), data.fps))},
        {QStringLiteral("text"), subtitles::captionText(clip)},
        {QStringLiteral("ownStyle"), subtitles::hasOwnStyle(clip)},
        {QStringLiteral("enabled"), clip.enabled}};
}

QJsonObject trackJson(const TimelineData& data, int index)
{
    const TrackData& t = data.subtitleTracks[size_t(index)];
    return {{QStringLiteral("track"), subtitleTrackName(index)}, {QStringLiteral("name"), t.name},
        {QStringLiteral("language"), t.language}, {QStringLiteral("enabled"), t.enabled},
        {QStringLiteral("locked"), t.locked}, {QStringLiteral("cues"), int(t.clips.size())}};
}

/// Subtitle track @p index of @p name argument, or the first one; failure when there is none.
std::optional<CommandResult> trackOrFail(
    const TimelineData& data, const CommandArgs& args, int& index, bool editing)
{
    const QString name = args.string(QStringLiteral("track"), QStringLiteral("ST1"));
    index = parseSubtitleTrack(data, name);
    if (index < 0)
        return fail("unknown_track",
            QStringLiteral("no subtitle track \"%1\" (see subtitle.track_list)").arg(name));
    if (editing && data.subtitleTracks[size_t(index)].locked)
        return fail("track_locked", QStringLiteral("track %1 is locked").arg(subtitleTrackName(index)));
    return std::nullopt;
}

/// The caption clip @p id (a `clip` argument), its subtitle track index; failure otherwise.
std::optional<CommandResult> cueOrFail(const TimelineData& data, const CommandArgs& args,
    FoundClip& found, bool editing)
{
    const quint64 id = quint64(args.integer(QStringLiteral("clip")));
    if (auto bad = findClipOrFail(data, id, found))
        return bad;
    if (found.track.type != TrackType::Subtitle)
        return fail("bad_value",
            QStringLiteral("clip %1 is not a subtitle cue (see subtitle.cue_list)").arg(id));
    if (editing && data.track(found.track)->locked)
        return fail("track_locked",
            QStringLiteral("track %1 is locked").arg(subtitleTrackName(found.track.index)));
    return std::nullopt;
}

CommandResult runTrackList(CommandContext& ctx, const CommandArgs&)
{
    const TimelineData& data = ctx.project->timeline()->data();
    QJsonArray list;
    for (int i = 0; i < int(data.subtitleTracks.size()); ++i)
        list.append(trackJson(data, i));
    return CommandResult::success({{QStringLiteral("tracks"), list}},
        QStringLiteral("%1 subtitle track(s)").arg(list.size()));
}

CommandResult runCueList(CommandContext& ctx, const CommandArgs& args)
{
    const TimelineData& data = ctx.project->timeline()->data();
    std::optional<int64_t> from, to;
    if (auto bad = readTime(args, QStringLiteral("from"), data.fps, from))
        return *bad;
    if (auto bad = readTime(args, QStringLiteral("to"), data.fps, to))
        return *bad;
    QVector<int> tracks;
    if (args.has(QStringLiteral("track"))) {
        int index = 0;
        if (auto bad = trackOrFail(data, args, index, false))
            return *bad;
        tracks.append(index);
    } else {
        for (int i = 0; i < int(data.subtitleTracks.size()); ++i)
            tracks.append(i);
    }
    QJsonArray cues;
    for (const int t : tracks) {
        for (const ClipData& clip : data.subtitleTracks[size_t(t)].clips) {
            if ((from && clip.end() <= *from) || (to && clip.start >= *to))
                continue;
            cues.append(cueJson(data, t, clip));
        }
    }
    return CommandResult::success({{QStringLiteral("cues"), cues}},
        QStringLiteral("%1 cue(s)").arg(cues.size()));
}

/// True if [start, end) overlaps another cue of the track (not @p ignoreId).
bool overlapsOther(const TrackData& track, quint64 ignoreId, int64_t start, int64_t end)
{
    return std::any_of(track.clips.begin(), track.clips.end(), [&](const ClipData& c) {
        return c.id != ignoreId && c.start < end && start < c.end();
    });
}

/// The end of the cue from `end` or `duration`, else @p fallback frames after the start.
std::optional<CommandResult> readEnd(const CommandArgs& args, const TimelineData& data,
    int64_t start, int64_t fallbackLength, int64_t& end)
{
    std::optional<int64_t> endValue, length;
    if (auto bad = readTime(args, QStringLiteral("end"), data.fps, endValue))
        return bad;
    if (auto bad = readTime(args, QStringLiteral("duration"), data.fps, length))
        return bad;
    if (endValue && length)
        return fail("bad_value", QStringLiteral("give `end` or `duration`, not both"));
    end = endValue ? *endValue : start + (length ? *length : fallbackLength);
    if (end <= start)
        return fail("out_of_range", QStringLiteral("a cue must end after it starts"));
    return std::nullopt;
}

CommandResult runCueAdd(CommandContext& ctx, const CommandArgs& args)
{
    Project& project = *ctx.project;
    const TimelineData& data = project.timeline()->data();
    std::optional<int64_t> start;
    if (auto bad = readTime(args, QStringLiteral("start"), data.fps, start))
        return *bad;
    if (!start)
        return fail("missing_parameter", QStringLiteral("`start` is required"));
    if (*start < 0)
        return fail("out_of_range", QStringLiteral("the start cannot be before frame 0"));
    const QString text = args.string(QStringLiteral("text"));
    if (text.trimmed().isEmpty())
        return fail("bad_value", QStringLiteral("a cue needs some text"));
    int64_t end = 0;
    const int64_t defaultLength = std::max<int64_t>(1, int64_t(std::llround(3.0 * data.fps.toDouble())));
    if (auto bad = readEnd(args, data, *start, defaultLength, end))
        return *bad;
    // The track: the one named, else ST1; a project without a subtitle track gets one.
    int track = 0;
    const bool needTrack = data.subtitleTracks.empty() && !args.has(QStringLiteral("track"));
    if (!needTrack) {
        if (auto bad = trackOrFail(data, args, track, true))
            return *bad;
        if (overlapsOther(data.subtitleTracks[size_t(track)], 0, *start, end))
            return fail("overlap",
                QStringLiteral("another cue of %1 is already shown between frames %2 and %3 "
                               "(subtitle.cue_list); a track shows one cue at a time")
                    .arg(subtitleTrackName(track))
                    .arg(*start)
                    .arg(end));
    }
    quint64 id = 0;
    runEdit(&project, QStringLiteral("Add Subtitle"), [&](TimelineData& d) {
        if (needTrack)
            track = ops::addTrack(d, TrackType::Subtitle);
        id = ops::overwriteClip(d, TrackRef {TrackType::Subtitle, track},
            subtitles::makeCaption(text, *start, end - *start));
        return id != 0;
    });
    if (id == 0)
        return fail("edit_refused", QStringLiteral("the cue was not added"));
    const TimelineData& after = project.timeline()->data();
    return CommandResult::success(
        {{QStringLiteral("cue"), cueJson(after, track, *ops::clipById(after, id))}},
        QStringLiteral("added cue %1 on %2").arg(id).arg(subtitleTrackName(track)));
}

CommandResult runCueSet(CommandContext& ctx, const CommandArgs& args)
{
    Project& project = *ctx.project;
    const TimelineData& data = project.timeline()->data();
    FoundClip found;
    if (auto bad = cueOrFail(data, args, found, true))
        return *bad;
    const ClipData& old = *found.clip;
    std::optional<int64_t> startValue;
    if (auto bad = readTime(args, QStringLiteral("start"), data.fps, startValue))
        return *bad;
    const int64_t start = startValue.value_or(old.start);
    int64_t end = old.end();
    if (args.has(QStringLiteral("end")) || args.has(QStringLiteral("duration"))) {
        if (auto bad = readEnd(args, data, start, old.duration, end))
            return *bad;
    } else if (startValue) {
        end = start + old.duration; // moving the start moves the cue, its length stays
    }
    if (start < 0 || end <= start)
        return fail("out_of_range", QStringLiteral("a cue must start at 0 or later and end after it starts"));
    const bool changesTime = start != old.start || end != old.end();
    const bool changesText = args.has(QStringLiteral("text"));
    if (changesText && args.string(QStringLiteral("text")).trimmed().isEmpty())
        return fail("bad_value", QStringLiteral("a cue needs some text"));
    if (!changesTime && !changesText && !args.has(QStringLiteral("enabled")))
        return fail("missing_parameter", QStringLiteral("nothing to set: give text, start, end, duration or enabled"));
    if (changesTime
        && overlapsOther(data.subtitleTracks[size_t(found.track.index)], old.id, start, end))
        return fail("overlap",
            QStringLiteral("another cue is already shown between frames %1 and %2").arg(start).arg(end));
    const quint64 id = old.id;
    runEdit(&project, QStringLiteral("Edit Subtitle"), [&](TimelineData& d) {
        ClipData* clip = ops::clipById(d, id);
        if (!clip)
            return false;
        if (changesText) {
            const QString text = args.string(QStringLiteral("text"));
            clip->title.setStatic(keys::Text, text);
            clip->name = text.section(QLatin1Char('\n'), 0, 0);
        }
        if (changesTime) {
            clip->start = start;
            clip->duration = end - start;
        }
        if (args.has(QStringLiteral("enabled")))
            clip->enabled = args.boolean(QStringLiteral("enabled"));
        // Captions keep to their start order within the track.
        auto& clips = d.subtitleTracks[size_t(found.track.index)].clips;
        std::stable_sort(clips.begin(), clips.end(),
            [](const ClipData& a, const ClipData& b) { return a.start < b.start; });
        return true;
    });
    const TimelineData& after = project.timeline()->data();
    const auto loc = ops::findClip(after, id);
    return CommandResult::success(
        {{QStringLiteral("cue"), cueJson(after, loc->track.index, *ops::clipById(after, id))}},
        QStringLiteral("updated cue %1").arg(id));
}

CommandResult runCueDelete(CommandContext& ctx, const CommandArgs& args)
{
    Project& project = *ctx.project;
    FoundClip found;
    if (auto bad = cueOrFail(project.timeline()->data(), args, found, true))
        return *bad;
    const quint64 id = found.clip->id;
    const TrackRef track = found.track;
    runEdit(&project, QStringLiteral("Delete Subtitle"), [&](TimelineData& d) {
        auto& clips = d.subtitleTracks[size_t(track.index)].clips;
        const auto it = std::find_if(clips.begin(), clips.end(),
            [&](const ClipData& c) { return c.id == id; });
        if (it == clips.end())
            return false;
        clips.erase(it);
        return true;
    });
    return CommandResult::success({{QStringLiteral("clip"), qint64(id)}},
        QStringLiteral("deleted cue %1").arg(id));
}

} // namespace

void registerSubtitleCommands(CommandRegistry& registry)
{
    const ParamSpec track {QStringLiteral("track"), ParamType::String,
        QStringLiteral("subtitle track: ST1, ST2, ... (see subtitle.track_list)"), false,
        QStringLiteral("ST1"), {}};
    const ParamSpec clip {QStringLiteral("clip"), ParamType::Integer,
        QStringLiteral("cue (clip) id (see subtitle.cue_list)"), true, {}, {}};
    const ParamSpec text {QStringLiteral("text"), ParamType::String,
        QStringLiteral("the caption text; a new line makes a second line"), false, {}, {}};
    const ParamSpec end {QStringLiteral("end"), ParamType::Time,
        QStringLiteral("frame where the cue ends (exclusive), frames or timecode"), false, {}, {}};
    const ParamSpec duration {QStringLiteral("duration"), ParamType::Time,
        QStringLiteral("length of the cue instead of `end`"), false, {}, {}};
    registry.add({{QStringLiteral("subtitle.track_list"),
                      QStringLiteral("List the subtitle tracks of the timeline: name, language, "
                                     "number of cues."),
                      {}, ProjectUse::Read, true},
        runTrackList});
    registry.add({{QStringLiteral("subtitle.cue_list"),
                      QStringLiteral("List the cues (captions) of the subtitle tracks: id, start "
                                     "and end as frame, timecode and microseconds, text. Optionally "
                                     "one track and only the cues between `from` and `to`."),
                      {{QStringLiteral("track"), ParamType::String,
                           QStringLiteral("only this subtitle track (default: all)"), false, {}, {}},
                          {QStringLiteral("from"), ParamType::Time,
                              QStringLiteral("only cues that end after this time"), false, {}, {}},
                          {QStringLiteral("to"), ParamType::Time,
                              QStringLiteral("only cues that start before this time"), false, {}, {}}},
                      ProjectUse::Read, true},
        runCueList});
    registry.add({{QStringLiteral("subtitle.cue_add"),
                      QStringLiteral("Add a cue (caption) to a subtitle track; the project gets "
                                     "ST1 when it has no subtitle track. Without `end` or "
                                     "`duration` it lasts 3 seconds. A track shows one cue at a "
                                     "time: an overlap is refused."),
                      {track,
                          {QStringLiteral("start"), ParamType::Time,
                              QStringLiteral("frame where the cue starts, frames or timecode"),
                              true, {}, {}},
                          end, duration,
                          {QStringLiteral("text"), ParamType::String,
                              QStringLiteral("the caption text; a new line makes a second line"),
                              true, {}, {}}},
                      ProjectUse::Modify, true},
        runCueAdd});
    registry.add({{QStringLiteral("subtitle.cue_set"),
                      QStringLiteral("Change a cue: its text, start (moves it, the length stays "
                                     "unless `end` or `duration` is given), end or whether it is "
                                     "enabled."),
                      {clip,
                          {QStringLiteral("start"), ParamType::Time,
                              QStringLiteral("new start frame or timecode"), false, {}, {}},
                          end, duration, text,
                          {QStringLiteral("enabled"), ParamType::Boolean,
                              QStringLiteral("show or hide the cue"), false, {}, {}}},
                      ProjectUse::Modify, true},
        runCueSet});
    registry.add({{QStringLiteral("subtitle.cue_delete"),
                      QStringLiteral("Delete a cue."), {clip}, ProjectUse::Modify, true},
        runCueDelete});
}

} // namespace kk::commands
