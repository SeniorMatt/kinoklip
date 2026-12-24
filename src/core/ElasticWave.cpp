// SPDX-License-Identifier: GPL-3.0-or-later
// ElasticWave — warp point edits and transient detection.
#include "core/ElasticWave.h"

#include "core/EditOps.h"
#include "core/ParamKeys.h"
#include "core/Retime.h"
#include "core/RetimeOps.h"

#include <algorithm>
#include <cmath>

namespace kk::elastic {

namespace {

ClipData* warpClip(TimelineData& data, quint64 clipId)
{
    const auto loc = editops::findClip(data, clipId);
    if (!loc || loc->track.type != TrackType::Audio)
        return nullptr;
    TrackData* track = data.track(loc->track);
    if (track->locked)
        return nullptr;
    ClipData& clip = track->clips[size_t(loc->clipIndex)];
    const bool sound = clip.kind == ClipKind::Media || clip.kind == ClipKind::Nested;
    return sound ? &clip : nullptr;
}

/// Index of the curve key at clip-local @p local, or -1.
qsizetype keyAt(const ClipData& clip, int64_t local)
{
    const AnimatedValue* c = retime::curve(clip);
    return c && c->hasKeyAt(local) ? c->indexOf(local) : -1;
}

} // namespace

bool canWarp(const TimelineData& data, quint64 clipId)
{
    return warpClip(const_cast<TimelineData&>(data), clipId) != nullptr;
}

bool addWarpPoint(TimelineData& data, quint64 clipId, int64_t frame)
{
    ClipData* clip = warpClip(data, clipId);
    if (!clip)
        return false;
    const int64_t local = frame - clip->start;
    if (local <= 0 || local >= clip->duration || keyAt(*clip, local) >= 0)
        return false;
    retimeops::ensureCurve(*clip);
    Keyframe k;
    k.frame = local;
    k.value = retime::position(*clip, double(local));
    applyInterp(k, Interp::Linear);
    clip->retime.values[keys::RetimeFrame].putKey(k);
    clip->pitchCorrection = true;
    return true;
}

int64_t moveWarpPoint(TimelineData& data, quint64 clipId, int64_t pointLocal, int64_t deltaFrames)
{
    ClipData* clip = warpClip(data, clipId);
    if (!clip || deltaFrames == 0 || pointLocal <= 0 || pointLocal >= clip->duration
        || keyAt(*clip, pointLocal) < 0)
        return 0;
    retimeops::ensureCurve(*clip);
    AnimatedValue& curve = clip->retime.values[keys::RetimeFrame];
    const qsizetype i = curve.indexOf(pointLocal);
    if (i <= 0 || i + 1 >= curve.keys.size())
        return 0;
    const Keyframe prev = curve.keys[i - 1], next = curve.keys[i + 1];
    Keyframe point = curve.keys[i];
    int64_t lo = prev.frame + 1, hi = next.frame - 1;
    // Each side keeps its source; its length decides the speed.
    const double left = point.value - prev.value, right = next.value - point.value;
    if (left > 0) {
        lo = std::max(lo, prev.frame + int64_t(std::ceil(left / kMaxSpeed - 1e-9)));
        hi = std::min(hi, prev.frame + int64_t(std::floor(left / kMinSpeed + 1e-9)));
    }
    if (right > 0) {
        lo = std::max(lo, next.frame - int64_t(std::floor(right / kMinSpeed + 1e-9)));
        hi = std::min(hi, next.frame - int64_t(std::ceil(right / kMaxSpeed - 1e-9)));
    }
    // A side already outside the range (a faster speed set before) does not make it jump.
    lo = std::min(lo, pointLocal);
    hi = std::max(hi, pointLocal);
    const int64_t to = std::clamp(pointLocal + deltaFrames, lo, hi);
    if (to == pointLocal)
        return 0;
    curve.removeKey(pointLocal);
    point.frame = to;
    curve.putKey(point);
    clip->pitchCorrection = true;
    return to - pointLocal;
}

bool removeWarpPoint(TimelineData& data, quint64 clipId, int64_t pointLocal)
{
    ClipData* clip = warpClip(data, clipId);
    if (!clip || pointLocal <= 0 || pointLocal >= clip->duration || keyAt(*clip, pointLocal) < 0)
        return false;
    retimeops::ensureCurve(*clip);
    clip->retime.values[keys::RetimeFrame].removeKey(pointLocal);
    retimeops::simplifyCurve(*clip);
    return true;
}

bool clearWarpPoints(TimelineData& data, quint64 clipId)
{
    const ClipData* clip = warpClip(data, clipId);
    if (!clip)
        return false;
    bool any = false;
    for (int64_t local : retime::speedPoints(*clip))
        any |= removeWarpPoint(data, clipId, local);
    return any;
}

double localFrameOfSource(const ClipData& clip, double sourceUs, Rational fps)
{
    const double frameUs = retime::frameUs(fps);
    if (frameUs <= 0)
        return -1.0;
    // The retime position wanted; R only rises on a forward clip, so halve the range.
    const double want = retime::position(clip, 0.0) + (sourceUs - double(clip.sourceInUs)) / frameUs;
    double a = 0.0, b = double(clip.duration);
    if (want < retime::position(clip, a) || want > retime::position(clip, b))
        return -1.0;
    for (int i = 0; i < 40; ++i) {
        const double m = 0.5 * (a + b);
        (retime::position(clip, m) < want ? a : b) = m;
    }
    return 0.5 * (a + b);
}

std::vector<int> findTransients(const float* peaks, int count)
{
    constexpr int kBefore = 8; // 40 ms of "just before"
    constexpr int kApart = 16; // 80 ms
    float top = 0.0f;
    for (int i = 0; i < count; ++i)
        top = std::max(top, peaks[i]);
    const float jump = std::max(0.03f, 0.2f * top);
    std::vector<int> out;
    float sum = 0.0f;
    for (int i = 0; i < count; ++i) {
        const int n = std::min(i, kBefore);
        const float before = n > 0 ? sum / float(n) : 0.0f;
        if (peaks[i] - before >= jump && peaks[i] > 1.8f * before
            && (out.empty() || i - out.back() >= kApart))
            out.push_back(i);
        sum += peaks[i];
        if (i >= kBefore)
            sum -= peaks[i - kBefore];
    }
    return out;
}

} // namespace kk::elastic
