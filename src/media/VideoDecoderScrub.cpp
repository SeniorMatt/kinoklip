// SPDX-License-Identifier: GPL-3.0-or-later
// VideoDecoder::decodeFrameNear(): scrubbing. A frame far from its keyframe costs decoding every
// frame before it, so a dragged playhead outruns the decoder and the viewer stands still. This
// decodes towards the frame as usual but gives up when the caller has waited long enough, and
// hands out the picture reached so far. No work is lost: the next request goes on from there.
#include "media/VideoDecoderImpl.h"

#include <algorithm>

namespace kk::media {

using namespace detail;

namespace {
/// A request this far (or less) below the reverse cache continues it (VideoDecoderReverse.cpp).
constexpr int64_t kScrubGapUs = 500'000;

/// The frame of @p list (ascending) shown at @p ts, or nullptr.
std::shared_ptr<const VideoFrame> cachedAt(const std::vector<CachedFrame>& list, int64_t ts)
{
    auto it = std::upper_bound(
        list.begin(), list.end(), ts, [](int64_t value, const CachedFrame& f) { return value < f.ts; });
    if (it == list.begin())
        return nullptr;
    --it;
    return ts < it->endTs ? it->video : nullptr;
}
} // namespace

std::shared_ptr<const VideoFrame> VideoDecoder::Impl::nearFrame(
    int64_t ts, const std::function<bool()>& hurry, bool* exact)
{
    *exact = true;
    const bool walking = noteRequest(ts);
    strideTs = 0; // a hand never moves in even steps: keep every frame
    if (auto hit = reverseAt(ts))
        return hit;
    if (isCurrent(ts))
        return currentVideoFrame();

    // Never give up before there is a picture to show and one more frame is decoded (each request
    // gets nearer); always once the stretch has this frame.
    const int64_t decodedBefore = decodedFrames;
    const std::function<bool()> stop = [&] {
        if (!cur)
            return false;
        if (!revExt.empty() && ts >= revExt.front().ts && ts < revExt.back().endTs)
            return true;
        return decodedFrames > decodedBefore && hurry();
    };

    // A stretch decoded for an earlier position of a backward drag may hold this one already, or
    // reach it soon: the decoder comes up from the keyframe while the hand comes down.
    bool covered = false;
    if (revExtTarget != AV_NOPTS_VALUE && ts <= revExtTarget) {
        if (auto hit = cachedAt(revExt, ts))
            return hit;
        covered = revExt.empty() ? ts >= collectFromTs : ts > revExt.back().ts;
    }
    if (reverseCacheEnabled() && (walking || covered)) {
        const int64_t gap = av_rescale_q(kScrubGapUs, kMicrosecondsTb, stream->time_base);
        const bool below = !rev.empty() && ts < rev.front().ts && rev.front().ts - ts <= gap;
        if (!covered && !below)
            dropReverse();
        const int64_t target = covered ? revExtTarget : below ? rev.front().ts - 1 : ts;
        sliceStop = &stop;
        const Extend result = extendReverse(target, reverseFrameLimit(), 0);
        sliceStop = nullptr;
        if (result == Extend::Done) {
            if (auto hit = reverseAt(ts))
                return hit;
            // A keyframe between the wish and the stretch: the next request goes below it.
            *exact = false;
            return rev.empty() ? nullptr : rev.front().video;
        }
        if (result == Extend::Paused) {
            if (auto hit = cachedAt(revExt, ts))
                return hit;
            *exact = false;
            return currentVideoFrame();
        }
        backSteps = 0; // the stretch failed: the plain way below
    }

    if (!rev.empty() || !revExt.empty() || revExtTarget != AV_NOPTS_VALUE)
        dropReverse(); // moved forward or jumped: the walk is over
    stopCheck = &stop;
    stopped = false;
    const bool ok = position(ts, Accuracy::Exact);
    const bool paused = stopped;
    stopCheck = nullptr;
    stopped = false;
    if (paused) {
        *exact = false;
        resumeTs = ts; // the same frame asked for again goes on from here
        return currentVideoFrame();
    }
    return ok ? currentVideoFrame() : nullptr;
}

std::shared_ptr<const VideoFrame> VideoDecoder::decodeFrameNear(
    int64_t timeUs, const std::function<bool()>& hurry, bool* exact)
{
    Impl& d = *m_impl;
    bool isExact = true;
    std::shared_ptr<const VideoFrame> frame;
    if (d.isOpen && !d.isStill && !d.frameList && hurry) {
        const int64_t us = std::max<int64_t>(timeUs, 0);
        if (!d.readAhead.empty())
            frame = d.readAheadAt(us);
        if (!frame)
            frame = d.nearFrame(std::max(d.frameTsAt(us), d.firstFrameTs), hurry, &isExact);
    }
    if (frame) {
        d.lastReturnedUs = frame->ptsUs;
    } else {
        isExact = true;
        frame = decodeFrame(timeUs); // stills, image sequences, and every failure
    }
    if (exact)
        *exact = isExact;
    return frame;
}

} // namespace kk::media
