// SPDX-License-Identifier: GPL-3.0-or-later
#include "reframe/ReframeJob.h"

#include "compositing/tracking/PointTracker.h"
#include "core/MediaPool.h"
#include "core/ParamKeys.h"
#include "core/Project.h"
#include "reframe/SubjectFinder.h"
#include "render/TimelineEval.h"

#include <QCoreApplication>
#include <QtConcurrent/QtConcurrentRun>

#include <algorithm>
#include <cmath>

namespace kk::reframe {

namespace {

constexpr int kAnalysisSide = 416; ///< long side of the analysed pictures
constexpr size_t kAhead = 4; ///< pictures rendered ahead

QString tr(const char* text)
{
    return QCoreApplication::translate("kk::reframe", text);
}

} // namespace

std::optional<ClipPlan> planClip(const TimelineData& tl, quint64 clipId, QSizeF sourcePx,
    QSize frame, QString* why)
{
    auto fail = [why](const QString& text) -> std::optional<ClipPlan> {
        if (why)
            *why = text;
        return std::nullopt;
    };
    const ClipData* clip = nullptr;
    size_t track = 0;
    for (size_t t = 0; t < tl.videoTracks.size() && !clip; ++t) {
        for (const ClipData& c : tl.videoTracks[t].clips) {
            if (c.id == clipId) {
                clip = &c;
                track = t;
            }
        }
    }
    if (!clip || (clip->kind != ClipKind::Media && clip->kind != ClipKind::Nested))
        return fail(tr("Select a video clip."));
    if (tl.videoTracks[track].locked)
        return fail(tr("The clip's track is locked."));
    if (sourcePx.isEmpty() || frame.isEmpty() || clip->duration <= 0 || !tl.fps.isValid())
        return fail(tr("The clip has no picture."));

    ClipPlan plan;
    plan.clipId = clipId;
    plan.start = clip->start;
    plan.count = clip->duration;
    plan.fps = tl.fps.toDouble();
    plan.sizes.sourcePx = sourcePx;
    plan.sizes.frame = frame;
    plan.sizes.content = render::fitSize(sourcePx, frame);
    plan.sizes.oldFrame = QSizeF(tl.width, tl.height);
    plan.sizes.oldContent = render::fitSize(sourcePx, plan.sizes.oldFrame);
    const QSizeF small = render::fitSize(sourcePx, QSizeF(kAnalysisSide, kAnalysisSide));
    plan.renderSize = QSize(std::max(2, int(small.width() / 2) * 2),
        std::max(2, int(small.height() / 2) * 2));

    ClipData only = *clip;
    only.transform = ParamSet();
    only.effects.clear();
    only.masks.clear();
    only.grade = ClipGrade();
    only.stabilization = {};
    only.transitionIn.reset();
    only.transitionOut.reset();
    only.fadeInFrames = only.fadeOutFrames = 0;
    only.enabled = true;
    auto copy = std::make_shared<TimelineData>();
    copy->uid = tl.uid;
    copy->fps = tl.fps;
    copy->width = plan.renderSize.width();
    copy->height = plan.renderSize.height();
    copy->retimeProcess = tl.retimeProcess;
    copy->nextId = tl.nextId;
    copy->nested = tl.nested;
    TrackData alone;
    alone.id = tl.videoTracks[track].id;
    alone.type = TrackType::Video;
    alone.clips.push_back(std::move(only));
    copy->videoTracks.push_back(std::move(alone));
    plan.picture = std::move(copy);
    return plan;
}

int applyResults(TimelineData& tl, const std::vector<ClipPlan>& plans, const Results& results,
    double calm)
{
    int changed = 0;
    for (const ClipPlan& plan : plans) {
        const auto found = results.find(plan.clipId);
        if (found == results.end())
            continue;
        for (TrackData& track : tl.videoTracks) {
            if (track.locked)
                continue;
            for (ClipData& clip : track.clips) {
                if (clip.id == plan.clipId && clip.duration == plan.count)
                    changed += applyReframe(clip, found->second, plan.sizes, plan.fps, calm);
            }
        }
    }
    return changed;
}

QSizeF sourcePixels(const Project& project, const ClipData& clip)
{
    if (clip.kind == ClipKind::Nested) {
        const auto nested = project.timelineData(clip.nestedUid);
        return nested ? QSizeF(nested->width, nested->height) : QSizeF();
    }
    const MediaItem* item = clip.kind == ClipKind::Media
        ? project.mediaPool()->item(clip.mediaId)
        : nullptr;
    if (!item || item->info.width <= 0 || item->info.height <= 0)
        return {};
    const ClipAttributes& attributes = clip.attributes;
    const int extra = ((attributes.rotation % 360) + 360) % 360;
    if (!attributes.pixelAspect.isValid()) {
        QSizeF file(item->info.displayWidth, item->info.displayHeight);
        if (file.isEmpty()) // a saved project keeps the coded size and the rotation only
            file = render::displaySize(
                item->info.width, item->info.height, Rational {1, 1}, item->info.rotation);
        return extra % 180 ? file.transposed() : file;
    }
    return render::displaySize(item->info.width, item->info.height, attributes.pixelAspect,
        (item->info.rotation + extra + 360) % 360);
}

namespace {

/// A video clip that is an overlay on the old frame: a title, or a picture made smaller.
bool isOverlay(const ClipData& c)
{
    if (c.kind == ClipKind::Title)
        return true;
    return (c.kind == ClipKind::Media || c.kind == ClipKind::Nested)
        && std::abs(c.transform.value(keys::ZoomX, 0)) < 0.999;
}

} // namespace

std::vector<ClipPlan> planShape(const Project& project, const TimelineData& tl, QSize frame)
{
    std::vector<ClipPlan> plans;
    for (const TrackData& track : tl.videoTracks) {
        for (const ClipData& c : track.clips) {
            if (isOverlay(c) || track.locked)
                continue;
            if (auto plan = planClip(tl, c.id, sourcePixels(project, c), frame, nullptr))
                plans.push_back(std::move(*plan));
        }
    }
    return plans;
}

void applyShape(TimelineData& data, QSize frame, const std::vector<ClipPlan>& plans,
    const Results& results, double calm)
{
    const double factor = std::min(
        double(frame.width()) / data.width, double(frame.height()) / data.height);
    applyResults(data, plans, results, calm);
    for (TrackData& track : data.videoTracks) {
        for (ClipData& c : track.clips) {
            if (isOverlay(c) && !results.contains(c.id))
                scaleOverlay(c, factor);
        }
    }
    data.width = frame.width();
    data.height = frame.height();
    data.useProjectSettings = false;
}

/// What the background steps of one clip share; steps never overlap in time.
struct ReframeRunner::State
{
    SubjectFinder finder;
    tracking::PointTracker tracker {[] {
        tracking::TrackerSettings s;
        s.patternSize = 41;
        s.searchSize = 121;
        s.minCorrelation = 0.55;
        return s;
    }()};
    std::optional<Subject> previous; ///< of the detector
    bool tracking = false;
    bool followed = false; ///< the reference box was taken
    SubjectFinder finderAtReference; ///< to go backwards from there
    std::optional<tracking::PointTracker> trackerAtReference;
    FrameAnalysis result;
};

ReframeRunner::ReframeRunner(QObject* parent)
    : QObject(parent)
{ }

ReframeRunner::~ReframeRunner()
{
    if (m_watcher)
        m_watcher->waitForFinished();
}

bool ReframeRunner::start(
    std::vector<ClipPlan> plans, Source source, std::shared_ptr<SubjectDetector> detector)
{
    if (m_running || plans.empty() || !source)
        return false;
    m_plans = std::move(plans);
    m_source = std::move(source);
    m_detector = std::move(detector);
    m_results.clear();
    m_plan = m_requested = m_looked = 0;
    m_done = 0;
    m_total = 0;
    for (const ClipPlan& p : m_plans)
        m_total += int(p.count);
    m_order.clear();
    m_state.reset();
    m_running = true;
    requestPictures();
    launchStep();
    return true;
}

void ReframeRunner::cancel()
{
    if (m_running)
        end(false, {});
}

void ReframeRunner::requestPictures()
{
    const ClipPlan& plan = m_plans[m_plan];
    if (m_order.empty()) {
        // Forwards from the reference frame, then backwards from it (Auto: from the start).
        const int64_t ref = std::clamp<int64_t>(plan.referenceFrame, 0, plan.count - 1);
        for (int64_t f = ref; f < plan.count; ++f)
            m_order.push_back(f);
        for (int64_t f = ref - 1; f >= 0; --f)
            m_order.push_back(f);
        m_state = std::make_shared<State>();
        m_results[plan.clipId].assign(size_t(plan.count), {});
        m_requested = m_looked = 0;
    }
    while (m_requested < m_order.size() && m_pending.size() < kAhead) {
        m_pending.push_back(std::make_shared<std::future<RenderedFramePtr>>(
            m_source(plan.picture, plan.start + m_order[m_requested], plan.renderSize)));
        ++m_requested;
    }
}

void ReframeRunner::launchStep()
{
    const ClipPlan& plan = m_plans[m_plan];
    const int64_t local = m_order[m_looked];
    const auto future = m_pending.front();
    m_pending.pop_front();
    const auto state = m_state;
    const auto detector = m_detector;
    // Backwards from the reference: begin again at the boxed picture.
    const bool turnsBack = plan.referenceFrame >= 0 && local == plan.referenceFrame - 1;
    const int every = std::max(1, int(plan.fps / 5));
    const bool look = detector && (local % every == 0 || local == plan.count - 1);
    const QRectF box = plan.reference;
    const bool isReference = local == plan.referenceFrame;
    const bool referenceMode = plan.referenceFrame >= 0;

    m_watcher = new QFutureWatcher<bool>(this);
    connect(m_watcher, &QFutureWatcher<bool>::finished, this, &ReframeRunner::onStepDone);
    m_watcher->setFuture(QtConcurrent::run([=] {
        const RenderedFramePtr frame = future->get();
        if (!frame || !frame->ok || frame->image.isNull())
            return false;
        State& s = *state;
        FrameAnalysis a;
        if (turnsBack && s.followed) {
            s.finder = s.finderAtReference;
            s.tracker = *s.trackerAtReference;
            s.tracking = true;
        }
        a.saliency = s.finder.find(frame->image, &a.cut);
        if (referenceMode) {
            const tracking::GrayImage gray = tracking::grayFromImage(frame->image);
            if (isReference) {
                const tracking::Vec2 centre {
                    box.center().x() * gray.width, box.center().y() * gray.height};
                s.followed = s.tracking = s.tracker.reset(gray, centre);
                a.detection = Subject {box.center().x(), box.center().y(), 1.0};
                a.cut = false;
                s.finderAtReference = s.finder;
                s.trackerAtReference = s.tracker;
            } else {
                if (s.tracking && !a.cut) {
                    const tracking::TrackResult r = s.tracker.track(gray);
                    s.tracking = r.ok;
                    if (r.ok)
                        a.detection = Subject {
                            r.position.x / gray.width, r.position.y / gray.height, 1.0};
                } else {
                    s.tracking = false;
                }
            }
        } else if (look || (detector && a.cut)) {
            a.detection = detector->detect(frame->image, a.cut ? std::nullopt : s.previous);
            s.previous = a.detection;
        }
        s.result = a;
        return true;
    }));
}

void ReframeRunner::onStepDone()
{
    auto* watcher = m_watcher;
    if (!watcher || !m_running)
        return;
    const bool ok = watcher->result();
    watcher->deleteLater();
    m_watcher = nullptr;
    if (!ok) {
        end(false, tr("A picture of the clip could not be read."));
        return;
    }
    const ClipPlan& plan = m_plans[m_plan];
    std::vector<FrameAnalysis>& frames = m_results[plan.clipId];
    const int64_t local = m_order[m_looked];
    FrameAnalysis a = m_state->result;
    // Looking backwards, a cut lies between this frame and the one seen before (the next one).
    if (plan.referenceFrame >= 0 && local < plan.referenceFrame) {
        if (a.cut)
            frames[size_t(local + 1)].cut = true;
        a.cut = false;
    }
    a.cut = a.cut || frames[size_t(local)].cut;
    frames[size_t(local)] = a;
    ++m_looked;
    ++m_done;
    emit progress(m_done, m_total);
    if (!m_running)
        return; // cancelled from the progress signal
    if (m_looked >= m_order.size()) {
        m_order.clear();
        if (++m_plan >= m_plans.size()) {
            end(true, {});
            return;
        }
    }
    requestPictures();
    launchStep();
}

void ReframeRunner::end(bool ok, const QString& reason)
{
    m_running = false;
    if (m_watcher) {
        m_watcher->disconnect(this);
        m_watcher->waitForFinished();
        m_watcher->deleteLater();
        m_watcher = nullptr;
    }
    m_pending.clear();
    m_order.clear();
    if (!ok)
        m_results.clear();
    emit finished(ok, reason);
}

} // namespace kk::reframe
