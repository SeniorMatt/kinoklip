// SPDX-License-Identifier: GPL-3.0-or-later
// VideoDecoderReverse — the reverse cache of VideoDecoder (spec 143). Frames can only be decoded
// forward from a keyframe, so a request that moves backwards used to seek and decode a whole GOP
// for every single frame. When the requests walk backwards the decoder instead decodes one
// stretch [keyframe .. target] forward once, keeps its last frames (as VideoFrames, in whatever
// form the decoder hands them out, hardware frames downloaded) and answers the following requests
// from them. When the stretch is used up, the one before it is decoded the same way; the playback
// engine's decode-ahead (prefetchReverse()) does that in small slices before it is needed.
#include "core/MemoryBudget.h"
#include "media/MediaLog.h"
#include "media/VideoDecoderImpl.h"

#include <QElapsedTimer>

extern "C" {
#include <libavutil/imgutils.h>
}

#include <algorithm>
#include <functional>
#include <iterator>
#include <limits>

namespace kk::media {

using namespace detail;

namespace {

/// A request this far (or less) behind the last one still belongs to the same backward walk
/// (a J shuttle at 8x steps 8 frames, a scrub drag a few more).
constexpr int64_t kWalkStepUs = 2'000'000;
/// A request this far (or less) below the cache continues it; further away it starts a new one.
constexpr int64_t kGapUs = 500'000;
/// Memory of one stretch. The cache holds up to two stretches and the one being decoded below it
/// is a third: about 290 MB for 1080p, never fewer than kMinFrames per stretch.
constexpr int64_t kStretchBytes = 96LL << 20;
constexpr int64_t kMinStretchBytes = 32LL << 20;
constexpr size_t kMinFrames = 24;
constexpr size_t kMaxFrames = 120;

/// KINOKLIP_REVERSE_CACHE=off: the old behaviour (a seek for every backward frame), for
/// measurements and for finding out whether a problem comes from the cache.
bool reverseEnabled()
{
    static const bool on = qEnvironmentVariable("KINOKLIP_REVERSE_CACHE") != QLatin1String("off");
    return on;
}

} // namespace

bool VideoDecoder::Impl::reverseCacheEnabled()
{
    return reverseEnabled();
}

size_t VideoDecoder::Impl::reverseFrameLimit() const
{
    // The size of a decoded picture in the stream's own format (NV12 / P010 downloads have the
    // same size as their planar relatives); 1.5 bytes a pixel when FFmpeg does not know it.
    int64_t frameBytes = av_image_get_buffer_size(
        AVPixelFormat(stream->codecpar->format), info.width, info.height, 32);
    if (frameBytes <= 0) {
        frameBytes = int64_t(info.width) * info.height * 3 / 2;
    }
    frameBytes = std::max<int64_t>(1, frameBytes);
    // A sped-up walk (strideTs) keeps only the frames that are asked for, so twice the memory
    // holds a whole GOP of them: it is decoded once instead of two or three times.
    const int64_t budget
        = membudget::scaledBytes(kStretchBytes, kMinStretchBytes) * (strideTs > 0 ? 2 : 1);
    return std::clamp<size_t>(
        size_t(budget / frameBytes), kMinFrames, strideTs > 0 ? 2 * kMaxFrames : kMaxFrames);
}

bool VideoDecoder::Impl::noteRequest(int64_t ts)
{
    if (lastRequestTs != AV_NOPTS_VALUE) {
        if (ts < lastRequestTs) {
            const int64_t step = av_rescale_q(kWalkStepUs, kMicrosecondsTb, stream->time_base);
            const int64_t delta = lastRequestTs - ts;
            backSteps = delta <= step ? backSteps + 1 : 0;
            // The same step twice in a row, at least two frames: a sped-up clip. Playback going
            // backwards (reverseAhead) trusts the first step: the first stretch has to be sized.
            const int64_t tolerance = std::max<int64_t>(1, frameStepTs / 16);
            const int needed = reverseAhead ? 1 : 2;
            const bool equal
                = lastStepTs == 0 ? reverseAhead : std::abs(delta - lastStepTs) <= tolerance;
            if (backSteps >= needed && !strideBlocked && delta >= frameStepTs + frameStepTs / 2
                && equal) {
                strideTs = delta;
            } else if (backSteps >= needed && lastStepTs != 0 && !equal) {
                strideTs = 0; // uneven steps: every frame may be asked for
            }
            lastStepTs = delta;
        } else if (ts > lastRequestTs) {
            backSteps = 0;
        }
        if (backSteps == 0) {
            strideTs = 0;
            lastStepTs = 0;
            strideBlocked = false;
        }
    }
    lastRequestTs = ts;
    return backSteps >= 1;
}

std::shared_ptr<const VideoFrame> VideoDecoder::Impl::reverseAt(int64_t ts) const
{
    if (revSkipNonReference && !skipNonReference) {
        return nullptr; // decoded in catch-up mode (frames missing), not the frames asked for
    }
    auto it = std::upper_bound(rev.begin(), rev.end(), ts,
        [](int64_t value, const CachedFrame& f) { return value < f.ts; });
    if (it == rev.begin()) {
        return nullptr;
    }
    --it;
    return ts < it->endTs ? it->video : nullptr;
}

std::shared_ptr<const VideoFrame> VideoDecoder::Impl::reverseAtRounded(int64_t ts) const
{
    if (auto hit = reverseAt(ts)) {
        return hit;
    }
    if (strideTs <= 0) {
        return nullptr;
    }
    // A sped-up walk: a request that rounds to a tick or two before the start of a frame asks for
    // that frame; the frame before it was skipped. Only requests within 1/16 frame of its start.
    const int64_t margin = std::max<int64_t>(1, frameStepTs / 16);
    auto it = std::upper_bound(rev.begin(), rev.end(), ts + margin,
        [](int64_t value, const CachedFrame& f) { return value < f.ts; });
    if (it == rev.begin()) {
        return nullptr;
    }
    --it;
    return it->ts > ts ? it->video : nullptr;
}

void VideoDecoder::Impl::stopAhead()
{
    if (ahead.thread.joinable()) {
        ahead.cancel = true;
        ahead.thread.join();
    }
    ahead.running = false;
    ahead.done = false;
    ahead.cancel = false;
    ahead.ok = false;
    if (ahead.dec) {
        ahead.dec->m_impl->dropReverse();
    }
}

void VideoDecoder::Impl::startAhead(int64_t target, size_t limit, bool initial)
{
    if (ahead.running) {
        return;
    }
    if (!ahead.dec) {
        ahead.dec = std::make_unique<VideoDecoder>();
        ahead.dec->setThreadCount(threadCount);
        ahead.dec->setExportDecode(exportDecode);
        if (hwOverride) {
            ahead.dec->setHwAccel(*hwOverride);
        }
    }
    ahead.running = true;
    ahead.done = false;
    ahead.ok = false;
    ahead.cancel = false;
    ahead.initial = initial;
    const QString path = info.path;
    const int64_t stride = strideTs;
    const int64_t anchor = lastRequestTs;
    ahead.thread = std::thread([this, path, target, limit, stride, anchor] {
        VideoDecoder& dec = *ahead.dec;
        bool ok = dec.isOpen() || dec.open(path);
        if (ok) {
            Impl& h = *dec.m_impl;
            h.dropReverse();
            h.strideTs = stride;
            h.lastRequestTs = anchor;
            h.cancel = &ahead.cancel;
            ok = h.extendReverse(target, limit, 3'600'000) == Extend::Done;
            h.cancel = nullptr;
        }
        ahead.ok = ok;
        ahead.done = true;
    });
}

void VideoDecoder::Impl::mergeAhead(bool wait)
{
    if (!ahead.running || (!wait && !ahead.done)) {
        return;
    }
    ahead.thread.join();
    ahead.running = false;
    Impl& h = *ahead.dec->m_impl;
    const bool contiguous = ahead.initial
        ? rev.empty()
        : (!rev.empty() && h.rev.back().endTs >= rev.front().ts);
    if (ahead.ok && !h.rev.empty() && contiguous && !h.revSkipNonReference
        && !revSkipNonReference) {
        if (ahead.initial) {
            rev = std::move(h.rev);
        } else {
            rev.insert(rev.begin(), std::make_move_iterator(h.rev.begin()),
                std::make_move_iterator(h.rev.end()));
        }
        h.rev.clear();
        const size_t keep = 2 * reverseFrameLimit();
        while (rev.size() > keep && rev.back().ts > lastRequestTs) {
            rev.pop_back();
        }
        kickAhead(); // the next stretch starts at once: it has the whole time this one lasts
    } else {
        h.dropReverse();
    }
}

void VideoDecoder::Impl::dropReverse()
{
    stopAhead();
    std::vector<CachedFrame>().swap(rev);
    std::vector<CachedFrame>().swap(revExt);
    revExtTarget = AV_NOPTS_VALUE;
    resumeTs = AV_NOPTS_VALUE;
    collecting = nullptr;
}

bool VideoDecoder::Impl::holdsRequestedTime(int64_t pts, int64_t endTs) const
{
    // The asked-for times are lastRequestTs - k * strideTs; is one of them in [pts, endTs)?
    auto floorDiv = [](int64_t a, int64_t b) { return a >= 0 ? a / b : -((-a + b - 1) / b); };
    return floorDiv(lastRequestTs - pts, strideTs) > floorDiv(lastRequestTs - endTs, strideTs);
}

void VideoDecoder::Impl::collectCurrent(int64_t endTs, bool force)
{
    if (!collecting || !cur) {
        return;
    }
    if (!force && strideTs > 0 && lastRequestTs != AV_NOPTS_VALUE
        && !holdsRequestedTime(cur.pts, endTs)) {
        return; // nobody asks for this frame: no copy, no memory
    }
    std::shared_ptr<const VideoFrame> video = currentVideoFrame();
    if (video && video->dmabuf) {
        // A cache of GPU surfaces would starve the decoder's pool: keep the system memory copy.
        video = video->dmabuf->download();
    }
    if (!video) {
        collecting = nullptr; // a hardware failure: position() falls back, the stretch is dropped
        return;
    }
    collecting->push_back({cur.pts, endTs, std::move(video)});
    if (collecting->size() > collectCap) {
        collecting->erase(collecting->begin());
    }
}

VideoDecoder::Impl::Extend VideoDecoder::Impl::extendReverse(
    int64_t target, size_t cap, int budgetMs)
{
    if (target < firstFrameTs) {
        return Extend::Failed;
    }
    if (revExtTarget != target) {
        revExt.clear();
        revExtTarget = target;
        resumeTs = AV_NOPTS_VALUE;
        revExtSkipNonReference = false;
    }
    revExtSkipNonReference = revExtSkipNonReference || skipNonReference;
    QElapsedTimer timer;
    timer.start();
    const std::atomic<bool>* const cancelFlag = cancel;
    const std::function<bool()> stop = [&] {
        return (cancelFlag && cancelFlag->load()) || (budgetMs > 0 && timer.elapsed() >= budgetMs)
            || (sliceStop && (*sliceStop)());
    };
    const std::function<bool()>* const savedStop = stopCheck;
    stopCheck = (budgetMs > 0 || cancelFlag || sliceStop) ? &stop : nullptr;
    stopped = false;
    collecting = &revExt;
    collectCap = cap;
    collectFromTs = target - int64_t(cap) * std::max(frameStepTs, strideTs);

    const bool ok = position(target, Accuracy::Exact);
    const bool paused = stopped;
    stopCheck = savedStop;
    stopped = false;
    if (paused) {
        collecting = nullptr;
        resumeTs = target; // the next slice goes on from here instead of seeking again
        return Extend::Paused;
    }
    if (ok && collecting && cur) {
        const int64_t endTs = next ? next.pts : (eof ? std::numeric_limits<int64_t>::max() : -1);
        if (endTs >= 0) {
            collectCurrent(endTs, true);
        }
    }
    const bool complete = ok && collecting == &revExt && !revExt.empty()
        && revExt.back().ts == cur.pts && (rev.empty() || revExt.back().endTs >= rev.front().ts);
    collecting = nullptr;
    resumeTs = AV_NOPTS_VALUE;
    revExtTarget = AV_NOPTS_VALUE;
    if (!complete) {
        revExt.clear();
        return Extend::Failed;
    }
    qCDebug(lcMedia) << "reverse cache" << static_cast<const void*>(this) << ": stretch of" << revExt.size() << "frames ending at"
                     << tsToUs(target) << "us" << (budgetMs > 0 ? "(ahead)" : "(requested)")
                     << timer.elapsed() << "ms";
    revExt.insert(revExt.end(), std::make_move_iterator(rev.begin()),
        std::make_move_iterator(rev.end()));
    revSkipNonReference = (revSkipNonReference && !rev.empty()) || revExtSkipNonReference;
    rev = std::move(revExt);
    revExt.clear();
    // Frames above the playhead are the first to go; the ones at and below it are never dropped.
    const size_t keep = std::max(cap, 2 * reverseFrameLimit());
    while (rev.size() > keep && rev.back().ts > lastRequestTs) {
        rev.pop_back();
    }
    return Extend::Done;
}

std::shared_ptr<const VideoFrame> VideoDecoder::Impl::reverseFrame(int64_t ts)
{
    if (!reverseEnabled() || stopCheck) {
        return nullptr;
    }
    if (auto hit = reverseAtRounded(ts)) {
        noteRequest(ts);
        return hit;
    }
    if (!noteRequest(ts)) {
        if (!rev.empty() || !revExt.empty()) {
            dropReverse(); // moved forward or jumped: the walk is over
        }
        return nullptr;
    }
    if (isCurrent(ts)) {
        return nullptr;
    }
    // Playback (the decode-ahead started the helper): the helper is decoding exactly the stretch
    // below the cache. The render thread never waits for it: it shows the lowest frame the cache
    // has (the nearest one), and the stretch is there a few frames later.
    mergeAhead(false);
    if (auto hit = reverseAtRounded(ts)) {
        return hit;
    }
    if (reverseExact && ahead.running && !rev.empty() && ts < rev.front().ts) {
        // An export: the helper is decoding the stretch this frame is in. Wait for it (the
        // exact frame is needed); what is left of the walk when it fails is decoded below.
        mergeAhead(true);
        if (auto hit = reverseAtRounded(ts)) {
            return hit;
        }
    }
    if (ahead.running && !reverseExact && !rev.empty() && ts < rev.front().ts) {
        return rev.front().video;
    }
    if (reverseAhead && rev.empty() && !skipNonReference) {
        // The first stretch of a walk: the helper decodes it, the current frame stays on screen.
        if (!ahead.running) {
            startAhead(ts, reverseFrameLimit(), true);
        }
        if (ahead.running) {
            if (auto current = currentVideoFrame()) {
                return current;
            }
        }
    }
    if (reverseAhead && strideTs > 0 && !rev.empty() && ts >= rev.front().ts) {
        // Playback: a frame the stretch skipped (the steps are not perfectly even): show the
        // kept frame before it instead of dropping the cache and decoding on the render thread.
        auto it = std::upper_bound(rev.begin(), rev.end(), ts,
            [](int64_t value, const CachedFrame& f) { return value < f.ts; });
        if (it != rev.begin()) {
            return std::prev(it)->video;
        }
    }
    if (strideTs > 0 && !rev.empty() && ts >= rev.front().ts) {
        // The walk asked for a frame the stretch skipped (the steps are not as even as they
        // looked): keep every frame from now on.
        strideBlocked = true;
        strideTs = 0;
        dropReverse();
    }
    if (!rev.empty() && revSkipNonReference && !skipNonReference) {
        dropReverse();
    }
    const size_t limit = reverseFrameLimit();
    const int64_t gap = av_rescale_q(kGapUs, kMicrosecondsTb, stream->time_base);
    if (!rev.empty() && (ts >= rev.front().ts || rev.front().ts - ts > gap)) {
        dropReverse();
    }
    Extend result = rev.empty() ? extendReverse(ts, limit, 0)
                                : extendReverse(rev.front().ts - 1, limit, 0);
    // A request several frames below the cache (a sped-up clip) can lie below the new stretch
    // too when that one is short (a keyframe is close): go on with the next stretch.
    for (int more = 0; result == Extend::Done && !rev.empty() && ts < rev.front().ts && more < 8;
         ++more) {
        result = extendReverse(rev.front().ts - 1, limit, 0);
    }
    if (result != Extend::Done) {
        dropReverse();
        backSteps = 0;
        return nullptr;
    }
    return reverseAtRounded(ts);
}

void VideoDecoder::Impl::kickAhead()
{
    if (!isOpen || isStill || frameList || !reverseEnabled() || stopCheck || backSteps < 1
        || rev.empty() || lastRequestTs == AV_NOPTS_VALUE || ahead.running
        || (revSkipNonReference && !skipNonReference)) {
        return;
    }
    const size_t limit = reverseFrameLimit();
    const auto playhead = std::upper_bound(rev.begin(), rev.end(), lastRequestTs,
        [](int64_t value, const CachedFrame& f) { return value < f.ts; });
    const size_t below = size_t(playhead - rev.begin());
    if (below >= limit + limit / 4) {
        return; // plenty left below the playhead
    }
    const int64_t target = rev.front().ts - 1;
    if (target < firstFrameTs) {
        return; // the start of the file
    }
    startAhead(target, limit);
}

void VideoDecoder::prefetchReverse(int /*budgetMs*/)
{
    // Called after every reverse frame (the renderer's decode-ahead); it only hands work to the
    // helper thread and takes its finished stretch, so it returns at once.
    Impl& d = *m_impl;
    if (!d.reverseAhead && !d.reverseExact) {
        return;
    }
    d.mergeAhead(false);
    d.kickAhead();
}

void VideoDecoder::setReverseAhead(bool on)
{
    m_impl->reverseAhead = on;
}

void VideoDecoder::setReverseExact(bool on)
{
    m_impl->reverseExact = on;
}

void VideoDecoder::releaseReverseCache()
{
    m_impl->dropReverse();
    m_impl->backSteps = 0;
}

int VideoDecoder::reverseCachedFrames() const
{
    return int(m_impl->rev.size());
}

} // namespace kk::media
