// SPDX-License-Identifier: GPL-3.0-or-later
// TrackerRunner implementation. See the header.
#include "compositing/tracking/TrackerRunner.h"

#include <QtConcurrent/QtConcurrentRun>

#include <algorithm>
#include <cmath>

namespace kk::tracking {

namespace {

constexpr int kPrefetch = 2; ///< pictures requested ahead of the one being matched

/// Normalised (u from the left, v from the bottom) <-> image pixels of an image w x h.
Vec2 toPixels(double u, double v, double w, double h)
{
    return {u * w - 0.5, (1.0 - v) * h - 0.5};
}

} // namespace

TrackerRunner::TrackerRunner(QObject* parent)
    : QObject(parent)
{
    qRegisterMetaType<kk::tracking::TrackSample>();
    qRegisterMetaType<kk::tracking::TrackOutcome>();
}

TrackerRunner::~TrackerRunner()
{
    // A step still running holds its own references; it just must not report here any more.
    ++m_generation;
    if (m_watcher)
        m_watcher->disconnect();
}

bool TrackerRunner::start(TrackJob job)
{
    if (m_running)
        stop();
    if (!job.source)
        return false;
    m_samples.clear();
    m_pending.clear();
    m_pendingMask.clear();
    m_total = std::llabs(job.lastFrame - job.firstFrame) + 1;
    m_nextToRequest = job.firstFrame;
    m_run = std::make_shared<Run>();
    m_run->job = std::move(job);
    ++m_generation;
    m_running = true;
    emit progress(0, int(m_total));
    for (int i = 0; i < kPrefetch; ++i)
        requestFrame();
    launchStep();
    return true;
}

void TrackerRunner::stop()
{
    if (m_running)
        end(TrackOutcome::Stopped, {});
}

void TrackerRunner::requestFrame()
{
    const TrackJob& job = m_run->job;
    const bool forward = job.lastFrame >= job.firstFrame;
    if (forward ? m_nextToRequest > job.lastFrame : m_nextToRequest < job.lastFrame)
        return;
    const int64_t frame = m_nextToRequest;
    m_nextToRequest += forward ? 1 : -1;
    m_pending.emplace_back(
        frame, std::make_shared<std::future<RenderedFramePtr>>(job.source(frame)));
    m_pendingMask.push_back(job.planar && job.maskSource
            ? std::make_shared<std::future<RenderedFramePtr>>(job.maskSource(frame))
            : nullptr);
}

void TrackerRunner::launchStep()
{
    if (m_pending.empty()) {
        end(TrackOutcome::Finished, {});
        return;
    }
    auto [frame, picture] = std::move(m_pending.front());
    m_pending.pop_front();
    const auto maskPicture = std::move(m_pendingMask.front());
    m_pendingMask.pop_front();
    requestFrame(); // keep the render queue filled while this one is matched
    const bool first = m_samples.empty();
    const std::shared_ptr<Run> run = m_run;
    if (m_watcher)
        m_watcher->deleteLater();
    m_watcher = new QFutureWatcher<Step>(this);
    const quint64 generation = m_generation;
    connect(m_watcher, &QFutureWatcher<Step>::finished, this,
        [this, generation] { onStepDone(generation); });
    m_watcher->setFuture(QtConcurrent::run([run, picture, maskPicture, frame, first]() -> Step {
        Step step;
        step.sample.frame = frame;
        const RenderedFramePtr rendered = picture->get();
        if (!rendered || !rendered->ok || rendered->image.isNull()) {
            step.outcome = TrackOutcome::Failed;
            step.reason = QObject::tr("The picture could not be rendered.");
            return step;
        }
        const GrayImage gray = preprocessedImage(rendered->image, run->job.preprocess);
        const double w = gray.width, h = gray.height;
        if (run->job.planar) {
            GrayImage mask;
            if (maskPicture) {
                const RenderedFramePtr m = maskPicture->get();
                if (m && m->ok && !m->image.isNull())
                    mask = grayFromImage(m->image);
                // A mask of another size is stretched to the picture (nearest pixel).
                if (!mask.isEmpty() && (mask.width != gray.width || mask.height != gray.height)) {
                    GrayImage fit;
                    fit.width = gray.width;
                    fit.height = gray.height;
                    fit.data.resize(size_t(fit.width) * size_t(fit.height));
                    for (int y = 0; y < fit.height; ++y) {
                        for (int x = 0; x < fit.width; ++x) {
                            fit.data[size_t(y) * size_t(fit.width) + size_t(x)]
                                = mask.at(x * mask.width / fit.width, y * mask.height / fit.height);
                        }
                    }
                    mask = std::move(fit);
                }
            }
            if (run->job.shapeMask) {
                const QImage shape = run->job.shapeMask(
                    frame, run->motion, QSize(gray.width, gray.height));
                if (shape.size() == QSize(gray.width, gray.height)) {
                    if (mask.isEmpty()) {
                        mask = gray;
                        std::fill(mask.data.begin(), mask.data.end(), 1.0f);
                    }
                    for (int y = 0; y < gray.height; ++y) {
                        const auto* line = reinterpret_cast<const QRgb*>(shape.constScanLine(y));
                        for (int x = 0; x < gray.width; ++x)
                            mask.data[size_t(y) * size_t(gray.width) + size_t(x)]
                                *= float(qAlpha(line[x])) / 255.0f;
                    }
                }
            }
            runPlanar(*run, gray, mask.isEmpty() ? nullptr : &mask, first, step);
            return step;
        }
        if (run->job.mesh) {
            runMesh(*run, gray, first, step);
            return step;
        }
        if (first) {
            TrackerSettings settings;
            settings.patternSize = std::max(8, int(std::lround(run->job.patternFraction * w)));
            settings.searchSize
                = std::max(settings.patternSize, int(std::lround(run->job.searchFraction * w)));
            settings.minCorrelation = run->job.minCorrelation;
            run->tracker = PointTracker(settings);
            const Vec2 start {run->job.startU * w - 0.5, (1.0 - run->job.startV) * h - 0.5};
            if (!run->tracker.reset(gray, start)) {
                step.outcome = TrackOutcome::Lost;
                step.reason = QObject::tr("The pattern has no detail to follow. Move the box "
                                          "onto a corner or an edge.");
                return step;
            }
            step.sample.u = run->job.startU;
            step.sample.v = run->job.startV;
            step.sample.correlation = 1.0;
            return step;
        }
        const TrackResult r = run->tracker.track(gray);
        step.sample.correlation = r.correlation;
        if (!r.ok) {
            step.outcome = TrackOutcome::Lost;
            step.reason = QObject::tr("The pattern was lost.");
            return step;
        }
        step.sample.u = (r.position.x + 0.5) / w;
        step.sample.v = 1.0 - (r.position.y + 0.5) / h;
        return step;
    }));
}

void TrackerRunner::runPlanar(
    Run& run, const GrayImage& gray, const GrayImage* mask, bool first, Step& step)
{
    const double w = gray.width, h = gray.height;
    const TrackJob& job = run.job;
    auto store = [&](const Quad& q) {
        for (size_t i = 0; i < 4; ++i) {
            step.sample.corners[2 * i] = (q[i].x + 0.5) / w;
            step.sample.corners[2 * i + 1] = 1.0 - (q[i].y + 0.5) / h;
        }
        const Vec2 c = quadCentre(q);
        step.sample.u = (c.x + 0.5) / w;
        step.sample.v = 1.0 - (c.y + 0.5) / h;
        step.sample.planar = true;
    };
    if (first) {
        PlanarSettings settings;
        settings.patchSize = std::max(9, int(std::lround(job.patternFraction * w)));
        settings.searchRadius = std::max(2, int(std::lround(job.searchFraction * w / 2)));
        settings.minCorrelation = job.minCorrelation;
        settings.scale = job.allowScale;
        settings.rotation = job.allowRotation;
        settings.shear = job.allowShear;
        settings.perspective = job.allowPerspective;
        if (job.shapeMask) {
            // Only part of the grid lies inside a free shape, and things pass in front of it.
            settings.gridSize = 11;
            settings.minInlierFraction = 0.2;
        }
        run.planarTracker = PlanarTracker(settings);
        Quad q;
        for (size_t i = 0; i < 4; ++i)
            q[i] = toPixels(job.startCorners[2 * i], job.startCorners[2 * i + 1], w, h);
        if (!run.planarTracker.reset(gray, q, mask)) {
            step.outcome = TrackOutcome::Lost;
            step.reason = QObject::tr("The region has no detail to follow. Move the corners "
                                      "onto a textured, fully visible surface.");
            return;
        }
        store(q);
        step.sample.correlation = 1.0;
        return;
    }
    const PlanarResult r = run.planarTracker.track(gray, mask);
    step.sample.correlation = r.correlation;
    if (!r.ok) {
        step.outcome = TrackOutcome::Lost;
        step.reason = QObject::tr("The surface was lost.");
        return;
    }
    run.motion = r.motion;
    store(r.corners);
}

void TrackerRunner::runMesh(Run& run, const GrayImage& gray, bool first, Step& step)
{
    const double w = gray.width, h = gray.height;
    const TrackJob& job = run.job;
    auto store = [&](const std::vector<Vec2>& points) {
        step.sample.mesh.clear();
        for (const Vec2& p : points) {
            step.sample.mesh.push_back((p.x + 0.5) / w);
            step.sample.mesh.push_back(1.0 - (p.y + 0.5) / h);
        }
        step.sample.u = step.sample.mesh.empty() ? 0.5 : step.sample.mesh[0];
        step.sample.v = step.sample.mesh.empty() ? 0.5 : step.sample.mesh[1];
    };
    if (first) {
        MeshSettings settings;
        settings.cols = job.meshCols;
        settings.rows = job.meshRows;
        settings.patchSize = std::max(9, int(std::lround(job.patternFraction * w)));
        settings.searchSize
            = std::max(settings.patchSize, int(std::lround(job.searchFraction * w)));
        settings.minCorrelation = std::min(job.minCorrelation, 0.6);
        settings.smoothing = job.meshSmoothing;
        run.meshTracker = MeshTracker(settings);
        std::vector<Vec2> points;
        for (size_t i = 0; i + 1 < job.startMesh.size(); i += 2)
            points.push_back(toPixels(job.startMesh[i], job.startMesh[i + 1], w, h));
        if (!run.meshTracker.reset(gray, points)) {
            step.outcome = TrackOutcome::Lost;
            step.reason = QObject::tr("The region has no detail to follow. Move it onto a "
                                      "textured, fully visible surface.");
            return;
        }
        store(points);
        step.sample.correlation = 1.0;
        return;
    }
    const MeshResult r = run.meshTracker.track(gray);
    step.sample.correlation = r.correlation;
    if (!r.ok) {
        step.outcome = TrackOutcome::Lost;
        step.reason = QObject::tr("The surface was lost.");
        return;
    }
    store(r.points);
}

void TrackerRunner::onStepDone(quint64 generation)
{
    if (generation != m_generation || !m_running || !m_watcher)
        return; // stopped or restarted meanwhile
    const Step step = m_watcher->result();
    if (step.outcome != TrackOutcome::Finished) {
        end(step.outcome, step.reason);
        return;
    }
    m_samples.push_back(step.sample);
    emit sampleReady(step.sample);
    emit progress(int(m_samples.size()), int(m_total));
    if (step.sample.frame == m_run->job.lastFrame)
        end(TrackOutcome::Finished, {});
    else
        launchStep();
}

void TrackerRunner::end(TrackOutcome outcome, const QString& reason)
{
    m_running = false;
    ++m_generation; // late results of the step in flight are dropped
    m_pending.clear();
    m_pendingMask.clear();
    if (m_watcher) {
        m_watcher->disconnect(this);
        m_watcher->deleteLater();
        m_watcher = nullptr;
    }
    emit finished(outcome, reason);
}

} // namespace kk::tracking
