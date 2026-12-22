// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/timeline/VimTimelineHost.h"

#include "core/KeyframeOps.h"
#include "core/Project.h"
#include "core/SelectionModel.h"
#include "core/Timeline.h"
#include "core/TimelineData.h"
#include "ui/common/ActionRegistry.h"
#include "ui/common/AppContext.h"
#include "ui/common/TimecodeFormat.h"
#include "ui/timeline/TimelineController.h"
#include "ui/timeline/TimelineEditUtil.h"

#include <QAction>
#include <QClipboard>
#include <QGuiApplication>
#include <QUndoStack>

#include <algorithm>
#include <cmath>

namespace kk {

namespace ops = editops;

VimTimelineHost::VimTimelineHost(AppContext& ctx, TimelineController* controller)
    : m_ctx(ctx)
    , m_controller(controller)
{
    Project* project = ctx.project;
    // INSERT keeps one undo group open: whatever else touches the project ends the session
    // first, so that the group closes cleanly (spec 83.81).
    QObject::connect(project, &Project::aboutToSave, controller, [this] { interruptEdit(false); });
    QObject::connect(project, &Project::activeTimelineAboutToChange, controller,
        [this] { interruptEdit(false); });
    QObject::connect(project, &Project::editJoined, controller, [this] {
        if (m_edit.active && !m_ownChange)
            interruptEdit(false); // the mouse starts an edit: it gets its own undo step
    });
    QObject::connect(project, &Project::projectReset, controller, [this] { interruptEdit(true); });
    QObject::connect(controller->timeline(), &Timeline::changed, controller, [this] {
        if (m_edit.active && !m_ownChange)
            interruptEdit(false); // the mouse or a command edited the timeline
    });
}

void VimTimelineHost::interruptEdit(bool abandon)
{
    if (!m_edit.active)
        return;
    if (abandon) {
        // A new or loaded project already dropped the open edit.
        m_undoDepth = 0;
        m_edit.active = false;
    }
    if (editInterrupted)
        editInterrupted(); // the machine leaves INSERT and calls editEnd()
    else
        editEnd();
}

const TimelineData& VimTimelineHost::data() const
{
    return m_controller->timeline()->data();
}

bool VimTimelineHost::trigger(const QString& actionId)
{
    if (!m_ctx.actions || !m_ctx.actions->contains(actionId))
        return false;
    QAction* action = m_ctx.actions->action(actionId);
    if (!action->isEnabled())
        return false;
    action->trigger();
    return true;
}

int64_t VimTimelineHost::playhead() const
{
    return m_controller->timeline()->playhead();
}

void VimTimelineHost::setPlayhead(int64_t frame)
{
    m_controller->timeline()->setPlayhead(std::max<int64_t>(0, frame));
}

void VimTimelineHost::clearSelection()
{
    m_ctx.selection->clear();
}

void VimTimelineHost::openCommandLine()
{
    if (onCommandLine)
        onCommandLine();
}

void VimTimelineHost::openSearch()
{
    if (onSearch)
        onSearch();
}

void VimTimelineHost::runEx(const QString& line)
{
    if (onEx)
        onEx(line);
}

// ---- The timeline as a buffer ----

int VimTimelineHost::trackCount() const
{
    return int(data().videoTracks.size() + data().audioTracks.size());
}

TrackRef VimTimelineHost::trackAt(int index) const
{
    const int videos = int(data().videoTracks.size());
    index = std::clamp(index, 0, std::max(0, trackCount() - 1));
    if (index < videos)
        return {TrackType::Video, videos - 1 - index};
    return {TrackType::Audio, index - videos};
}

int VimTimelineHost::indexOf(TrackRef ref) const
{
    const int videos = int(data().videoTracks.size());
    if (ref.type == TrackType::Video)
        return videos - 1 - ref.index;
    if (ref.type == TrackType::Audio)
        return videos + ref.index;
    return -1;
}

int VimTimelineHost::cursorTrack() const
{
    const int count = trackCount();
    if (count == 0)
        return 0;
    if (m_cursorTrack < 0) {
        // Until the first j / k the cursor sits on the target video track.
        const int target = m_controller->targetVideoTrack();
        if (target >= 0)
            return std::clamp(indexOf({TrackType::Video, target}), 0, count - 1);
        return int(data().videoTracks.size()) < count ? int(data().videoTracks.size()) : 0;
    }
    return std::clamp(m_cursorTrack, 0, count - 1);
}

void VimTimelineHost::setCursorTrack(int index)
{
    if (trackCount() == 0)
        return;
    m_cursorTrack = std::clamp(index, 0, trackCount() - 1);
    const TrackRef ref = trackAt(m_cursorTrack);
    // The cursor track is where source edits go.
    m_controller->setTargetTrack(ref.type, ref.index);
    updateOverlay();
}

QVector<VimClipSpan> VimTimelineHost::clipSpans(int track) const
{
    QVector<VimClipSpan> spans;
    if (trackCount() == 0 || track < 0 || track >= trackCount())
        return spans;
    if (const TrackData* t = data().track(trackAt(track))) {
        spans.reserve(int(t->clips.size()));
        for (const ClipData& c : t->clips)
            spans.append({c.id, c.start, c.end()});
    }
    return spans;
}

QVector<quint64> VimTimelineHost::linkedClips(quint64 clipId) const
{
    return ops::linkedClips(data(), clipId);
}

QVector<int64_t> VimTimelineHost::markerFrames() const
{
    QVector<int64_t> frames;
    for (const Marker& m : data().markers)
        frames.append(m.frame);
    std::sort(frames.begin(), frames.end());
    return frames;
}

QVector<int64_t> VimTimelineHost::keyframeFrames() const
{
    // The clip under the cursor on the cursor track, else the selected clip.
    const ClipData* clip = nullptr;
    if (trackCount() > 0) {
        if (const TrackData* t = data().track(trackAt(cursorTrack())))
            clip = t->clipAt(playhead());
    }
    if (!clip && !m_ctx.selection->clips().isEmpty())
        clip = ops::clipById(data(), m_ctx.selection->clips().last());
    QVector<int64_t> frames;
    if (!clip)
        return frames;
    for (const int64_t local : keyframeops::allKeyFrames(*clip))
        frames.append(clip->start + local);
    return frames;
}

int64_t VimTimelineHost::timelineEnd() const
{
    int64_t end = 0;
    for (const TrackType type : {TrackType::Video, TrackType::Audio}) {
        for (const TrackData& t : data().tracks(type))
            end = std::max(end, t.end());
    }
    return end;
}

double VimTimelineHost::framesPerSecond() const
{
    const Rational fps = data().fps;
    return fps.den > 0 ? double(fps.num) / double(fps.den) : 25.0;
}

std::pair<int64_t, int64_t> VimTimelineHost::markedRange() const
{
    const TimelineData& d = data();
    if (d.markIn >= 0 && d.markOut > d.markIn)
        return {d.markIn, d.markOut};
    return {-1, -1};
}

bool VimTimelineHost::trackLocked(int track) const
{
    if (track < 0 || track >= trackCount())
        return false;
    const TrackData* t = data().track(trackAt(track));
    return t && t->locked;
}

QVector<quint64> VimTimelineHost::selectedClips() const
{
    return m_controller->effectiveSelection();
}

QString VimTimelineHost::clipName(quint64 id) const
{
    const ClipData* clip = ops::clipById(data(), id);
    return clip ? clip->name : QString();
}

// ---- INSERT: editing the clip under the cursor ----

namespace {

const ClipData* neighbourAt(const TrackData& t, int64_t frame, bool startsAt)
{
    for (const ClipData& c : t.clips) {
        if (startsAt ? c.start == frame : c.end() == frame)
            return &c;
    }
    return nullptr;
}

} // namespace

bool VimTimelineHost::editBegin(VimEditWhere where)
{
    if (m_edit.active || trackCount() == 0)
        return false;
    const int track = cursorTrack();
    const TrackData* t = data().track(trackAt(track));
    if (!t || t->locked || t->clips.empty())
        return false;
    const ClipData* clip = nullptr;
    bool tail = where == VimEditWhere::Tail || where == VimEditWhere::LineTail;
    if (where == VimEditWhere::LineHead)
        clip = &t->clips.front();
    else if (where == VimEditWhere::LineTail)
        clip = &t->clips.back();
    else
        clip = t->clipAt(playhead());
    if (!clip)
        return false;
    m_edit = {};
    m_edit.active = true;
    m_edit.clipId = clip->id;
    m_edit.tail = tail;
    m_edit.track = track;
    m_edit.startPlayhead = playhead();
    m_edit.position = tail ? clip->end() : clip->start;
    beginUndoGroup();
    followEdit();
    return true;
}

void VimTimelineHost::followEdit()
{
    setPlayhead(m_edit.position);
}

bool VimTimelineHost::kindFits(int kind) const
{
    if (kind != 1)
        return true;
    const ClipData* c = ops::clipById(data(), m_edit.clipId);
    const TrackData* t = data().track(trackAt(m_edit.track));
    if (!c || !t)
        return false;
    return m_edit.tail ? neighbourAt(*t, c->end(), true) != nullptr
                       : neighbourAt(*t, c->start, false) != nullptr;
}

int64_t VimTimelineHost::editMove(int64_t frames)
{
    if (!m_edit.active || frames == 0)
        return 0;
    int64_t applied = 0;
    const quint64 id = m_edit.clipId;
    const int kind = m_edit.kind;
    const bool tail = m_edit.tail;
    // Linked clips cut on the same frame go along, and a ripple takes the sync-locked tracks
    // with it: the same operations as the trim commands (spec 8.12, 8.18).
    const bool linked = m_controller->linkedSelection();
    const auto sameEdge = [&](const TimelineData& d, quint64 primary, bool head) {
        QVector<quint64> ids {primary};
        const ClipData* p = ops::clipById(d, primary);
        if (!p || !linked)
            return ids;
        const int64_t edge = head ? p->start : p->end();
        for (const quint64 other : ops::linkedClips(d, primary)) {
            const ClipData* o = ops::clipById(d, other);
            if (other != primary && o && (head ? o->start : o->end()) == edge)
                ids.append(other);
        }
        return ids;
    };
    m_ownChange = true;
    timelineedit::runEdit(m_ctx.project, QObject::tr("Vim edit"), [&](TimelineData& d) {
        const ClipData* c = ops::clipById(d, id);
        if (!c)
            return false;
        if (kind == 0) {
            applied = ops::rippleTrimSynced(d, sameEdge(d, id, !tail), !tail, frames);
        } else if (kind == 1) {
            const TrackData* t = d.track(trackAt(m_edit.track));
            const ClipData* other = t ? neighbourAt(*t, tail ? c->end() : c->start, tail) : nullptr;
            if (other) {
                const quint64 left = tail ? id : other->id;
                const quint64 right = tail ? other->id : id;
                applied = ops::rollEdit(d, left, right, frames);
                if (applied != 0 && linked) {
                    // Linked pairs cut at the same frame roll along.
                    for (const quint64 l : ops::linkedClips(d, left)) {
                        for (const quint64 r : ops::linkedClips(d, right)) {
                            const ClipData* lc = ops::clipById(d, l);
                            const ClipData* rc = ops::clipById(d, r);
                            if (l != left && r != right && lc && rc && lc->end() == rc->start)
                                ops::rollEdit(d, l, r, applied);
                        }
                    }
                }
            }
        } else {
            QVector<quint64> ids {id};
            if (linked)
                for (const quint64 other : ops::linkedClips(d, id))
                    if (other != id)
                        ids.append(other);
            for (int i = 0; i < ids.size(); ++i) {
                const int64_t want = i == 0 ? frames : applied;
                if (want == 0)
                    break;
                const int64_t got = kind == 2 ? -ops::slipClip(d, ids[i], -want)
                                              : ops::slideClip(d, ids[i], want);
                if (i == 0)
                    applied = got;
            }
        }
        return applied != 0;
    });
    if (applied == 0) {
        m_ownChange = false;
        return 0;
    }
    m_edit.applied += applied;
    m_edit.recKind = kind;
    m_edit.recFrames = m_edit.applied;
    // The position is the real edit point: a ripple keeps a head where it was, a roll or slide
    // moves it; a slip leaves it.
    if (kind != 2) {
        if (const ClipData* c = ops::clipById(data(), id))
            m_edit.position = tail ? c->end() : c->start;
    }
    m_ctx.project->timeline()->notifyChanged();
    m_ownChange = false;
    followEdit();
    return applied;
}

bool VimTimelineHost::editJump(VimEditJump jump)
{
    if (!m_edit.active)
        return false;
    if (jump == VimEditJump::NextPoint || jump == VimEditJump::PrevPoint) {
        if (m_edit.kind == 2)
            return false; // a slip does not move the edit point: there is nothing to jump to
        const bool forward = jump == VimEditJump::NextPoint;
        std::vector<int64_t> points;
        for (const TrackType type : {TrackType::Video, TrackType::Audio}) {
            for (const TrackData& t : data().tracks(type)) {
                for (const ClipData& c : t.clips) {
                    points.push_back(c.start);
                    points.push_back(c.end());
                }
            }
        }
        for (const Marker& m : data().markers)
            points.push_back(m.frame);
        std::sort(points.begin(), points.end());
        int64_t target = -1;
        if (forward) {
            const auto it = std::upper_bound(points.begin(), points.end(), m_edit.position);
            if (it != points.end())
                target = *it;
        } else {
            const auto it = std::lower_bound(points.begin(), points.end(), m_edit.position);
            if (it != points.begin())
                target = *std::prev(it);
        }
        return target >= 0 && editMove(target - m_edit.position) != 0;
    }
    const TrackData* t = data().track(trackAt(m_edit.track));
    if (!t)
        return false;
    const bool forward = jump == VimEditJump::NextEdit;
    for (size_t i = 0; i < t->clips.size(); ++i) {
        if (t->clips[i].id != m_edit.clipId)
            continue;
        const int64_t j = int64_t(i) + (forward ? 1 : -1);
        if (j < 0 || j >= int64_t(t->clips.size()))
            return false;
        const ClipData& c = t->clips[size_t(j)];
        m_edit.clipId = c.id;
        m_edit.applied = 0;
        m_edit.position = m_edit.tail ? c.end() : c.start;
        if (!kindFits(m_edit.kind))
            m_edit.kind = 0;
        followEdit();
        return true;
    }
    return false;
}

void VimTimelineHost::editCycle(bool forward)
{
    if (!m_edit.active)
        return;
    int kind = m_edit.kind;
    for (int i = 0; i < 4; ++i) {
        kind = (kind + (forward ? 1 : 3)) % 4;
        if (kindFits(kind))
            break;
    }
    if (kind != m_edit.kind) {
        m_edit.kind = kind;
        m_edit.applied = 0;
    }
}

void VimTimelineHost::editReturn()
{
    if (m_edit.active && m_edit.applied != 0)
        editMove(-m_edit.applied); // back to where this edit started
}

void VimTimelineHost::editPlay()
{
    if (m_edit.active)
        trigger(QStringLiteral("transport.play_around"));
}

QString VimTimelineHost::editStatus() const
{
    if (!m_edit.active)
        return {};
    static const char* names[] = {"ripple", "roll", "slip", "slide"};
    const QString amount = m_edit.applied > 0 ? QStringLiteral("+%1").arg(m_edit.applied)
                                              : QString::number(m_edit.applied);
    return QStringLiteral("%1 %2 %3")
        .arg(QLatin1String(names[m_edit.kind]),
            m_edit.tail ? QStringLiteral("tail") : QStringLiteral("head"), amount);
}

VimEditRecord VimTimelineHost::editEnd()
{
    VimEditRecord record;
    if (!m_edit.active)
        return record;
    record.valid = m_edit.recFrames != 0;
    record.tail = m_edit.tail;
    record.kind = m_edit.recKind;
    record.frames = m_edit.recFrames;
    m_edit.active = false;
    endUndoGroup();
    return record;
}

bool VimTimelineHost::editReplay(const VimEditRecord& record)
{
    if (!editBegin(record.tail ? VimEditWhere::Tail : VimEditWhere::Head))
        return false;
    m_edit.kind = kindFits(record.kind) ? record.kind : 0;
    const int64_t applied = editMove(record.frames);
    editEnd();
    return applied != 0;
}

bool VimTimelineHost::placeInGap(const QString& mediaId, int64_t mediaDurationUs)
{
    std::optional<Change> change = std::exchange(m_change, std::nullopt);
    QUndoStack* stack = m_ctx.project->undoStack();
    if (change && stack->index() != change->undoIndex + 1)
        change.reset(); // something else happened since the `c`
    const TrackRef ref = trackAt(change ? change->track : cursorTrack());
    const TrackData* t = data().track(ref);
    if (!t || t->locked)
        return false;
    // The gap on the cursor track: the hole of the `c`, else the gap around the playhead from
    // its start. The media is cut at the gap's end, so it never overwrites what follows.
    const int64_t at = change ? change->start : playhead();
    int64_t start = change ? at : 0;
    int64_t limit = -1;
    for (const ClipData& c : t->clips) {
        if (c.end() <= at) {
            if (!change)
                start = std::max(start, c.end());
        } else if (c.start > at && (limit < 0 || c.start < limit)) {
            limit = c.start;
        } else if (c.start <= at) {
            return false; // not a gap
        }
    }
    const double fps = data().fps.toDouble() > 0 ? data().fps.toDouble() : 25.0;
    int64_t outUs = mediaDurationUs > 0 ? mediaDurationUs : int64_t(5 * 1000000);
    if (limit >= 0)
        outUs = std::min(outUs, int64_t(double(limit - start) / fps * 1e6));
    if (outUs <= 0)
        return false;

    const bool video = ref.type == TrackType::Video;
    const int audio = video ? m_controller->targetAudioTrack() : ref.index;
    QVector<ops::PlacedClip> clips
        = m_controller->makeMediaClips(mediaId, 0, outUs, video ? ref.index : -1, audio);
    const auto onCursorTrack = [&ref](const ops::PlacedClip& p) { return p.track == ref; };
    if (std::none_of(clips.cbegin(), clips.cend(), onCursorTrack))
        return false;

    // One step: take the removal back and do it again together with the fill.
    if (change) {
        stack->undo();
        beginUndoGroup();
        VimOperation again = change->operation;
        again.reg = QLatin1Char('_');
        operate(again);
    }
    const int64_t frames = limit >= 0 ? std::min(clips.front().clip.duration, limit - start)
                                      : clips.front().clip.duration;
    // The sound goes only where its track is free.
    clips.removeIf([&](const ops::PlacedClip& p) {
        if (p.track == ref)
            return false;
        const TrackData* other = data().track(p.track);
        return other
            && (other->locked
                || std::any_of(other->clips.cbegin(), other->clips.cend(),
                    [&](const ClipData& c) { return c.start < start + frames && c.end() > start; }));
    });
    for (ops::PlacedClip& p : clips) {
        p.clip.start = start;
        p.clip.duration = frames;
    }
    QVector<quint64> ids;
    timelineedit::runEdit(m_ctx.project, QObject::tr("Vim command"), [&](TimelineData& d) {
        ops::ensureTracks(d, clips);
        ids = ops::overwriteClips(d, clips);
        if (ids.size() > 1)
            ops::linkClips(d, ids);
        return !ids.isEmpty();
    });
    if (change)
        endUndoGroup();
    if (ids.isEmpty())
        return false;
    m_ctx.selection->clear();
    m_controller->setPlayheadAfterEdit(start + frames);
    return true;
}

bool VimTimelineHost::openTrack(bool below)
{
    if (m_edit.active || trackCount() == 0)
        return false;
    const TrackRef ref = trackAt(cursorTrack());
    int index = ref.index;
    if (ref.type == TrackType::Video)
        index += below ? 0 : 1; // video tracks are numbered upwards, shown top to bottom
    else
        index += below ? 1 : 0;
    m_controller->addTrack(ref.type, index);
    const int shown = indexOf({ref.type, index});
    if (shown < 0)
        return false;
    setCursorTrack(shown);
    return true;
}

// ---- Operations ----

void VimTimelineHost::beginUndoGroup()
{
    ++m_undoDepth;
    m_ctx.project->beginEdit(QObject::tr("Vim command"));
}

void VimTimelineHost::endUndoGroup()
{
    if (m_undoDepth <= 0)
        return;
    --m_undoDepth;
    m_ctx.project->endEdit();
}

std::vector<TrackRef> VimTimelineHost::tracksOf(const VimRange& range) const
{
    std::vector<TrackRef> tracks;
    if (range.allTracks) {
        for (int i = 0; i < trackCount(); ++i) {
            const TrackRef ref = trackAt(i);
            if (const TrackData* t = data().track(ref); t && t->autoSelect)
                tracks.push_back(ref);
        }
    } else {
        const int first = std::min(range.trackFirst, range.trackLast);
        const int last = std::max(range.trackFirst, range.trackLast);
        for (int i = first; i <= last && i < trackCount(); ++i) {
            if (!trackLocked(i)) // a locked track neither changes nor pulls its partners along
                tracks.push_back(trackAt(i));
        }
        if (m_controller->linkedSelection())
            tracks = ops::tracksWithLinkedPartners(data(), tracks, range.start, range.end);
    }
    return tracks;
}

namespace {

/// Appends @p more after @p base (the `"A` registers): the clips of @p more follow the
/// duration of @p base on their own tracks.
ops::Clipboard appended(ops::Clipboard base, const ops::Clipboard& more)
{
    if (base.isEmpty())
        return more;
    for (ops::ClipboardClip c : more.clips) {
        c.clip.start += base.duration;
        base.clips.append(c);
    }
    base.duration += more.duration;
    return base;
}

} // namespace

void VimTimelineHost::store(QChar reg, const ops::Clipboard& board, VimOp op, bool large)
{
    if (board.isEmpty() || reg == QLatin1Char('_'))
        return; // the black hole
    // Neovim's rules (change.txt, "registers"): a-z set a register and A-Z append to it; no
    // register means the unnamed one. A yank without a register fills "0; a delete or change
    // fills "1 when it is large (several tracks or whole clips), shifting "1 .. "8 up one,
    // else the small delete register "-. "1 is filled even when a register was named; "- only
    // when none was. The unnamed register always holds the newest content.
    const bool letter = reg.isLetter() && reg.unicode() < 128;
    const bool direct = reg.isDigit() || reg == QLatin1Char('-');
    ops::Clipboard content = board;
    if (letter) {
        const QChar lower = reg.toLower();
        if (reg.isUpper())
            content = appended(m_registers.value(lower), board);
        m_registers.insert(lower, content);
    } else if (direct) {
        m_registers.insert(reg, board);
    }
    m_controller->setClipboard(content); // the unnamed register is the editor's clipboard
    if (op == VimOp::Yank) {
        if (!letter && !direct)
            m_registers.insert(QLatin1Char('0'), board);
        return;
    }
    if (large) {
        for (char c = '9'; c > '1'; --c) {
            const QChar from = QLatin1Char(char(c - 1));
            if (m_registers.contains(from))
                m_registers.insert(QLatin1Char(c), m_registers.value(from));
        }
        m_registers.insert(QLatin1Char('1'), board);
    } else if (!letter && !direct) {
        m_registers.insert(QLatin1Char('-'), board);
    }
}

ops::Clipboard VimTimelineHost::registerContent(QChar reg) const
{
    if (reg.isNull() || reg == QLatin1Char('"'))
        return m_controller->clipboard();
    return m_registers.value(reg.toLower());
}

bool VimTimelineHost::operate(const VimOperation& operation)
{
    const VimRange& range = operation.range;
    if (range.isEmpty())
        return false;
    Project* project = m_ctx.project;
    const bool yank = operation.op == VimOp::Yank;
    if (operation.op == VimOp::Change && operation.reg != QLatin1Char('_')) {
        // Where the hole will be; the picker's fill reads it (placeInGap).
        int64_t hole = range.start;
        if (range.kind == VimRange::Kind::Clips) {
            hole = INT64_MAX;
            for (const quint64 id : range.clips) {
                if (const ClipData* c = ops::clipById(data(), id))
                    hole = std::min(hole, c->start);
            }
        }
        m_change = Change {operation, project->undoStack()->index(), cursorTrack(), hole};
    }

    if (range.kind == VimRange::Kind::Clips) {
        // Clips on locked tracks are not touched, and do not pull their linked partners along.
        QVector<quint64> open;
        for (const quint64 id : range.clips) {
            const auto loc = ops::findClip(data(), id);
            if (loc && !data().track(loc->track)->locked)
                open.append(id);
        }
        if (open.isEmpty()) {
            showMessage(QObject::tr("The track is locked"));
            return false;
        }
        const QVector<quint64> ids = m_controller->withLinks(open);
        const ops::Clipboard board = ops::copyClips(data(), ids);
        if (board.isEmpty())
            return false;
        if (yank) {
            store(operation.reg, board, operation.op, true);
            return true;
        }
        const bool ripple = operation.op == VimOp::Delete;
        int64_t first = INT64_MAX;
        for (const quint64 id : ids) {
            if (const ClipData* c = ops::clipById(data(), id))
                first = std::min(first, c->start);
        }
        const bool changed
            = timelineedit::runEdit(project, QObject::tr("Vim command"), [&](TimelineData& d) {
                  return ripple ? ops::rippleDeleteClips(d, ids, ops::RippleScope::AllTracks) > 0
                                : ops::liftClips(d, ids) > 0;
              });
        if (!changed) {
            showMessage(QObject::tr("The track is locked"));
            return false;
        }
        store(operation.reg, board, operation.op, true);
        m_ctx.selection->clear();
        if (first != INT64_MAX)
            m_controller->setPlayheadAfterEdit(first);
        return true;
    }

    const std::vector<TrackRef> tracks = tracksOf(range);
    if (tracks.empty()) {
        showMessage(QObject::tr("The track is locked"));
        return false;
    }
    const ops::TrackFilter filter = ops::trackSetFilter(tracks);
    const ops::Clipboard board = ops::copyRange(data(), range.start, range.end, filter);
    // A change inside one track is a small delete (Vim: less than a line).
    const bool large = tracks.size() > 1;
    if (yank) {
        store(operation.reg, board, operation.op, large);
        return !board.isEmpty();
    }
    const bool ripple = operation.op == VimOp::Delete;
    const bool changed
        = timelineedit::runEdit(project, QObject::tr("Vim command"), [&](TimelineData& d) {
              // A ripple also moves every other unlocked sync-locked track (spec 97.16)
              return ripple ? ops::extractRangeSynced(d, range.start, range.end, filter)
                            : ops::liftRange(d, range.start, range.end, filter);
          });
    if (!changed) {
        showMessage(QObject::tr("The track is locked"));
        return false;
    }
    store(operation.reg, board, operation.op, large);
    m_controller->setPlayheadAfterEdit(range.start);
    return true;
}

bool VimTimelineHost::registerHasContent(QChar reg) const
{
    return !registerContent(reg).isEmpty();
}

bool VimTimelineHost::pasteRegister(QChar reg, int count, bool insert)
{
    const ops::Clipboard board = registerContent(reg);
    if (board.isEmpty() || count < 1)
        return false;
    // Pasting goes through the controller's own paste (it knows the playhead, the selection
    // and the focus rules): the register is put on the clipboard for the duration of it.
    const ops::Clipboard keep = m_controller->clipboard();
    m_controller->setClipboard(board);
    m_ctx.project->beginEdit(QObject::tr("Vim paste"));
    for (int i = 0; i < count; ++i) {
        if (insert)
            m_controller->pasteInsert();
        else
            m_controller->paste();
    }
    m_ctx.project->endEdit();
    m_controller->setClipboard(keep);
    return true;
}

void VimTimelineHost::showVisual(const VimVisual& visual)
{
    m_visual = visual;
    if (visual.kind == VimVisual::Kind::Line) {
        // V: the clips touched by the frames and tracks are selected, so they show as such.
        const int64_t lo = std::min(visual.anchor.frame, visual.cursor.frame);
        const int64_t hi = std::max(visual.anchor.frame, visual.cursor.frame) + 1;
        const int first = std::min(visual.anchor.track, visual.cursor.track);
        const int last = std::max(visual.anchor.track, visual.cursor.track);
        QVector<quint64> ids;
        for (int t = first; t <= last; ++t) {
            for (const VimClipSpan& c : clipSpans(t)) {
                if (c.start < hi && c.end > lo)
                    ids.append(c.id);
            }
        }
        m_ctx.selection->setClips(m_controller->videoClipCurrent(ids));
    }
    updateOverlay();
}

void VimTimelineHost::updateOverlay()
{
    TimelineController::VimOverlay overlay;
    if (m_cursorShown && trackCount() > 0) {
        overlay.cursor = true;
        overlay.cursorTrack = trackAt(cursorTrack());
    }
    if (m_cursorShown && m_visual.kind != VimVisual::Kind::None && trackCount() > 0) {
        overlay.visual = m_visual.kind == VimVisual::Kind::Char ? 1
            : m_visual.kind == VimVisual::Kind::Line            ? 2
                                                                : 3;
        overlay.frameFrom = std::min(m_visual.anchor.frame, m_visual.cursor.frame);
        overlay.frameTo = std::max(m_visual.anchor.frame, m_visual.cursor.frame);
        overlay.trackFrom = trackAt(m_visual.anchor.track);
        overlay.trackTo = trackAt(m_visual.cursor.track);
        if (m_visual.kind == VimVisual::Kind::Char)
            overlay.trackFrom = overlay.trackTo;
    }
    m_controller->setVimOverlay(overlay);
}

void VimTimelineHost::showCursor(bool on)
{
    m_cursorShown = on;
    if (!on)
        m_visual = {};
    updateOverlay();
}

bool VimTimelineHost::selectCursorClip()
{
    if (!m_ctx.selection->clips().isEmpty() || trackCount() == 0)
        return false;
    const TrackData* track = data().track(trackAt(cursorTrack()));
    const ClipData* clip = track ? track->clipAt(playhead()) : nullptr;
    if (!clip)
        return false;
    m_ctx.selection->setClips({clip->id});
    return true;
}

void VimTimelineHost::restoreSelection(bool selectedByCursor)
{
    if (selectedByCursor)
        m_ctx.selection->clear();
}

void VimTimelineHost::copyToClipboard(const QString& text)
{
    if (QClipboard* clipboard = QGuiApplication::clipboard())
        clipboard->setText(text);
}

QString VimTimelineHost::timecode(int64_t frame) const
{
    return timecode::formatRecord(frame, data());
}

void VimTimelineHost::showMessage(const QString& text)
{
    if (onMessage)
        onMessage(text);
}

bool VimTimelineHost::search(const QString& pattern, bool forward)
{
    m_pattern = pattern.trimmed();
    return !m_pattern.isEmpty() && searchStep(forward, 1);
}

bool VimTimelineHost::searchStep(bool forward, int count)
{
    if (m_pattern.isEmpty())
        return false;
    // Matches: marker names and the names of clips (at their first frame), in time order.
    QVector<int64_t> hits;
    for (const Marker& m : data().markers) {
        if (m.name.contains(m_pattern, Qt::CaseInsensitive))
            hits.append(m.frame);
    }
    for (const TrackType type : {TrackType::Video, TrackType::Audio}) {
        for (const TrackData& t : data().tracks(type)) {
            for (const ClipData& c : t.clips) {
                if (c.name.contains(m_pattern, Qt::CaseInsensitive))
                    hits.append(c.start);
            }
        }
    }
    std::sort(hits.begin(), hits.end());
    hits.erase(std::unique(hits.begin(), hits.end()), hits.end());
    if (hits.isEmpty())
        return false;
    int64_t at = playhead();
    for (int i = 0; i < std::max(1, count); ++i) {
        const auto it = forward ? std::upper_bound(hits.begin(), hits.end(), at)
                                : std::lower_bound(hits.begin(), hits.end(), at);
        if (forward) {
            at = it == hits.end() ? hits.first() : *it; // wraps round, as Vim does
        } else {
            at = it == hits.begin() ? hits.last() : *(it - 1);
        }
    }
    setPlayhead(at);
    const int index = int(std::lower_bound(hits.begin(), hits.end(), at) - hits.begin()) + 1;
    showMessage(QObject::tr("/%1  [%2/%3]").arg(m_pattern).arg(index).arg(hits.size()));
    return true;
}

} // namespace kk
