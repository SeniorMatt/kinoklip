// SPDX-License-Identifier: GPL-3.0-or-later
// FrameScheduler — look-ahead requests, frame dropping and scrub coalescing.
#include "playback/FrameScheduler.h"

#include <algorithm>
#include <chrono>

namespace kk {

namespace {
/// Weight of the newest sample in the render-time moving average (~ last 10 frames).
constexpr double kRenderMsSmoothing = 0.1;
/// Samples above this multiple of the average are clamped to it.
constexpr double kOutlierFactor = 3.0;
} // namespace

FrameScheduler::FrameScheduler(RenderFn render)
    : m_render(std::move(render))
    , m_cancel(std::make_shared<std::atomic<bool>>(false))
    , m_prepareCancel(std::make_shared<std::atomic<bool>>(false))
{ }

void FrameScheduler::cancelPrepare()
{
    m_prepareCancel->store(true, std::memory_order_relaxed);
    m_prepareCancel = std::make_shared<std::atomic<bool>>(false);
    m_hasPrepareEdge = false;
}

void FrameScheduler::cancelOutstanding()
{
    // Requests still queued on the render thread are skipped; a new flag for new requests.
    m_cancel->store(true, std::memory_order_relaxed);
    m_cancel = std::make_shared<std::atomic<bool>>(false);
}

void FrameScheduler::setParams(const RenderParams& params, bool discardPending)
{
    // Other clips or files: what the look-ahead is preparing may no longer come.
    if (params.timeline != m_params.timeline || params.media != m_params.media
        || params.proxies != m_params.proxies || params.renderCache != m_params.renderCache) {
        cancelPrepare();
    }
    m_params = params;
    if (!discardPending) {
        return;
    }
    // Playback frames in flight were made for the old parameters: discard them. (A still in
    // flight is kept: pollStill() re-issues the pending wish with the new parameters.)
    bool cancel = false;
    for (Entry& e : m_entries) {
        if (!check(e)) {
            m_zombies.push_back(std::move(e.future));
            cancel = true;
        }
    }
    m_entries.clear();
    if (cancel && !m_stillActive) {
        cancelOutstanding();
    }
}

std::future<RenderedFramePtr> FrameScheduler::issue(
    int64_t frame, bool catchUp, int nearAfterMs, std::shared_ptr<const std::atomic<bool>> hurry)
{
    RenderRequest request;
    request.nearAfterMs = nearAfterMs;
    request.hurry = std::move(hurry);
    request.timeline = m_params.timeline;
    request.burnIn = true; // the viewer
    request.media = m_params.media;
    request.proxies = m_params.proxies;
    request.renderCache = m_params.renderCache;
    request.bypassGrades = m_params.bypassGrades;
    request.dynamicZoom = m_params.dynamicZoom;
    request.frame = frame;
    request.catchUp = catchUp;
    request.realtime = true;
    if (m_params.compNode) {
        CompositionNodeView view = *m_params.compNode;
        view.compFrame = std::clamp<int64_t>(frame - m_params.compStart, 0,
            std::max<int64_t>(0, m_params.compLength - 1));
        request.compositionNode = view;
        request.frame = frame;
        request.subtitles = false;
    }
    request.outSize = m_params.outSize;
    request.quality = m_params.quality;
    request.outputs = m_params.outputs;
    request.cancelled = m_cancel;
    ++m_issued;
    return m_render(std::move(request));
}

bool FrameScheduler::check(Entry& e)
{
    if (e.ready) {
        return true;
    }
    if (!e.future.valid()
        || e.future.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
        return false;
    }
    e.result = e.future.get();
    e.ready = true;
    return true;
}

void FrameScheduler::reapZombies()
{
    m_zombies.erase(std::remove_if(m_zombies.begin(), m_zombies.end(),
                        [](std::future<RenderedFramePtr>& f) {
                            return !f.valid()
                                || f.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
                        }),
        m_zombies.end());
}

int FrameScheduler::inFlight()
{
    reapZombies();
    int count = int(m_zombies.size());
    for (Entry& e : m_entries) {
        count += check(e) ? 0 : 1;
    }
    if (m_stillActive && !check(m_still)) {
        ++count;
    }
    return count;
}

bool FrameScheduler::busy()
{
    return inFlight() > 0 || m_hasPendingStill || (m_stillActive && m_still.ready);
}

int FrameScheduler::prefetch(const std::vector<FrameSlot>& wanted)
{
    int issued = 0;
    int unfinished = inFlight();
    for (const FrameSlot& slot : wanted) {
        if (unfinished >= m_maxInFlight) {
            break;
        }
        const int64_t key = slot.key;
        const bool known = std::any_of(
            m_entries.begin(), m_entries.end(), [key](const Entry& e) { return e.key == key; });
        if (known || slot.frame < 0) {
            continue;
        }
        Entry e;
        e.key = slot.key;
        e.frame = slot.frame;
        e.future = issue(slot.frame, slot.catchUp);
        m_entries.push_back(std::move(e));
        ++unfinished;
        ++issued;
    }
    return issued;
}

bool FrameScheduler::newestRequestedKey(int direction, int64_t* key) const
{
    const int dir = direction >= 0 ? 1 : -1;
    bool found = false;
    for (const Entry& e : m_entries) {
        if (!found || (e.key - *key) * dir > 0) {
            *key = e.key;
            found = true;
        }
    }
    return found;
}

std::vector<int64_t> lookAheadKeys(const LookAhead& in, bool* catchUp)
{
    if (catchUp)
        *catchUp = false;
    std::vector<int64_t> keys;
    keys.reserve(size_t(in.count));
    if (in.sequential && in.rate == 1.0) {
        // The lead only helps a start (nothing in flight yet); a catch-up jump to the clock
        // plus the lead would decode that many extra frames only to hold them.
        const int64_t clockKey = int64_t(std::floor(in.unwrapped)) + (in.haveNewest ? 0 : in.lead);
        int64_t first = clockKey;
        if (in.haveNewest) {
            const int64_t late = in.dueKey - (in.newest + 1);
            if (late <= 5 * in.maxLateFrames)
                first = in.newest + 1;
            // Behind by more than half the limit: skip the frames nothing refers to until the
            // lag is gone; beyond twice the limit even that was not enough: jump to the clock.
            if (catchUp)
                *catchUp = late > in.maxLateFrames / 2;
        }
        // Never further ahead of the clock than the other mode looks (count intervals plus the
        // lead): a renderer faster than real time (slow motion, light clips) finishes every
        // request at once, and finished ones are not "in flight", so without this limit one
        // frame per tick was requested and held, endlessly, until the clock caught up (issue #8:
        // dozens of output textures held at once).
        const int64_t horizon = int64_t(std::floor(in.unwrapped)) + in.lead + in.count - 1;
        if (first > horizon)
            return keys;
        const int64_t last = std::max(first, std::min(clockKey + in.count - 1, horizon));
        for (int i = 0; i < in.count && first + i <= last; ++i)
            keys.push_back(first + i);
        return keys;
    }
    int64_t previous = INT64_MIN;
    for (int k = in.lead; k < in.lead + in.count; ++k) {
        const int64_t key = int64_t(std::floor(in.unwrapped + in.rate * k));
        if (key != previous) // slow play: the same frame for several intervals
            keys.push_back(key);
        previous = key;
    }
    return keys;
}

RenderedFramePtr FrameScheduler::poll(int64_t due, int direction, int64_t* shownKey)
{
    const int dir = direction >= 0 ? 1 : -1;
    // Newest finished frame that is not in the future (in play direction).
    int best = -1;
    for (int i = 0; i < int(m_entries.size()); ++i) {
        Entry& e = m_entries[size_t(i)];
        if (!check(e) || (e.key - due) * dir > 0) {
            continue;
        }
        if (best < 0 || (e.key - m_entries[size_t(best)].key) * dir > 0) {
            best = i;
        }
    }
    if (best < 0) {
        return {};
    }
    RenderedFramePtr result = m_entries[size_t(best)].result;
    const int64_t shown = m_entries[size_t(best)].key;
    if (shownKey) {
        *shownKey = shown;
    }
    // Everything at or before the presented slot is obsolete.
    for (auto it = m_entries.begin(); it != m_entries.end();) {
        if ((it->key - shown) * dir > 0) {
            ++it;
            continue;
        }
        if (it->key != shown) {
            if (it->ready) {
                ++m_dropped;
            } else {
                m_zombies.push_back(std::move(it->future));
            }
        }
        it = m_entries.erase(it);
    }
    noteRendered(result);
    return result;
}

int FrameScheduler::prepareAhead(int64_t dueKey, int64_t lastKey, double frameMs,
    const std::function<int64_t(int64_t)>& frameOfKey, double extraDueMs)
{
    int64_t key = m_hasPrepareEdge ? std::max(m_prepareEdge, dueKey) + 1 : dueKey + 1;
    if (key > lastKey)
        return 0;
    m_hasPrepareEdge = true;
    m_prepareEdge = lastKey;
    int issued = 0;
    while (key <= lastKey) {
        // One request per run of consecutive frames; a loop's wrap starts a new one.
        const int64_t first = frameOfKey(key);
        const int64_t before = frameOfKey(key - 1);
        int64_t count = 1;
        while (key + count <= lastKey && frameOfKey(key + count) == first + count)
            ++count;
        RenderRequest request;
        request.timeline = m_params.timeline;
        request.media = m_params.media;
        request.proxies = m_params.proxies;
        request.renderCache = m_params.renderCache;
        request.cancelled = m_prepareCancel;
        request.frame = first;
        PrepareRange range;
        range.previous = before == first - 1 ? before : -1;
        range.first = first;
        range.end = first + count;
        range.firstDueMs = double(key - dueKey) * frameMs + extraDueMs;
        range.frameMs = frameMs;
        request.prepare = range;
        (void)m_render(std::move(request));
        ++issued;
        key += count;
    }
    return issued;
}

void FrameScheduler::requestStill(int64_t frame, bool force, bool quick)
{
    if (m_stillActive) {
        // One in flight: remember only the newest wish.
        m_hasPendingStill = true;
        m_pendingStill = frame;
        m_pendingQuick = quick;
        if (m_hurry && frame != m_still.frame) {
            m_hurry->store(true, std::memory_order_relaxed);
        }
        return;
    }
    if (!force && frame == m_lastStillFrame) {
        return;
    }
    issueStill(frame, quick, false);
}

void FrameScheduler::issueStill(int64_t frame, bool quick, bool canHurry)
{
    m_hurry = canHurry ? std::make_shared<std::atomic<bool>>(false) : nullptr;
    m_stillActive = true;
    m_still = Entry {};
    m_still.frame = frame;
    m_still.future = issue(frame, false, quick ? kQuickStillMs : 0, m_hurry);
    m_hasPendingStill = false;
}

RenderedFramePtr FrameScheduler::pollStill()
{
    if (!m_stillActive || !check(m_still)) {
        return {};
    }
    RenderedFramePtr result = std::move(m_still.result);
    m_lastStillFrame = m_still.frame;
    m_stillActive = false;
    m_still = Entry {};
    if (m_hasPendingStill) {
        // Re-issue even for the same frame: the pending wish may carry new parameters (an
        // edit while the previous render was in flight).
        issueStill(m_pendingStill, m_pendingQuick, false);
    } else if (result && result->ok && !result->exact()) {
        // A nearby picture and the hand rests: now the exact one (the decoder goes on from there).
        issueStill(m_lastStillFrame, false, true);
    }
    noteRendered(result);
    return result;
}

void FrameScheduler::clear(bool keepPrepare)
{
    for (Entry& e : m_entries) {
        if (!check(e)) {
            m_zombies.push_back(std::move(e.future));
        }
    }
    m_entries.clear();
    m_hasPendingStill = false;
    if (m_hurry) {
        m_hurry->store(true, std::memory_order_relaxed); // nobody waits for the exact one any more
    }
    m_hurry.reset();
    m_lastStillFrame = -1;
    if (m_stillActive && !check(m_still)) {
        m_zombies.push_back(std::move(m_still.future));
    }
    m_stillActive = false;
    m_still = Entry {};
    cancelOutstanding();
    if (!keepPrepare)
        cancelPrepare();
}

void FrameScheduler::noteRendered(const RenderedFramePtr& frame)
{
    if (!frame || !frame->ok) {
        return;
    }
    // Outliers (a decoder opening or seeking) are clamped so one slow frame does not look
    // like a renderer that cannot keep up.
    const double sample = m_avgRenderMs > 0.0
        ? std::min(frame->renderMs, kOutlierFactor * m_avgRenderMs)
        : frame->renderMs;
    m_avgRenderMs = m_avgRenderMs <= 0.0
        ? sample
        : m_avgRenderMs + kRenderMsSmoothing * (sample - m_avgRenderMs);
}

} // namespace kk
