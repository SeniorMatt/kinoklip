// SPDX-License-Identifier: GPL-3.0-or-later
// ReframeJob — the analysis behind Smart Reframe (spec section 300): for every chosen clip a
// private timeline that shows only that clip's picture, untransformed (so trims, speed,
// reverse and source rotation are already in it), rendered frame by frame and looked at on a
// worker thread. The GUI thread asks for the pictures; applyResults() writes the keys.
#pragma once

#include "render/RenderTypes.h"
#include "reframe/SmartReframe.h"
#include "reframe/SubjectDetector.h"

#include <QFutureWatcher>
#include <QObject>
#include <QSize>

#include <deque>
#include <functional>
#include <future>
#include <map>
#include <memory>
#include <optional>
#include <vector>

namespace kk {
class Project;
}

namespace kk::reframe {

/// The picture of clip @p clip in source pixels, SAR, rotation and Clip Attributes applied
/// (what the compositor fits into the frame); empty for a clip without one.
[[nodiscard]] QSizeF sourcePixels(const Project& project, const ClipData& clip);

/// What to analyse for one clip.
struct ClipPlan
{
    quint64 clipId = 0;
    std::shared_ptr<const TimelineData> picture; ///< the clip alone, filling the frame
    QSize renderSize;
    int64_t start = 0; ///< first timeline frame
    int64_t count = 0; ///< frames of the clip
    double fps = 25.0;
    ClipSizes sizes;
    /// Reference Point: the clip-local frame the user boxed (-1 = Auto) and the box as
    /// fractions of the picture.
    int64_t referenceFrame = -1;
    QRectF reference;
};

/// Plans clip @p clipId (on a video track) of @p timeline for a @p frame sized picture;
/// @p sourcePx is the clip's picture in source pixels (SAR and rotation applied).
[[nodiscard]] std::optional<ClipPlan> planClip(const TimelineData& timeline, quint64 clipId,
    QSizeF sourcePx, QSize frame, QString* why);

using Results = std::map<quint64, std::vector<FrameAnalysis>>; ///< by clip id

/// Reframes the planned clips of @p timeline from the analysis. Returns the number changed.
int applyResults(TimelineData& timeline, const std::vector<ClipPlan>& plans,
    const Results& results, double calm);

/// Plans every video clip of @p timeline for a @p frame sized timeline and reshapes the data
/// to that size: titles and picture-in-pictures are scaled to stay inside it, the returned
/// plans are the clips to follow the subject in.
[[nodiscard]] std::vector<ClipPlan> planShape(
    const Project& project, const TimelineData& timeline, QSize frame);
/// The second half: @p data (a copy of the analysed timeline) gets the new size, the scaled
/// overlays and the reframed clips.
void applyShape(TimelineData& data, QSize frame, const std::vector<ClipPlan>& plans,
    const Results& results, double calm);

/// Runs the analysis of several clips. Thread-safety: GUI thread only; the pictures are looked
/// at on the thread pool.
class ReframeRunner : public QObject
{
    Q_OBJECT
public:
    /// The picture of a timeline frame (asked on the GUI thread, waited for on a worker).
    using Source = std::function<std::future<RenderedFramePtr>(
        const std::shared_ptr<const TimelineData>& timeline, int64_t frame, QSize size)>;

    explicit ReframeRunner(QObject* parent = nullptr);
    ~ReframeRunner() override;

    /// @p detector may be null (model-free search only).
    bool start(std::vector<ClipPlan> plans, Source source,
        std::shared_ptr<SubjectDetector> detector = {});
    /// Ends the run; finished(false, ...) follows and nothing should be applied.
    void cancel();
    [[nodiscard]] bool isRunning() const { return m_running; }
    [[nodiscard]] const std::vector<ClipPlan>& plans() const { return m_plans; }
    [[nodiscard]] const Results& results() const { return m_results; }

signals:
    void progress(int done, int total);
    /// @p ok false: cancelled (@p reason empty) or failed.
    void finished(bool ok, const QString& reason);

private:
    struct State;
    void requestPictures();
    void launchStep();
    void onStepDone();
    void end(bool ok, const QString& reason);

    std::vector<ClipPlan> m_plans;
    Source m_source;
    std::shared_ptr<SubjectDetector> m_detector;
    std::shared_ptr<State> m_state;
    std::deque<std::shared_ptr<std::future<RenderedFramePtr>>> m_pending;
    QFutureWatcher<bool>* m_watcher = nullptr;
    Results m_results;
    std::vector<int64_t> m_order; ///< clip-local frames in the order they are looked at
    size_t m_plan = 0;
    size_t m_requested = 0;
    size_t m_looked = 0;
    int m_done = 0;
    int m_total = 0;
    bool m_running = false;
};

} // namespace kk::reframe
