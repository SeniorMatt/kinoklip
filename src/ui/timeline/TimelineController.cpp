// SPDX-License-Identifier: GPL-3.0-or-later
// TimelineController implementation: one undoable edit per command, action wiring.
#include "ui/timeline/TimelineController.h"

#include "core/CompoundOps.h"
#include "core/EditBehaviour.h"
#include "core/EffectRegistry.h"
#include <QInputDialog>
#include <QProgressDialog>
#include "core/MediaPool.h"
#include "media/SceneDetect.h"
#include "core/Retime.h"
#include "core/OutputBlanking.h"
#include "core/Preferences.h"
#include "core/Project.h"
#include "core/SelectionModel.h"
#include "core/Subtitles.h"
#include "transcribe/WhisperModels.h"
#include "ui/dialogs/CreateSubtitlesDialog.h"
#include "core/Timeline.h"
#include "playback/PlaybackEngine.h"
#include "ui/common/ActionRegistry.h"
#include "ui/common/AppContext.h"
#include "ui/common/StandardActions.h"
#include "ui/effects/EffectActions.h"
#include "ui/timeline/ClipColorMenu.h"
#include "ui/timeline/TimelineEditUtil.h"

#include <QAction>
#include <QApplication>
#include <QSignalBlocker>
#include <QWidget>

#include <algorithm>
#include <cmath>
#include <limits>

namespace kk {

namespace ops = editops;

namespace {

using timelineedit::runEdit;

/// Increase / Decrease Clip Speed step, in percentage points (spec 29.17).
constexpr int kSpeedNudgePercent = 10;

/// Clips linked to @p clipId whose same edge (head or tail) sits on the same frame; they
/// trim along with it (spec 8.12). Includes @p clipId itself first.
QVector<quint64> sameEdgeLinks(const TimelineData& data, quint64 clipId, bool head, bool linked)
{
    QVector<quint64> ids {clipId};
    const ClipData* clip = ops::clipById(data, clipId);
    if (!clip || !linked)
        return ids;
    const int64_t edge = head ? clip->start : clip->end();
    for (quint64 id : ops::linkedClips(data, clipId)) {
        const ClipData* other = ops::clipById(data, id);
        if (id != clipId && other && (head ? other->start : other->end()) == edge)
            ids.append(id);
    }
    return ids;
}

} // namespace

QString TimelineController::targetBin() const
{
    if (prefs::importIntoMasterBin())
        return {};
    return m_binProvider ? m_binProvider() : QString();
}

TimelineController::~TimelineController()
{
    transitiontrim::clearPrompt(this);
}

void TimelineController::setHandlePrompt(HandlePrompt prompt)
{
    transitiontrim::setPrompt(this, std::move(prompt));
}

TimelineController::TimelineController(AppContext& ctx, QObject* parent)
    : QObject(parent)
    , m_ctx(ctx)
{
    if (m_ctx.selection)
        connect(m_ctx.selection, &SelectionModel::changed, this,
            &TimelineController::onClipSelectionChanged);
    // Selected ruler markers follow edits and undo, and belong to one timeline.
    if (m_ctx.project && m_ctx.selection) {
        SelectionModel* selection = m_ctx.selection;
        connect(m_ctx.project->timeline(), &Timeline::changed, this, [this, selection] {
            selection->syncMarkers(m_ctx.project->timeline()->data().markers);
        });
        connect(m_ctx.project, &Project::activeTimelineAboutToChange, selection,
            &SelectionModel::clearMarkers);
        connect(m_ctx.project, &Project::projectReset, selection, &SelectionModel::clearMarkers);
    }
}

void TimelineController::onClipSelectionChanged()
{
    // Clips and markers on one side, an edit point or a gap on the other (spec 7.6, 10.5).
    if (m_ctx.selection->clips().isEmpty() && m_ctx.selection->markers().isEmpty())
        return;
    if (m_selectedEdit.isEmpty() && !m_selectedGap)
        return;
    m_selectedEdit = {};
    m_moreEdits.clear();
    m_selectedGap.reset();
    emit stateChanged();
}

void TimelineController::setSelectedEdit(const EditPointSelection& edit)
{
    setSelectedEdits(edit.isEmpty() ? QVector<EditPointSelection> {}
                                    : QVector<EditPointSelection> {edit});
}

QVector<EditPointSelection> TimelineController::selectedEdits() const
{
    QVector<EditPointSelection> all;
    if (!m_selectedEdit.isEmpty()) {
        all.append(m_selectedEdit);
        all += m_moreEdits;
    }
    return all;
}

void TimelineController::setSelectedEdits(const QVector<EditPointSelection>& edits)
{
    QVector<EditPointSelection> list;
    for (const EditPointSelection& e : edits) {
        if (!e.isEmpty() && !list.contains(e))
            list.append(e);
    }
    if (!list.isEmpty()) {
        m_selectedGap.reset();
        m_ctx.selection->clear();
    }
    if (selectedEdits() == list)
        return;
    m_selectedEdit = list.isEmpty() ? EditPointSelection {} : list.first();
    m_moreEdits = list.size() > 1 ? list.mid(1) : QVector<EditPointSelection> {};
    emit stateChanged();
}

void TimelineController::toggleSelectedEdit(const EditPointSelection& edit)
{
    if (edit.isEmpty())
        return;
    QVector<EditPointSelection> all = selectedEdits();
    if (const int i = int(all.indexOf(edit)); i >= 0)
        all.removeAt(i);
    else
        all.append(edit);
    setSelectedEdits(all);
}

bool TimelineController::isEditSelected(const EditPointSelection& edit) const
{
    return selectedEdits().contains(edit);
}

void TimelineController::setSelectedGap(const std::optional<GapSelection>& gap)
{
    if (gap) {
        m_selectedEdit = {};
        m_moreEdits.clear();
        m_ctx.selection->clear();
    }
    if (m_selectedGap == gap)
        return;
    m_selectedGap = gap;
    emit stateChanged();
}

bool TimelineController::selectGapAt(TrackRef ref, int64_t frame)
{
    const auto gap = ops::gapAt(timeline()->data(), ref, frame);
    if (!gap) {
        setSelectedGap(std::nullopt);
        return false;
    }
    setSelectedGap(GapSelection {ref, gap->first, gap->second});
    return true;
}

Project* TimelineController::project() const
{
    return m_ctx.project;
}

Timeline* TimelineController::timeline() const
{
    return m_ctx.project->timeline();
}

// ---- Editor state ----

void TimelineController::setTool(TimelineTool tool)
{
    if (m_tool == tool)
        return;
    m_tool = tool;
    if (m_ctx.actions) {
        const char* id = tool == TimelineTool::Select ? "tool.select"
            : tool == TimelineTool::Trim              ? "tool.trim"
                                                      : "tool.blade";
        if (QAction* a = m_ctx.actions->action(QLatin1String(id)))
            a->setChecked(true);
    }
    emit stateChanged();
}

void TimelineController::setSnapping(bool on)
{
    if (m_snapping == on)
        return;
    m_snapping = on;
    if (m_ctx.actions)
        m_ctx.actions->action(QStringLiteral("timeline.snapping"))->setChecked(on);
    emit stateChanged();
}

void TimelineController::setLinkedSelection(bool on)
{
    if (m_linked == on)
        return;
    m_linked = on;
    if (m_ctx.actions)
        m_ctx.actions->action(QStringLiteral("timeline.linked_selection"))->setChecked(on);
    emit stateChanged();
}

void TimelineController::setTargetTrack(TrackType type, int index)
{
    if (type == TrackType::Subtitle)
        return; // subtitle tracks are not source destinations
    const int count = int(timeline()->data().tracks(type).size());
    if (index < 0 || index >= count)
        index = -1;
    int& target = type == TrackType::Video ? m_targetVideo : m_targetAudio;
    if (target == index)
        return;
    target = index;
    emit stateChanged();
}

void TimelineController::toggleTarget(TrackRef ref)
{
    if (ref.type == TrackType::Subtitle)
        return;
    const int current = ref.type == TrackType::Video ? m_targetVideo : m_targetAudio;
    setTargetTrack(ref.type, current == ref.index ? -1 : ref.index);
}

QVector<quint64> TimelineController::withLinks(const QVector<quint64>& ids) const
{
    return m_linked ? ops::withLinkedClips(timeline()->data(), ids) : ids;
}

QVector<quint64> TimelineController::videoClipCurrent(QVector<quint64> ids) const
{
    const TimelineData& data = timeline()->data();
    for (qsizetype i = ids.size() - 1; i >= 0; --i) {
        const auto loc = ops::findClip(data, ids[i]);
        if (loc && loc->track.type == TrackType::Video) {
            ids.append(ids.takeAt(i));
            break;
        }
    }
    return ids;
}

QVector<quint64> TimelineController::effectiveSelection() const
{
    return withLinks(m_ctx.selection->clips());
}

// ---- Clip factories ----

int64_t TimelineController::defaultStillFrames(Rational fps)
{
    return EditBehaviour::frames(EditBehaviour::fromSettings().stillSeconds, fps);
}

QVector<ops::PlacedClip> TimelineController::makeMediaClips(
    const QString& mediaId, int64_t inUs, int64_t outUs, int videoTrack, int audioTrack) const
{
    const MediaItem* item = project()->mediaPool()->item(mediaId);
    if (!item)
        return {};
    return makeMediaClips(*item, inUs, outUs, videoTrack, audioTrack);
}

QVector<ops::PlacedClip> TimelineController::makeMediaClips(
    const MediaItem& item, int64_t inUs, int64_t outUs, int videoTrack, int audioTrack) const
{
    const TimelineData& data = timeline()->data();
    if (item.isTimeline())
        return makeNestedClips(item, inUs, outUs, videoTrack, audioTrack);
    const QString& mediaId = item.id;
    const media::MediaInfo& info = item.info;
    // A subclip never reaches past its limits.
    inUs = std::max(item.startUs(), inUs);
    if (item.isSubclip()) {
        inUs = std::min(inUs, item.endUs() - 1);
        outUs = outUs > inUs ? std::min(outUs, item.endUs()) : item.endUs();
    }
    const int64_t remainingUs = item.endUs() - inUs;
    int64_t frames = remainingUs > 0 ? usToFrames(remainingUs, data.fps) : 0;
    if (outUs > inUs) {
        // A marked range covers every timeline frame that starts inside it, so the Out frame
        // is shown even when the source runs at another rate: 25 fps In 1:00 / Out 7:00 (6.04
        // s) is 145 frames at 24 fps, not 144 (spec 35.28). Never longer than the media.
        const int64_t marked = std::max<int64_t>(1, usToFramesCeil(outUs - inUs, data.fps));
        frames = item.endUs() > 0 && frames > 0 ? std::min(marked, frames) : marked;
    }
    if (info.isStillImage || frames < 1)
        frames = defaultStillFrames(data.fps);

    // A video frame rate override (Clip Attributes) plays the file at a different speed: the
    // clip runs 1 / scale times as long (spec 89.17).
    const double rateScale
        = info.isStillImage ? 1.0 : frameRateScale(item.attributes, info.frameRate);

    ClipData base;
    base.kind = ClipKind::Media;
    base.mediaId = mediaId;
    base.name = item.name;
    base.duration = frames;
    if (rateScale != 1.0 && rateScale > 0.0) {
        base.speed = rateScale;
        base.duration = std::max<int64_t>(1, int64_t(std::llround(double(frames) / rateScale)));
    }
    base.sourceInUs = info.isStillImage ? 0 : inUs;
    base.sourceDurationUs = info.isStillImage ? 0 : item.endUs();
    base.sourceStartUs = item.startUs();

    QVector<ops::PlacedClip> clips;
    const bool video
        = info.hasVideo && videoTrack >= 0 && videoTrack < int(data.videoTracks.size());
    const bool audio = info.hasAudio && !info.isStillImage && audioTrack >= 0
        && audioTrack < int(data.audioTracks.size());
    if (video)
        clips.append({TrackRef {TrackType::Video, videoTrack}, base});
    if (audio) {
        // A file with several audio tracks (OBS: game, mic, Discord): one audio clip per used
        // track, on consecutive audio tracks from the target; the callers create the missing
        // tracks (editops::ensureTracks). A single-stream file keeps audioStream -1.
        const int available = info.audioTrackCount();
        QVector<int> used;
        for (int t = 0; t < available; ++t) {
            if (audioTrackUsed(item.attributes, t))
                used.append(t);
        }
        if (used.isEmpty()) // a mask that names no track of this file: all of them
            for (int t = 0; t < available; ++t)
                used.append(t);
        if (available <= 1) {
            clips.append({TrackRef {TrackType::Audio, audioTrack}, base});
        } else {
            for (int k = 0; k < used.size(); ++k) {
                ClipData c = base;
                c.audioStream = used[k];
                clips.append({TrackRef {TrackType::Audio, audioTrack + k}, c});
            }
        }
    }
    return clips;
}

QVector<ops::PlacedClip> TimelineController::makeNestedClips(
    const MediaItem& item, int64_t inUs, int64_t outUs, int videoTrack, int audioTrack) const
{
    // A timeline / compound clip from the media pool (spec 26.x): one Nested clip per track
    // type the timeline has content of, linked. A timeline can never contain itself.
    const auto nested = project()->timelineData(item.timelineUid);
    if (!nested || !project()->canNest(item.timelineUid, project()->activeTimelineUid()))
        return {};
    const TimelineData& data = timeline()->data();
    ClipData base = compound::makeNestedClip(*nested, item.id);
    base.name = item.name;
    if (nested->multicam)
        base.multicamAngle = 0; // a multicam clip starts on angle 1 (switch / cut later)
    const int64_t lengthUs = compound::nestedDurationUs(*nested);
    inUs = std::clamp<int64_t>(inUs, 0, lengthUs);
    const int64_t endUs = outUs > inUs ? std::min(outUs, lengthUs) : lengthUs;
    base.sourceInUs = inUs;
    base.duration = std::max<int64_t>(1, usToFrames(endUs - inUs, data.fps));
    QVector<ops::PlacedClip> clips;
    if (item.info.hasVideo && videoTrack >= 0 && videoTrack < int(data.videoTracks.size()))
        clips.append({TrackRef {TrackType::Video, videoTrack}, base});
    if (item.info.hasAudio && audioTrack >= 0 && audioTrack < int(data.audioTracks.size()))
        clips.append({TrackRef {TrackType::Audio, audioTrack}, base});
    return clips;
}

std::optional<ClipData> TimelineController::makeGeneratorClip(const QString& effectId, Rational fps)
{
    return effectactions::makeGeneratorClip(effectId, fps);
}

// ---- Source edits ----

QString TimelineController::sourceEditLabel(SourceEditMode mode)
{
    switch (mode) {
    case SourceEditMode::Insert:
        return tr("Insert Clip");
    case SourceEditMode::Overwrite:
        return tr("Overwrite Clip");
    case SourceEditMode::PlaceOnTop:
        return tr("Place on Top");
    case SourceEditMode::Replace:
        return tr("Replace Clip");
    case SourceEditMode::FitToFill:
        return tr("Fit to Fill");
    case SourceEditMode::AppendAtEnd:
        return tr("Append at End");
    case SourceEditMode::RippleOverwrite:
        return tr("Ripple Overwrite");
    }
    return {};
}

QVector<quint64> TimelineController::insertSource(const QString& mediaId, int64_t inUs,
    int64_t outUs, SourceEditMode mode, int64_t replaceAlignUs)
{
    const QString label = sourceEditLabel(mode);
    const EditBehaviour behaviour = EditBehaviour::fromSettings();
    const TimelineData& before = timeline()->data();
    const int64_t playhead = timeline()->playhead();
    const bool marksUsed = behaviour.threePointEditing;
    const int64_t tlIn = marksUsed ? before.markIn : -1;
    const int64_t tlOut
        = marksUsed && before.markOut > std::max<int64_t>(tlIn, 0) ? before.markOut : -1;

    // Destination (spec 4.2-4.9). `at` = first frame; `fixedFrames` > 0 forces the length.
    int64_t at = playhead;
    int64_t fixedFrames = 0;
    bool backtime = false; // only an out mark: the clip ends at it
    double speed = 1.0;
    // Ripple overwrite (spec 4.11): the range that is replaced.
    int64_t replaceStart = 0;
    int64_t replaceEnd = 0;
    switch (mode) {
    case SourceEditMode::RippleOverwrite: {
        // The timeline in..out range, else the clip under the playhead (target video track
        // first); the source keeps its own length and the timeline ripples by the difference.
        if (tlIn >= 0 && tlOut > tlIn) {
            replaceStart = tlIn;
            replaceEnd = tlOut;
        } else {
            const ClipData* target = nullptr;
            if (const TrackData* t = before.track(TrackRef {TrackType::Video, m_targetVideo}))
                target = t->clipAt(playhead);
            if (!target)
                target = ops::clipUnderFrame(before, playhead, ops::autoSelectTracks());
            if (!target)
                return {};
            replaceStart = target->start;
            replaceEnd = target->end();
        }
        at = replaceStart;
        break;
    }
    case SourceEditMode::Replace: {
        // The clip under the playhead on the target video track (else any auto-select track)
        // keeps its place and length; the source fills it from its in point.
        const ClipData* target = nullptr;
        if (const TrackData* t = before.track(TrackRef {TrackType::Video, m_targetVideo}))
            target = t->clipAt(playhead);
        if (!target)
            target = ops::clipUnderFrame(before, playhead, ops::autoSelectTracks());
        if (!target)
            return {};
        at = target->start;
        fixedFrames = target->duration;
        // No source in mark: the source playhead frame lines up with the timeline playhead.
        if (replaceAlignUs >= 0)
            inUs = std::max<int64_t>(
                0, replaceAlignUs - framesToUs(playhead - target->start, before.fps));
        break;
    }
    case SourceEditMode::AppendAtEnd:
        at = before.duration();
        break;
    case SourceEditMode::FitToFill:
        if (tlIn < 0 || tlOut < 0 || outUs <= inUs)
            return {}; // needs both timeline marks and a marked source range
        at = tlIn;
        fixedFrames = tlOut - tlIn;
        speed = double(outUs - inUs) / double(framesToUs(fixedFrames, before.fps));
        break;
    default:
        if (tlIn >= 0) {
            at = tlIn;
            if (tlOut > tlIn)
                fixedFrames = tlOut - tlIn; // timeline range wins over the source out
        } else if (tlOut > 0) {
            backtime = true;
        }
        break;
    }

    QVector<quint64> ids;
    int64_t end = 0;
    runEdit(project(), label, [&](TimelineData& data) {
        // With a forced length the source runs to its end and is cut to the range below.
        QVector<ops::PlacedClip> clips = makeMediaClips(mediaId, inUs,
            fixedFrames > 0 && mode != SourceEditMode::FitToFill ? 0 : outUs, m_targetVideo,
            m_targetAudio);
        if (clips.isEmpty())
            return false;
        ops::ensureTracks(data, clips);
        int64_t frames = clips.front().clip.duration;
        if (mode == SourceEditMode::FitToFill)
            frames = fixedFrames;
        else if (fixedFrames > 0)
            frames = std::min(frames, fixedFrames); // not enough media: shorter clip
        if (clips.front().clip.sourceDurationUs == 0 && fixedFrames > 0)
            frames = fixedFrames; // stills fill any range
        int64_t start = at;
        if (backtime)
            start = std::max<int64_t>(0, tlOut - frames);
        for (ops::PlacedClip& p : clips) {
            p.clip.start = start;
            p.clip.duration = frames;
            p.clip.speed = speed;
        }
        end = start + frames;
        switch (mode) {
        case SourceEditMode::Insert:
            ids = ops::insertClips(data, clips, ops::RippleScope::AllTracks);
            break;
        case SourceEditMode::Overwrite:
        case SourceEditMode::Replace:
        case SourceEditMode::FitToFill:
        case SourceEditMode::AppendAtEnd:
            ids = ops::overwriteClips(data, clips);
            break;
        case SourceEditMode::PlaceOnTop:
            ids = ops::placeOnTop(data, clips);
            break;
        case SourceEditMode::RippleOverwrite:
            ids = ops::rippleOverwriteClips(data, clips, replaceStart, replaceEnd);
            break;
        }
        if (ids.size() > 1)
            ops::linkClips(data, ids); // video + audio of one source stay in sync
        return !ids.isEmpty();
    });
    if (!ids.isEmpty()) {
        m_ctx.selection->setClips(videoClipCurrent(ids));
        setPlayheadAfterEdit(end);
    }
    return ids;
}

void TimelineController::sourceEdit(SourceEditMode mode)
{
    if (m_sourceEditHandler && m_sourceEditHandler(mode))
        return;
    if (!m_sourceProvider)
        return;
    if (const auto source = m_sourceProvider())
        insertSource(source->mediaId, source->inUs, source->outUs, mode, source->playheadUs);
}

// ---- Commands ----

void TimelineController::splitAtPlayhead()
{
    const int64_t frame = timeline()->playhead();
    const QVector<quint64> selected = effectiveSelection();
    runEdit(project(), tr("Split Clip"), [&](TimelineData& data) {
        // With a selection only the selected clips are cut, otherwise every track whose auto
        // track selector is on (spec 9.2).
        if (!selected.isEmpty())
            return !ops::splitClips(data, selected, frame).isEmpty();
        return !ops::splitAt(data, frame, ops::autoSelectTracks()).isEmpty();
    });
}

int TimelineController::splitAtSceneCuts(const QVector<quint64>& clipIds, double threshold,
    const std::function<bool()>& stop, const std::function<void(double)>& progress)
{
    const TimelineData& view = timeline()->data();
    // The cut frames per clip, found before the edit (the search reads the media files).
    struct Found
    {
        quint64 id;
        QVector<int64_t> frames;
    };
    QVector<Found> found;
    for (const quint64 id : clipIds) {
        const ClipData* c = ops::clipById(view, id);
        const auto loc = ops::findClip(view, id);
        if (!c || !loc || loc->track.type != TrackType::Video || c->kind != ClipKind::Media
            || retime::hasCurve(*c) || !(c->speed > 0.0))
            continue; // reverse, freeze and retimed clips are not searched
        const MediaItem* item = project()->mediaPool()->item(c->mediaId);
        if (!item || item->isTimeline())
            continue;
        const double usPerFrame = 1e6 * view.fps.den / view.fps.num;
        const int64_t inUs = c->sourceInUs;
        const int64_t outUs = inUs + int64_t(double(c->duration) * usPerFrame * c->speed);
        Found f {id, {}};
        for (const int64_t us : media::scenedetect::detectCuts(
                 item->path, inUs, outUs, threshold, stop, progress)) {
            const int64_t frame
                = c->start + int64_t(std::llround(double(us - inUs) / (usPerFrame * c->speed)));
            if (frame > c->start && frame < c->start + c->duration)
                f.frames << frame;
        }
        if (!f.frames.isEmpty())
            found << f;
    }
    if (stop && stop())
        return 0; // Cancel: a half searched timeline is left as it was (spec 380.12)
    int cuts = 0;
    runEdit(project(), tr("Detect Scene Cuts"), [&](TimelineData& data) {
        for (Found& f : found) {
            // From the end: the clip keeps its id as the first part, so every cut finds it.
            std::sort(f.frames.begin(), f.frames.end(), std::greater<int64_t>());
            for (const int64_t frame : std::as_const(f.frames)) {
                if (!ops::splitClips(data, {f.id}, frame).isEmpty())
                    ++cuts;
            }
        }
        return cuts > 0;
    });
    return cuts;
}

int TimelineController::detectSceneCuts()
{
    QVector<quint64> ids = effectiveSelection();
    if (ids.isEmpty()) {
        for (const TrackData& t : timeline()->data().videoTracks)
            for (const ClipData& c : t.clips)
                ids << c.id;
    }
    QWidget* parent = QApplication::activeWindow();
    bool ok = false;
    const double threshold = QInputDialog::getDouble(parent, tr("Detect Scene Cuts"),
        tr("Sensitivity (a lower number finds more cuts):"), media::scenedetect::kDefaultThreshold,
        0.05, 0.95, 2, &ok, Qt::WindowFlags(), 0.05);
    if (!ok)
        return 0;
    QProgressDialog progress(tr("Looking for scene cuts…"), tr("Cancel"), 0, 100, parent);
    progress.setWindowModality(Qt::WindowModal);
    progress.setMinimumDuration(500);
    const int cuts = splitAtSceneCuts(
        ids, threshold,
        [&] {
            QCoreApplication::processEvents();
            return progress.wasCanceled();
        },
        [&](double p) { progress.setValue(int(p * 100)); });
    progress.close();
    if (cuts == 0 && !progress.wasCanceled())
        emit editRefused(tr("No scene cuts found"));
    return cuts;
}

bool TimelineController::createSubtitlesFromAudio()
{
    CreateSubtitlesDialog dialog(project(), QApplication::activeWindow());
    if (dialog.exec() != QDialog::Accepted)
        return false;
    if (dialog.firstCaptionId())
        m_ctx.selection->selectClip(dialog.firstCaptionId());
    emit stateChanged();
    return true;
}

void TimelineController::closeGapAt(TrackRef ref, int64_t frame)
{
    bool brokeSync = false;
    runEdit(project(), tr("Close Gap"), [&](TimelineData& data) {
        return ops::closeGap(data, ref, frame, ops::RippleScope::AllTracks, &brokeSync) > 0;
    });
    if (brokeSync)
        emit editRefused(tr("Close Gap would break sync with linked clips"));
}

bool TimelineController::canCloseGapAt(TrackRef ref, int64_t frame) const
{
    return ops::canCloseGap(timeline()->data(), ref, frame, ops::RippleScope::AllTracks);
}

void TimelineController::selectAll()
{
    QVector<quint64> ids;
    const TimelineData& data = timeline()->data();
    for (const auto* list : {&data.videoTracks, &data.audioTracks}) {
        for (const TrackData& t : *list) {
            for (const ClipData& c : t.clips)
                ids.append(c.id);
        }
    }
    m_ctx.selection->setClips(videoClipCurrent(ids));
}

void TimelineController::deselectAll()
{
    m_ctx.selection->clear();
}

void TimelineController::nudge(int64_t frames)
{
    if (!m_selectedEdit.isEmpty()) {
        trimSelectedEdit(frames);
        return;
    }
    const QVector<quint64> ids = effectiveSelection();
    if (ids.isEmpty())
        return;
    if (m_tool == TimelineTool::Trim) {
        // Trim tool: the keys slip the selected clips, or slide them after a click in the name
        // band, like the drags there (spec 8.20).
        const bool slide = slideSelected();
        runEdit(project(), slide ? tr("Slide Clip") : tr("Slip Clip"),
            [&](TimelineData& data) { return applyBodyTrim(data, ids, frames, slide) != 0; });
        return;
    }
    runEdit(project(), tr("Nudge Clip"),
        [&](TimelineData& data) { return ops::moveClips(data, ids, frames, 0); });
}

bool TimelineController::slideSelected() const
{
    return m_slideClip && m_ctx.selection->isSelected(m_slideClip);
}

int64_t TimelineController::applyBodyTrim(
    TimelineData& data, const QVector<quint64>& ids, int64_t frames, bool slide)
{
    int64_t applied = 0;
    for (int i = 0; i < ids.size(); ++i) {
        const int64_t want = i == 0 ? frames : applied;
        if (want == 0)
            break;
        // A slip to the right reveals earlier material (the drag's direction, spec 8.6).
        const int64_t got
            = slide ? ops::slideClip(data, ids[i], want) : -ops::slipClip(data, ids[i], -want);
        if (i == 0)
            applied = got;
    }
    return applied;
}

int64_t TimelineController::applyEditTrim(
    TimelineData& data, const EditPointSelection& edit, int64_t frames, bool ripple) const
{
    if (edit.isEmpty() || frames == 0)
        return 0;
    if (edit.tailClip && edit.headClip) {
        const int64_t applied = ops::rollEdit(data, edit.tailClip, edit.headClip, frames);
        if (applied != 0 && m_linked) {
            // Linked pairs cut at the same frame roll along (spec 8.12).
            const QVector<quint64> lefts = ops::linkedClips(data, edit.tailClip);
            const QVector<quint64> rights = ops::linkedClips(data, edit.headClip);
            for (quint64 l : lefts) {
                if (l == edit.tailClip)
                    continue;
                const ClipData* lc = ops::clipById(data, l);
                for (quint64 r : rights) {
                    const ClipData* rc = ops::clipById(data, r);
                    // rollEdit() itself rejects pairs that do not touch on one track.
                    if (r != edit.headClip && lc && rc && lc->end() == rc->start)
                        ops::rollEdit(data, l, r, applied);
                }
            }
        }
        return applied;
    }
    const bool head = edit.headClip != 0;
    const quint64 primary = head ? edit.headClip : edit.tailClip;
    const QVector<quint64> ids = sameEdgeLinks(data, primary, head, m_linked);
    if (ripple) // the other sync-locked tracks follow (spec 8.18)
        return ops::rippleTrimSynced(data, ids, head, frames);
    const int64_t applied = head ? ops::trimHead(data, primary, frames, ripple)
                                 : ops::trimTail(data, primary, frames, ripple);
    for (int i = 1; i < ids.size(); ++i) {
        if (head)
            ops::trimHead(data, ids[i], applied, ripple);
        else
            ops::trimTail(data, ids[i], applied, ripple);
    }
    return applied;
}

editops::MultiTrim TimelineController::trimPlan(
    const TimelineData& data, const EditPointSelection& primary) const
{
    QVector<EditPointSelection> edits = selectedEdits();
    if (const int i = int(edits.indexOf(primary)); i > 0)
        edits.move(i, 0);
    ops::MultiTrim plan;
    QSet<std::pair<quint64, bool>> used;
    QSet<quint64> usedLeft;
    for (const EditPointSelection& e : std::as_const(edits)) {
        if (e.tailClip && e.headClip) {
            if (usedLeft.contains(e.tailClip))
                continue;
            ops::RollGroup g;
            g.pairs.append({e.tailClip, e.headClip});
            if (m_linked) {
                // Linked pairs cut at the same frame roll along (spec 8.12).
                const QVector<quint64> rights = ops::linkedClips(data, e.headClip);
                for (quint64 l : ops::linkedClips(data, e.tailClip)) {
                    const ClipData* lc = ops::clipById(data, l);
                    for (quint64 r : rights) {
                        const ClipData* rc = ops::clipById(data, r);
                        if (l != e.tailClip && r != e.headClip && lc && rc && lc->end() == rc->start)
                            g.pairs.append({l, r});
                    }
                }
            }
            for (const auto& [l, r] : std::as_const(g.pairs))
                usedLeft.insert(l);
            plan.rolls.append(g);
            continue;
        }
        const bool head = e.headClip != 0;
        const quint64 primaryId = head ? e.headClip : e.tailClip;
        ops::TrimGroup g;
        for (quint64 id : sameEdgeLinks(data, primaryId, head, m_linked)) {
            if (!used.contains({id, head})) {
                used.insert({id, head});
                g.edges.append({id, head});
            }
        }
        if (!g.edges.isEmpty() && g.edges.first().clipId == primaryId)
            plan.trims.append(g);
    }
    return plan;
}

int64_t TimelineController::applySelectedEditsTrim(
    TimelineData& data, int64_t frames, bool ripple, ops::TrimShare share) const
{
    if (m_moreEdits.isEmpty())
        return applyEditTrim(data, m_selectedEdit, frames, ripple);
    return ops::multiTrimTogether(data, trimPlan(data), frames, ripple, share);
}

int64_t TimelineController::trimSelectedEdit(int64_t frames)
{
    const EditPointSelection edit = m_selectedEdit;
    if (edit.isEmpty() || frames == 0)
        return 0;
    const bool ripple = m_tool == TimelineTool::Trim;
    const bool roll = edit.tailClip && edit.headClip;
    int64_t applied = 0;
    const bool several = !m_moreEdits.isEmpty();
    runEdit(project(),
        several  ? (ripple ? tr("Ripple Trim Edits") : tr("Trim Edits"))
            : roll   ? tr("Roll Edit")
            : ripple ? tr("Ripple Trim")
                     : tr("Trim Clip"),
        [&](TimelineData& data) {
            applied = applySelectedEditsTrim(data, frames, ripple);
            return applied != 0;
        });
    return applied;
}

void TimelineController::extendEditToPlayhead()
{
    const TimelineData& d = timeline()->data();
    if (!m_moreEdits.isEmpty()) {
        // Every selected edit point goes to the playhead on its own (spec 104.6).
        const ops::MultiTrim plan = trimPlan(d);
        const int64_t playhead = timeline()->playhead();
        QVector<int64_t> trims;
        QVector<int64_t> rolls;
        for (const ops::TrimGroup& g : plan.trims) {
            const ClipData* c = ops::clipById(d, g.edges.first().clipId);
            trims.append(c ? playhead - (g.edges.first().head ? c->start : c->end()) : 0);
        }
        for (const ops::RollGroup& g : plan.rolls) {
            const ClipData* c = ops::clipById(d, g.pairs.first().first);
            rolls.append(c ? playhead - c->end() : 0);
        }
        const bool ripple = m_tool == TimelineTool::Trim;
        runEdit(project(), ripple ? tr("Ripple Trim Edits") : tr("Trim Edits"),
            [&](TimelineData& data) {
                bool any = false;
                for (const int64_t a : ops::applyMultiTrim(data, plan, trims, rolls, ripple))
                    any |= a != 0;
                return any;
            });
        return;
    }
    const ClipData* clip = ops::clipById(
        d, m_selectedEdit.headClip ? m_selectedEdit.headClip : m_selectedEdit.tailClip);
    if (!clip)
        return;
    const int64_t edge = m_selectedEdit.headClip ? clip->start : clip->end();
    trimSelectedEdit(timeline()->playhead() - edge);
}

void TimelineController::cycleEditPoint()
{
    const TimelineData& d = timeline()->data();
    QVector<EditPointSelection> next;
    for (const EditPointSelection& e : selectedEdits()) {
        // The clips on both sides of the cut, if they touch.
        quint64 left = e.tailClip;
        quint64 right = e.headClip;
        const auto loc = ops::findClip(d, left ? left : right);
        if (!loc) {
            next.append(e);
            continue;
        }
        const auto& clips = d.track(loc->track)->clips;
        const size_t i = size_t(loc->clipIndex);
        if (!right && i + 1 < clips.size() && clips[i + 1].start == clips[i].end())
            right = clips[i + 1].id;
        if (!left && i > 0 && clips[i - 1].end() == clips[i].start)
            left = clips[i - 1].id;
        if (!left || !right) {
            next.append(e); // a free edge has only one side
            continue;
        }
        // tail -> roll -> head -> tail
        if (e.tailClip && !e.headClip)
            next.append({left, right});
        else if (e.tailClip && e.headClip)
            next.append({0, right});
        else
            next.append({left, 0});
    }
    setSelectedEdits(next);
}

void TimelineController::soloAutoSelect(TrackRef ref)
{
    runEdit(project(), tr("Auto Track Selector"), [&](TimelineData& data) {
        auto& list = data.tracks(ref.type);
        if (ref.index < 0 || ref.index >= int(list.size()))
            return false;
        bool changed = false;
        for (size_t i = 0; i < list.size(); ++i) {
            const bool on = int(i) == ref.index;
            changed |= list[i].autoSelect != on;
            list[i].autoSelect = on;
        }
        return changed;
    });
}

void TimelineController::trimToPlayhead(bool head, bool ripple)
{
    const int64_t f = timeline()->playhead();
    const TimelineData& d = timeline()->data();
    // Clips strictly around the playhead: from the selection, else on auto-select tracks.
    QVector<quint64> ids;
    auto around = [f](const ClipData& c) { return f > c.start && f < c.end(); };
    for (quint64 id : effectiveSelection()) {
        if (const ClipData* c = ops::clipById(d, id); c && around(*c))
            ids.append(id);
    }
    if (m_ctx.selection->clips().isEmpty()) {
        const ops::TrackFilter accept = ops::autoSelectTracks();
        for (const TrackType type : {TrackType::Video, TrackType::Audio}) {
            const auto& list = d.tracks(type);
            for (size_t i = 0; i < list.size(); ++i) {
                if (!accept(TrackRef {type, int(i)}, list[i]))
                    continue;
                if (const ClipData* c = list[i].clipAt(f); c && around(*c))
                    ids.append(c->id);
            }
        }
    }
    if (ids.isEmpty())
        return;
    int64_t newPlayhead = f;
    const bool changed = runEdit(project(),
        ripple ? (head ? tr("Ripple Trim Start") : tr("Ripple Trim End"))
               : (head ? tr("Trim Start") : tr("Trim End")),
        [&](TimelineData& data) {
            bool any = false;
            // Ripple: the other sync-locked tracks follow the change of the first clip that
            // actually changed (a locked first clip does not trim; spec 8.18, 97).
            int64_t syncPoint = -1;
            int64_t syncShift = 0;
            for (quint64 id : ids) {
                const ClipData* c = ops::clipById(data, id);
                if (!c)
                    continue;
                const bool driver = syncPoint < 0;
                if (head) {
                    // The playhead frame becomes the first frame of the clip.
                    const int64_t start = c->start;
                    const int64_t got = ops::trimHead(data, id, f - start, ripple);
                    any |= got != 0;
                    if (driver && got != 0) {
                        syncShift = -got;
                        syncPoint = got > 0 ? start + got : start; // spec 97.4
                        // The same picture is now at the clip's old start. Only that clip
                        // decides: a clip on another track starts elsewhere (spec 8.10).
                        if (ripple)
                            newPlayhead = start;
                    }
                } else {
                    // The playhead frame is the first frame removed.
                    const int64_t end = c->end();
                    const int64_t got = ops::trimTail(data, id, f - end, ripple);
                    any |= got != 0;
                    if (driver && got != 0) {
                        syncShift = got;
                        syncPoint = end;
                    }
                }
            }
            if (ripple && syncPoint >= 0)
                ops::rippleSyncApply(data, ids, syncPoint, syncShift);
            return any;
        });
    if (changed && newPlayhead != f)
        setPlayheadAfterEdit(newPlayhead);
}

void TimelineController::trimStartToPlayhead()
{
    trimToPlayhead(true, m_alwaysRipple && m_alwaysRipple());
}

void TimelineController::trimEndToPlayhead()
{
    trimToPlayhead(false, m_alwaysRipple && m_alwaysRipple());
}

void TimelineController::rippleTrimStartToPlayhead()
{
    trimToPlayhead(true, true);
}

void TimelineController::rippleTrimEndToPlayhead()
{
    trimToPlayhead(false, true);
}

void TimelineController::setVimOverlay(const VimOverlay& overlay)
{
    if (m_vimOverlay == overlay)
        return;
    m_vimOverlay = overlay;
    emit stateChanged();
}

void TimelineController::setPlayheadAfterEdit(int64_t frame)
{
    if (!isPlaying())
        timeline()->setPlayhead(frame);
}

void TimelineController::setPlayheadClamped(int64_t frame)
{
    timeline()->setPlayhead(std::max<int64_t>(0, frame));
}

bool TimelineController::moveSelectedEdit(bool forward)
{
    const EditPointSelection e = m_selectedEdit;
    if (e.isEmpty() || !m_moreEdits.isEmpty())
        return false; // with several edit points Up / Down move the playhead
    const TimelineData& d = timeline()->data();
    const quint64 known = e.headClip ? e.headClip : e.tailClip;
    const auto loc = ops::findClip(d, known);
    if (!loc)
        return false;
    const auto& clips = d.track(loc->track)->clips;
    const ClipData& clip = clips[size_t(loc->clipIndex)];
    const int64_t at = e.headClip ? clip.start : clip.end();
    // The nearest clip edge of the track beyond the current one.
    std::optional<int64_t> target;
    for (const ClipData& c : clips) {
        for (const int64_t edge : {c.start, c.end()}) {
            if (forward ? edge > at && (!target || edge < *target)
                        : edge < at && (!target || edge > *target))
                target = edge;
        }
    }
    if (!target)
        return false;
    quint64 left = 0;
    quint64 right = 0;
    for (const ClipData& c : clips) {
        if (c.end() == *target)
            left = c.id;
        if (c.start == *target)
            right = c.id;
    }
    // Keep the side: a roll where both sides exist, else the side that is there.
    EditPointSelection next;
    if (e.headClip && e.tailClip)
        next = left && right ? EditPointSelection {left, right}
            : left           ? EditPointSelection {left, 0}
                             : EditPointSelection {0, right};
    else if (e.headClip)
        next = right ? EditPointSelection {0, right} : EditPointSelection {left, 0};
    else
        next = left ? EditPointSelection {left, 0} : EditPointSelection {0, right};
    setSelectedEdit(next);
    setPlayheadClamped(*target);
    return true;
}

void TimelineController::goToPreviousEdit()
{
    if (moveSelectedEdit(false))
        return;
    // Only tracks with the auto track selector on count (spec 2.3).
    if (const auto f = ops::previousEditPoint(
            timeline()->data(), timeline()->playhead(), ops::autoSelectTracks()))
        setPlayheadClamped(*f);
}

void TimelineController::goToNextEdit()
{
    if (moveSelectedEdit(true))
        return;
    if (const auto f
        = ops::nextEditPoint(timeline()->data(), timeline()->playhead(), ops::autoSelectTracks()))
        setPlayheadClamped(*f);
}

void TimelineController::goToPreviousMarker()
{
    if (const auto f = ops::previousMarker(timeline()->data(), timeline()->playhead()))
        setPlayheadClamped(*f);
}

void TimelineController::goToNextMarker()
{
    if (const auto f = ops::nextMarker(timeline()->data(), timeline()->playhead()))
        setPlayheadClamped(*f);
}

void TimelineController::goToStart()
{
    setPlayheadClamped(0);
}

void TimelineController::goToEnd()
{
    setPlayheadClamped(timeline()->data().duration());
}

void TimelineController::setMarks(int64_t in, int64_t out, const QString& label)
{
    runEdit(project(), label, [&](TimelineData& data) {
        if (data.markIn == in && data.markOut == out)
            return false;
        data.markIn = in;
        data.markOut = out;
        return true;
    });
}

void TimelineController::markIn()
{
    const TimelineData& d = timeline()->data();
    const int64_t in = timeline()->playhead();
    setMarks(in, d.markOut > in ? d.markOut : -1, tr("Mark In"));
}

void TimelineController::markOut()
{
    // The out mark is exclusive: marking out on a frame includes that frame.
    const TimelineData& d = timeline()->data();
    const int64_t out = timeline()->playhead() + 1;
    setMarks(d.markIn >= 0 && d.markIn < out ? d.markIn : -1, out, tr("Mark Out"));
}

void TimelineController::markClip()
{
    const TimelineData& d = timeline()->data();
    const ClipData* clip = ops::clipById(d, m_ctx.selection->currentClip());
    if (!clip) {
        // Clip under the playhead on the auto-select tracks, lowest video track first
        // (spec 3.5).
        clip = ops::clipUnderFrame(d, timeline()->playhead(), ops::autoSelectTracks());
    }
    if (clip)
        setMarks(clip->start, clip->end(), tr("Mark Clip"));
}

void TimelineController::markSelection()
{
    const TimelineData& d = timeline()->data();
    int64_t in = std::numeric_limits<int64_t>::max();
    int64_t out = -1;
    for (quint64 id : effectiveSelection()) {
        if (const ClipData* c = ops::clipById(d, id)) {
            in = std::min(in, c->start);
            out = std::max(out, c->end());
        }
    }
    if (out > 0)
        setMarks(in, out, tr("Mark Selection"));
}

void TimelineController::clearIn()
{
    setMarks(-1, timeline()->data().markOut, tr("Clear In"));
}

void TimelineController::clearOut()
{
    setMarks(timeline()->data().markIn, -1, tr("Clear Out"));
}

void TimelineController::clearInOut()
{
    setMarks(-1, -1, tr("Clear In and Out"));
}

void TimelineController::goToIn()
{
    if (timeline()->data().markIn >= 0)
        setPlayheadClamped(timeline()->data().markIn);
}

void TimelineController::goToOut()
{
    // Show the last marked frame (the mark itself is exclusive).
    if (timeline()->data().markOut > 0)
        setPlayheadClamped(timeline()->data().markOut - 1);
}

void TimelineController::addMarker()
{
    const int64_t frame = timeline()->playhead();
    runEdit(project(), tr("Add Marker"), [&](TimelineData& data) {
        auto it = std::lower_bound(data.markers.begin(), data.markers.end(), frame,
            [](const Marker& m, int64_t f) { return m.frame < f; });
        if (it != data.markers.end() && it->frame == frame)
            return false;
        Marker m;
        m.frame = frame;
        m.name = newMarkerName(data.markers);
        m.color = newMarkerColor();
        data.markers.insert(it, m);
        return true;
    });
}

void TimelineController::toggleClipsEnabled()
{
    const QVector<quint64> ids = effectiveSelection();
    if (ids.isEmpty())
        return;
    runEdit(project(), tr("Enable/Disable Clip"), [&](TimelineData& data) {
        // Mixed selection: disable all; all disabled: enable all.
        bool anyEnabled = false;
        for (quint64 id : ids) {
            if (const ClipData* c = ops::clipById(data, id))
                anyEnabled |= c->enabled;
        }
        bool changed = false;
        for (quint64 id : ids) {
            const auto loc = ops::findClip(data, id);
            if (!loc || data.track(loc->track)->locked)
                continue;
            data.track(loc->track)->clips[size_t(loc->clipIndex)].enabled = !anyEnabled;
            changed = true;
        }
        return changed;
    });
}

void TimelineController::unlinkSelection()
{
    const QVector<quint64> ids = ops::withLinkedClips(timeline()->data(), m_ctx.selection->clips());
    runEdit(project(), tr("Unlink Clips"), [&](TimelineData& data) {
        const TimelineData before = data;
        ops::unlinkClips(data, ids);
        return !(data == before);
    });
}

void TimelineController::paste()
{
    // Edit > Paste with the media pool focused imports the clipboard there (spec 79).
    for (const QWidget* w = QApplication::focusWidget(); w; w = w->parentWidget()) {
        if (w->inherits("kk::MediaPoolPanel"))
            return;
    }
    if (m_transitionBoard) {
        pasteTransition();
        return;
    }
    if (m_clipboard.isEmpty())
        return;
    const int64_t at = timeline()->playhead();
    QVector<quint64> ids;
    runEdit(project(), tr("Paste"), [&](TimelineData& data) {
        ids = ops::pasteClips(data, m_clipboard, at);
        return !ids.isEmpty();
    });
    if (!ids.isEmpty()) {
        m_ctx.selection->setClips(videoClipCurrent(ids));
        setPlayheadAfterEdit(at + m_clipboard.duration);
    }
}

void TimelineController::pasteInsert()
{
    if (m_clipboard.isEmpty())
        return;
    const int64_t at = timeline()->playhead();
    QVector<quint64> ids;
    runEdit(project(), tr("Paste Insert"), [&](TimelineData& data) {
        ids = ops::pasteClips(data, m_clipboard, at, -1, -1, true);
        return !ids.isEmpty();
    });
    if (!ids.isEmpty()) {
        m_ctx.selection->setClips(videoClipCurrent(ids));
        setPlayheadAfterEdit(at + m_clipboard.duration);
    }
}

// addDefaultTransition() lives in TimelineTransitions.cpp.

// ---- Tracks ----

void TimelineController::addTrack(TrackType type, int index)
{
    const QString label = type == TrackType::Video ? tr("Add Video Track")
        : type == TrackType::Audio                 ? tr("Add Audio Track")
                                                   : tr("Add Subtitle Track");
    runEdit(project(), label, [&](TimelineData& data) {
        ops::addTrack(data, type, index);
        return true;
    });
}

quint64 TimelineController::addSubtitleAtPlayhead(int track)
{
    constexpr double kCaptionSeconds = 3.0; ///< default length of a new caption
    const TimelineData& before = timeline()->data();
    const int64_t at = timeline()->playhead();
    // Preferred track: the one holding the current caption selection, else ST1 upwards; the
    // first one that is unlocked and free at the playhead gets the caption (a new subtitle
    // track when none is).
    // A right-clicked track comes first (spec 28.16).
    int preferred = 0;
    if (track >= 0 && track < int(before.subtitleTracks.size()))
        preferred = track;
    else if (const auto loc = ops::findClip(before, m_ctx.selection->currentClip());
             loc && loc->track.type == TrackType::Subtitle)
        preferred = loc->track.index;
    int target = -1;
    const int count = int(before.subtitleTracks.size());
    for (int k = 0; k < count && target < 0; ++k) {
        const int i = (preferred + k) % count;
        const TrackData& t = before.subtitleTracks[size_t(i)];
        if (!t.locked && !t.clipAt(at))
            target = i;
    }
    quint64 id = 0;
    runEdit(project(), tr("Add Subtitle"), [&](TimelineData& data) {
        if (target < 0)
            target = ops::addTrack(data, TrackType::Subtitle);
        const TrackData& t = data.subtitleTracks[size_t(target)];
        // Default length, shortened to the gap before the next caption.
        int64_t length = EditBehaviour::frames(kCaptionSeconds, data.fps);
        for (const ClipData& c : t.clips) {
            if (c.start > at) {
                length = std::min(length, c.start - at);
                break;
            }
        }
        id = ops::overwriteClip(data, TrackRef {TrackType::Subtitle, target},
            subtitles::makeCaption(tr("Subtitle"), at, length));
        return id != 0;
    });
    if (id)
        m_ctx.selection->selectClip(id);
    return id;
}

void TimelineController::removeTrack(TrackRef ref)
{
    const bool removed = runEdit(project(), tr("Delete Track"),
        [&](TimelineData& data) { return ops::removeTrack(data, ref); });
    if (removed && ref.type != TrackType::Subtitle) {
        int& target = ref.type == TrackType::Video ? m_targetVideo : m_targetAudio;
        const int count = int(timeline()->data().tracks(ref.type).size());
        if (target >= count)
            target = count - 1;
        emit stateChanged();
    }
}

void TimelineController::renameTrack(TrackRef ref, const QString& name)
{
    runEdit(project(), tr("Rename Track"), [&](TimelineData& data) {
        TrackData* t = data.track(ref);
        if (!t || t->name == name)
            return false;
        t->name = name;
        return true;
    });
}

void TimelineController::toggleTrackFlag(TrackRef ref, int flag)
{
    // Undo names the button (Edit > Undo "Lock Track"), on or off.
    const TrackData* current = timeline()->data().track(ref);
    if (!current)
        return;
    QString label;
    switch (flag) {
    case FlagEnabled:
        label = current->enabled ? tr("Disable Track") : tr("Enable Track");
        break;
    case FlagLocked:
        label = current->locked ? tr("Unlock Track") : tr("Lock Track");
        break;
    case FlagMuted:
        label = current->muted ? tr("Unmute Track") : tr("Mute Track");
        break;
    case FlagSolo:
        label = current->solo ? tr("Unsolo Track") : tr("Solo Track");
        break;
    case FlagAutoSelect:
        label = tr("Auto Track Selector");
        break;
    case FlagSyncLock:
        label = current->syncLock ? tr("Sync Lock Off") : tr("Sync Lock On");
        break;
    default:
        return;
    }
    runEdit(project(), label, [&](TimelineData& data) {
        TrackData* t = data.track(ref);
        if (!t)
            return false;
        switch (flag) {
        case FlagEnabled:
            t->enabled = !t->enabled;
            break;
        case FlagLocked:
            t->locked = !t->locked;
            break;
        case FlagMuted:
            t->muted = !t->muted;
            break;
        case FlagSolo:
            t->solo = !t->solo;
            break;
        case FlagAutoSelect:
            t->autoSelect = !t->autoSelect;
            break;
        case FlagSyncLock:
            t->syncLock = !t->syncLock;
            break;
        default:
            return false;
        }
        return true;
    });
}

// ---- Actions ----

void TimelineController::connectOutputBlanking()
{
    ActionRegistry* reg = m_ctx.actions;
    if (!reg || !project())
        return;
    // Timeline > Output Blanking: Off and the presets; one check mark follows the active
    // timeline's setting (also after undo, a project load or a tab switch).
    struct Entry
    {
        QString id;
        double aspect;
    };
    auto entries = std::make_shared<QVector<Entry>>();
    entries->append({QStringLiteral("timeline.blanking_off"), 0.0});
    for (const outputblanking::Preset& p : outputblanking::presets())
        entries->append({QStringLiteral("timeline.blanking_") + QLatin1String(p.id), p.aspect});
    auto sync = [this, reg, entries] {
        const double aspect = project()->outputBlanking(project()->activeTimelineUid());
        for (const Entry& e : std::as_const(*entries)) {
            if (QAction* a = reg->action(e.id)) {
                const QSignalBlocker block(a);
                a->setChecked(std::abs(e.aspect - aspect) < 1e-6);
            }
        }
    };
    for (const Entry& e : std::as_const(*entries)) {
        QAction* a = reg->action(e.id);
        if (!a)
            continue;
        connect(a, &QAction::triggered, this, [this, e, sync] {
            const QString label = e.aspect > 0.0
                ? tr("Output Blanking %1").arg(outputblanking::aspectLabel(e.aspect))
                : tr("Output Blanking Off");
            project()->setOutputBlanking(project()->activeTimelineUid(), e.aspect, label);
            sync();
        });
    }
    connect(timeline(), &Timeline::changed, this, sync);
    connect(project(), &Project::activeTimelineChanged, this, sync);
    connect(project(), &Project::projectReset, this, sync);
    sync();
}

void TimelineController::connectActions()
{
    ActionRegistry* reg = m_ctx.actions;
    if (!reg)
        return;
    auto on = [this, reg](const char* id, auto slot) {
        if (QAction* a = reg->action(QLatin1String(id)))
            connect(a, &QAction::triggered, this, slot);
    };
    // Edit > Cut, Copy, Paste, Delete and Select All act on the nodes while a node editor has
    // focus (CompositingPage); the timeline leaves them alone then (spec 82).
    auto onTimeline = [this, reg](const char* id, auto slot) {
        if (QAction* a = reg->action(QLatin1String(id)))
            connect(a, &QAction::triggered, this, [this, slot] {
                if (!nodeEditorHasFocus())
                    (this->*slot)();
            });
    };
    auto toggle = [this, reg](const char* id, auto fn) {
        if (QAction* a = reg->action(QLatin1String(id)))
            connect(a, &QAction::toggled, this, fn);
    };
    toggle("tool.select", [this](bool on) {
        if (on)
            setTool(TimelineTool::Select);
    });
    toggle("tool.trim", [this](bool on) {
        if (on)
            setTool(TimelineTool::Trim);
    });
    toggle("tool.blade", [this](bool on) {
        if (on)
            setTool(TimelineTool::Blade);
    });
    toggle("timeline.snapping", [this](bool on) { setSnapping(on); });
    toggle("timeline.linked_selection", [this](bool on) { setLinkedSelection(on); });
    // Adopt the actions' current state (defaults: snapping and linked selection on).
    m_snapping = reg->action(QStringLiteral("timeline.snapping"))->isChecked();
    m_linked = reg->action(QStringLiteral("timeline.linked_selection"))->isChecked();

    on("trim.nudge_left", [this] { nudge(-1); });
    on("trim.nudge_right", [this] { nudge(1); });
    on("trim.nudge_left_multi", [this] { nudge(-EditBehaviour::fromSettings().multiFrameNudge); });
    on("trim.nudge_right_multi", [this] { nudge(EditBehaviour::fromSettings().multiFrameNudge); });
    on("trim.extend_edit", &TimelineController::extendEditToPlayhead);
    on("trim.cycle_edit", &TimelineController::cycleEditPoint);
    on("trim.trim_start", &TimelineController::trimStartToPlayhead);
    on("trim.trim_end", &TimelineController::trimEndToPlayhead);
    on("trim.ripple_trim_start", &TimelineController::rippleTrimStartToPlayhead);
    on("trim.ripple_trim_end", &TimelineController::rippleTrimEndToPlayhead);
    on("trim.select_nearest_edit", &TimelineController::selectNearestEdit);
    on("trim.select_nearest_clip", &TimelineController::selectNearestClipOrGap);
    on("trim.swap_left", [this] { swapSelection(-1); });
    on("trim.swap_right", [this] { swapSelection(1); });
    on("trim.move_up", [this] { moveSelectionVertically(1); });
    on("trim.move_down", [this] { moveSelectionVertically(-1); });
    on("timeline.delete_empty_tracks", &TimelineController::deleteEmptyTracks);
    on("timeline.bounce_mix", &TimelineController::bounceMixToTrack);
    on("timeline.bounce_tracks", &TimelineController::bounceSelectedTracks);
    on("edit.ripple_cut", &TimelineController::rippleCut);
    on("edit.delete_gaps", &TimelineController::deleteGaps);
    on("edit.join", &TimelineController::joinSelection);
    on("clip.retime_controls", &TimelineController::toggleRetimeControls);
    on("clip.elastic_wave", &TimelineController::toggleElasticWave);
    on("clip.remix_music", &TimelineController::remixMusic);
    on("clip.speed_increase", [this] { nudgeSelectionSpeed(kSpeedNudgePercent); });
    on("clip.speed_decrease", [this] { nudgeSelectionSpeed(-kSpeedNudgePercent); });
    on("clip.freeze_frame", &TimelineController::freezeFrame);
    on("clip.retime_curve", &TimelineController::showRetimeCurve);
    on("edit.select_forward", [this] { selectClipsFromPlayhead(true, false); });
    on("edit.select_backward", [this] { selectClipsFromPlayhead(false, false); });
    on("edit.select_forward_all", [this] { selectClipsFromPlayhead(true, true); });
    on("edit.select_backward_all", [this] { selectClipsFromPlayhead(false, true); });
    on("clip.match_frame", &TimelineController::matchFrame);
    on("mark.delete_marker", &TimelineController::deleteMarkerAtPlayhead);
    on("mark.delete_all_markers", &TimelineController::deleteAllMarkers);
    on("trim.slip_left", [this] { slipSlideSelection(-1, false); });
    on("trim.slip_right", [this] { slipSlideSelection(1, false); });
    on("trim.slide_left", [this] { slipSlideSelection(-1, true); });
    on("trim.slide_right", [this] { slipSlideSelection(1, true); });
    on("timeline.lock_all_tracks", [this] { setAllTracksLocked(true); });
    on("timeline.unlock_all_tracks", [this] { setAllTracksLocked(false); });
    on("clip.reset_speed", [this] { resetSelectionSpeed(); });
    for (int n = 1; reg->contains(QStringLiteral("timeline.target_video_%1").arg(n)); ++n) {
        const QString num = QString::number(n);
        auto bind = [&](const QString& id, auto fn) {
            if (reg->contains(id))
                connect(reg->action(id), &QAction::triggered, this, fn);
        };
        bind(QStringLiteral("timeline.target_video_") + num,
            [this, n] { setTargetByNumber(TrackType::Video, n); });
        bind(QStringLiteral("timeline.target_audio_") + num,
            [this, n] { setTargetByNumber(TrackType::Audio, n); });
        bind(QStringLiteral("timeline.auto_select_video_") + num,
            [this, n] { toggleAutoSelectByNumber(TrackType::Video, n); });
        bind(QStringLiteral("timeline.auto_select_audio_") + num,
            [this, n] { toggleAutoSelectByNumber(TrackType::Audio, n); });
    }
    on("edit.split", &TimelineController::splitAtPlayhead);
    on("timeline.detect_scene_cuts", [this] { detectSceneCuts(); });
    on("timeline.create_subtitles", [this] { createSubtitlesFromAudio(); });
    if (QAction* a = reg->action(QLatin1String("timeline.create_subtitles"));
        a && !transcribe::whisperAvailable()) {
        a->setEnabled(false);
        a->setToolTip(transcribe::whisperUnavailableReason());
        a->setStatusTip(transcribe::whisperUnavailableReason());
    }
    onTimeline("edit.delete", &TimelineController::deleteSelection);
    on("edit.ripple_delete", &TimelineController::rippleDeleteSelection);
    onTimeline("edit.cut", &TimelineController::cut);
    onTimeline("edit.copy", &TimelineController::copy);
    onTimeline("edit.paste", &TimelineController::paste);
    on("edit.paste_insert", &TimelineController::pasteInsert);
    onTimeline("edit.select_all", &TimelineController::selectAll);
    on("edit.deselect_all", &TimelineController::deselectAll);
    on("edit.insert", [this] { sourceEdit(SourceEditMode::Insert); });
    on("edit.overwrite", [this] { sourceEdit(SourceEditMode::Overwrite); });
    on("edit.ripple_overwrite", [this] { sourceEdit(SourceEditMode::RippleOverwrite); });
    on("edit.place_on_top", [this] { sourceEdit(SourceEditMode::PlaceOnTop); });
    on("edit.replace", [this] { sourceEdit(SourceEditMode::Replace); });
    on("edit.fit_to_fill", [this] { sourceEdit(SourceEditMode::FitToFill); });
    on("edit.append_at_end", [this] { sourceEdit(SourceEditMode::AppendAtEnd); });
    on("timeline.add_transition", &TimelineController::addDefaultTransition);
    on("timeline.add_video_track", [this] { addTrack(TrackType::Video); });
    on("timeline.add_audio_track", [this] { addTrack(TrackType::Audio); });
    on("timeline.add_subtitle_track", [this] { addTrack(TrackType::Subtitle); });
    on("timeline.add_subtitle", [this] { addSubtitleAtPlayhead(); });
    on("clip.toggle_enabled", &TimelineController::toggleClipsEnabled);
    on("clip.flag", [this] { toggleFlag(m_ctx, effectiveSelection(), toolBarFlag()); });
    on("clip.link", &TimelineController::linkSelection);
    on("clip.unlink", &TimelineController::unlinkSelection);
    on("mark.in", &TimelineController::markIn);
    on("mark.out", &TimelineController::markOut);
    on("mark.clip", &TimelineController::markClip);
    on("mark.selection", &TimelineController::markSelection);
    on("mark.clear_in", &TimelineController::clearIn);
    on("mark.clear_out", &TimelineController::clearOut);
    on("mark.clear_both", &TimelineController::clearInOut);
    on("mark.go_to_in", &TimelineController::goToIn);
    on("mark.go_to_out", &TimelineController::goToOut);
    on("mark.add_marker", &TimelineController::addMarkerAtPlayhead);
    on("mark.modify_marker", &TimelineController::addAndModifyMarker);
    on("edit.paste_attributes", &TimelineController::pasteAttributesInteractive);
    on("edit.remove_attributes", &TimelineController::removeAttributesInteractive);
    toggle("trim.dynamic", [this](bool on) { setDynamicTrim(on); });
    // Dynamic trim follows the playhead while the program engine plays (spec 8.17).
    connect(timeline(), &Timeline::playheadChanged, this, &TimelineController::onPlayheadMoved);
    m_dynamicLast = timeline()->playhead();
    if (m_ctx.playback) {
        connect(m_ctx.playback, &PlaybackEngine::rateChanged, this, [this](double rate) {
            if (rate == 0.0)
                playbackStopped();
        });
    }
    // Pure playhead navigation over timeline edit points; the playback module must not connect
    // these a second time (see src/ui/timeline/readme.md).
    on("transport.prev_edit", &TimelineController::goToPreviousEdit);
    on("transport.next_edit", &TimelineController::goToNextEdit);
    on("transport.go_to_start", &TimelineController::goToStart);
    on("transport.go_to_end", &TimelineController::goToEnd);
    on("transport.prev_marker", &TimelineController::goToPreviousMarker);
    on("transport.next_marker", &TimelineController::goToNextMarker);
    // Timelines and compound clips (TimelineCompound.cpp).
    on("clip.new_compound", [this] { newCompoundClip(); });
    on("clip.new_fusion", [this] { newFusionClip(); });
    on("clip.decompose", &TimelineController::decomposeSelection);
    on("clip.open_in_timeline", &TimelineController::openSelectedInTimeline);
    on("timeline.new", [this] { newTimeline(); });
    on("timeline.duplicate", &TimelineController::duplicateActiveTimeline);
    on("timeline.delete", &TimelineController::deleteActiveTimeline);
    on("timeline.settings", [this] {
        if (m_timelineSettingsPrompt)
            m_timelineSettingsPrompt(project()->activeTimelineUid());
    });
    connectOutputBlanking();
    on("timeline.next_tab", [this] { cycleTab(1); });
    on("timeline.prev_tab", [this] { cycleTab(-1); });
    on("timeline.close_tab", &TimelineController::closeActiveTab);
    // Multicam (TimelineMulticam.cpp). The angle keys (multicam.angle_n) go through the
    // multicam viewer (src/ui/viewer/ViewerMulticam.cpp), which calls chooseMulticamAngle().
    on("multicam.flatten", &TimelineController::flattenMulticamSelection);
}

} // namespace kk
