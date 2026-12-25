// SPDX-License-Identifier: GPL-3.0-or-later
// ExportEstimate implementation, see ExportEstimate.h.
#include "export/ExportEstimate.h"

#include "core/EffectRegistry.h"
#include "core/VideoEffectKeys.h"
#include "core/VideoEffectKeys8.h"
#include "render/TimelineEval.h"

#include <algorithm>
#include <cmath>

namespace kk::exportestimate {

namespace {

constexpr double kWindowSeconds = 4.0; ///< the moving average covers about this much rendering
constexpr int kMinWindowFrames = 8;
constexpr double kTau = 3.0; ///< the shown value follows the raw one with this time constant (s)
constexpr int kMinFramesForEta = 3;
constexpr double kMinSecondsForEta = 0.3;
constexpr int kMinClassSegments = 2; ///< segments of a class before its own rate is trusted
constexpr double kClassKeep = 0.5; ///< share of the old rate when a segment of a class finishes

double clipCost(const ClipData& clip, const Weights& w)
{
    if (!clip.enabled)
        return 0.0;
    double cost = clip.kind == ClipKind::Media    ? w.layer
        : clip.kind == ClipKind::Nested           ? w.nested
        : clip.kind == ClipKind::Adjustment       ? 0.2
                                                  : w.generated;
    const EffectRegistry& registry = EffectRegistry::instance();
    for (const EffectInstance& e : clip.effects) {
        if (!e.enabled)
            continue;
        const EffectDescriptor* d = registry.find(e.type);
        if (e.type == QLatin1String(fxid::BackgroundRemoval)
            || e.type == QLatin1String(fxid::DepthMap) || e.type == QLatin1String(fxid::RackFocus)
            || e.type == QLatin1String(fxid::Relight))
            cost += w.heavyEffect;
        else if (d && d->group == QLatin1String(effectgroups::Key))
            cost += w.keyEffect;
        else
            cost += w.effect;
    }
    cost += w.mask * double(std::count_if(clip.masks.cbegin(), clip.masks.cend(),
                         [](const MaskData& m) { return m.isRenderable(); }));
    if (!clip.grade.isEmpty() || clip.group != 0)
        cost += w.grade;
    if (clip.composition)
        cost += w.composition;
    return cost;
}

} // namespace

std::vector<double> frameCosts(const TimelineData& timeline, int64_t first, int64_t count)
{
    std::vector<double> out(size_t(std::max<int64_t>(0, count)), kMinFrameCost);
    const Weights w;
    for (int64_t i = 0; i < count; ++i) {
        double cost = w.frame;
        for (const TrackData& track : timeline.videoTracks) {
            if (!track.enabled)
                continue;
            const render::TrackFrame tf = render::evaluateTrack(track, first + i);
            if (tf.single) {
                cost += clipCost(*tf.single, w);
            } else if (tf.transition) {
                cost += w.transition;
                if (tf.transition->outgoing)
                    cost += clipCost(*tf.transition->outgoing, w);
                if (tf.transition->incoming)
                    cost += clipCost(*tf.transition->incoming, w);
            }
        }
        out[size_t(i)] = std::max(kMinFrameCost, cost);
    }
    return out;
}

Estimator::Estimator(std::vector<double> frameCosts)
    : m_cost(std::move(frameCosts))
{
    m_prefix.assign(m_cost.size() + 1, 0.0);
    for (size_t i = 0; i < m_cost.size(); ++i) {
        m_cost[i] = std::max(kMinFrameCost, m_cost[i]);
        m_prefix[i + 1] = m_prefix[i] + m_cost[i];
    }
    // About 50 segments: fine enough to tell a keyed passage from a plain one, coarse enough to
    // measure each from many frames.
    m_segmentFrames = std::clamp<int64_t>(int64_t(m_cost.size()) / 50, 1, 250);
}

double Estimator::costBetween(int64_t from, int64_t to) const
{
    from = std::clamp<int64_t>(from, 0, totalFrames());
    to = std::clamp<int64_t>(to, from, totalFrames());
    return m_prefix[size_t(to)] - m_prefix[size_t(from)];
}

int Estimator::classOf(double perFrameCost)
{
    // Half-octave buckets of the average frame cost of a segment.
    return int(std::floor(std::log2(std::max(kMinFrameCost, perFrameCost)) * 2.0));
}

double Estimator::timeAt(int64_t frames) const
{
    // m_history is sorted by frames and seconds; interpolate linearly.
    if (m_history.empty())
        return 0.0;
    const auto it = std::lower_bound(m_history.begin(), m_history.end(), frames,
        [](const Sample& s, int64_t f) { return s.frames < f; });
    if (it == m_history.begin())
        return it->frames > 0 ? it->seconds * double(frames) / double(it->frames) : it->seconds;
    if (it == m_history.end())
        return m_history.back().seconds;
    const Sample& b = *it;
    const Sample& a = *(it - 1);
    if (b.frames == a.frames)
        return b.seconds;
    return a.seconds + (b.seconds - a.seconds) * double(frames - a.frames) / double(b.frames - a.frames);
}

void Estimator::closeSegments(int64_t framesDone, double)
{
    const int64_t segments = (totalFrames() + m_segmentFrames - 1) / m_segmentFrames;
    while (m_nextSegment < segments) {
        const int64_t from = m_nextSegment * m_segmentFrames;
        const int64_t to = std::min(totalFrames(), from + m_segmentFrames);
        if (to > framesDone)
            break;
        const double seconds = timeAt(to) - timeAt(from);
        const double cost = costBetween(from, to);
        if (seconds > 0.0 && cost > 0.0) {
            ClassStats& c = m_classes[classOf(cost / double(to - from))];
            const double perCost = seconds / cost;
            // Mostly the latest segments of the kind: the machine's speed changes over a render.
            c.rate = c.count == 0 ? perCost : kClassKeep * c.rate + (1.0 - kClassKeep) * perCost;
            ++c.count;
            m_allSeconds += seconds;
            m_allCost += cost;
        }
        ++m_nextSegment;
    }
}

double Estimator::computeRaw(int64_t framesDone) const
{
    const int64_t total = totalFrames();
    if (framesDone >= total)
        return 0.0;
    // Seconds per cost unit: the moving average of the last seconds, else everything so far.
    double rate = m_recentRate;
    if (rate <= 0.0)
        rate = m_allCost > 0.0 ? m_allSeconds / m_allCost : 0.0;
    if (rate <= 0.0)
        return -1.0;
    double seconds = 0.0;
    // The frames still to render, a segment at a time (the current one from where it is).
    for (int64_t from = framesDone; from < total;) {
        const int64_t segmentEnd = std::min(total, (from / m_segmentFrames + 1) * m_segmentFrames);
        const int64_t segmentStart = (from / m_segmentFrames) * m_segmentFrames;
        const int64_t segmentLen = std::min(total, segmentStart + m_segmentFrames) - segmentStart;
        const double wholeCost = costBetween(segmentStart, segmentStart + segmentLen);
        const double cost = costBetween(from, segmentEnd);
        double segmentRate = rate;
        const auto it = m_classes.find(classOf(wholeCost / double(std::max<int64_t>(1, segmentLen))));
        if (it != m_classes.end() && it->second.count >= kMinClassSegments) {
            // This kind of segment was rendered before: what it took per cost unit says more
            // than the model, the more segments of its kind there are the more it counts.
            const double n = double(it->second.count);
            const double trust = n / (n + 0.5);
            segmentRate = trust * it->second.rate + (1.0 - trust) * rate;
        }
        seconds += cost * segmentRate;
        from = segmentEnd;
    }
    return seconds;
}

void Estimator::update(int64_t framesDone, double elapsedSeconds)
{
    framesDone = std::clamp<int64_t>(framesDone, 0, totalFrames());
    if (framesDone <= 0 && elapsedSeconds <= 0.0)
        return;
    if (!m_history.empty() && framesDone == m_history.back().frames)
        m_history.back().seconds = elapsedSeconds; // a step of audio only: same frames, later
    else
        m_history.push_back({elapsedSeconds, framesDone});

    // Moving average of the speed in cost units per second over the recent window.
    m_window.push_back({elapsedSeconds, framesDone});
    while (m_window.size() > 2 && m_window.back().seconds - m_window[1].seconds >= kWindowSeconds
        && m_window.back().frames - m_window[1].frames >= kMinWindowFrames)
        m_window.pop_front();
    const Sample& oldest = m_window.front();
    const double dt = elapsedSeconds - oldest.seconds;
    const double dc = costBetween(oldest.frames, framesDone);
    if (dt > 0.0 && dc > 0.0 && framesDone - oldest.frames >= 1)
        m_recentRate = dt / dc;
    closeSegments(framesDone, elapsedSeconds);

    if (framesDone >= totalFrames() && totalFrames() > 0) {
        m_raw = m_shown = 0.0;
        m_lastElapsed = elapsedSeconds;
        m_lastFrames = framesDone;
        return;
    }
    if (framesDone < kMinFramesForEta || elapsedSeconds < kMinSecondsForEta) {
        m_lastElapsed = elapsedSeconds;
        m_lastFrames = framesDone;
        return;
    }
    m_raw = computeRaw(framesDone);
    if (m_raw < 0.0) {
        m_lastElapsed = elapsedSeconds;
        return;
    }
    if (m_shown < 0.0) {
        m_shown = m_raw;
    } else {
        // Count down with the clock, then move part of the way to the new raw value.
        const double dtClock = std::max(0.0, elapsedSeconds - m_lastElapsed);
        const double predicted = std::max(0.0, m_shown - dtClock);
        const double alpha = 1.0 - std::exp(-dtClock / kTau);
        m_shown = predicted + alpha * (m_raw - predicted);
    }
    if (framesDone >= totalFrames())
        m_shown = 0.0;
    m_lastElapsed = elapsedSeconds;
    m_lastFrames = framesDone;
}

} // namespace kk::exportestimate
