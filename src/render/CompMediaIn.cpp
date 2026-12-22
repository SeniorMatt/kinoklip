// SPDX-License-Identifier: GPL-3.0-or-later
#include "render/CompMediaIn.h"

#include "core/CompOps.h"
#include "core/NodeRegistry.h"
#include "media/MediaInfo.h"
#include "render/CompTimeMath.h"

#include <QHash>
#include <QMutex>

#include <cmath>

namespace kk::render {

namespace {

struct SourceLength
{
    int64_t durationUs = 0;
    bool still = false;
};

/// The length of the file @p path; probed once (the render threads ask on every frame).
SourceLength sourceLength(const QString& path)
{
    static QMutex mutex;
    static QHash<QString, SourceLength> known;
    const QMutexLocker lock(&mutex);
    const auto it = known.constFind(path);
    if (it != known.cend())
        return *it;
    const media::MediaInfo info = media::probe(path);
    const SourceLength length {info.durationUs, info.isStillImage};
    if (length.still || length.durationUs > 0) // a file that cannot be read is asked again
        known.insert(path, length);
    return length;
}

bool timedOwn(const ClipData& owner, const CompNode& node)
{
    return node.mediaId.isEmpty() && node.transitionSide == 0
        && owner.kind != ClipKind::Adjustment && compops::mediaInTimed(node);
}

} // namespace

int64_t mediaInFrame(const ClipData& owner, const CompNode& node, int64_t compFrame, Rational fps,
    const MediaPathMap* media)
{
    if (node.transitionSide != 0 || !compops::mediaInTimed(node))
        return compFrame;
    int64_t count = owner.duration;
    bool still = false;
    if (node.mediaId.isEmpty()) {
        if (!timedOwn(owner, node))
            return compFrame;
    } else {
        const QString path = media ? media->value(node.mediaId) : QString();
        if (path.isEmpty())
            return compFrame; // offline: nothing is drawn anyway
        const SourceLength length = sourceLength(path);
        still = length.still;
        count = still ? 1 : std::llround(double(length.durationUs) * fps.toDouble() / 1e6);
    }
    return timemath::loaderFrame(
        timemath::loaderTiming(node.params, compFrame), int(count), still, compFrame);
}

bool ownPictureOnlyTimed(const ClipData& clip)
{
    if (!clip.composition)
        return false;
    bool timed = false;
    for (const CompNode& n : clip.composition->nodes) {
        if (n.type != nodetypes::MediaIn || !n.mediaId.isEmpty() || !n.enabled)
            continue;
        if (!timedOwn(clip, n))
            return false;
        timed = true;
    }
    return timed;
}

} // namespace kk::render
