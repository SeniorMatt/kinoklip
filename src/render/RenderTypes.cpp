// SPDX-License-Identifier: GPL-3.0-or-later
// RenderTypes — helpers for the shared render value types.
#include "render/RenderTypes.h"

#include "core/MediaItem.h"
#include "media/ImageSequence.h"
#include "media/RawDevelop.h"

#include <algorithm>
#include <cmath>

namespace kk {

QSize scaledRenderSize(QSize requested, Quality quality)
{
    const double f = qualityFactor(quality);
    return QSize(std::max(1, int(std::lround(requested.width() * f))),
        std::max(1, int(std::lround(requested.height() * f))));
}

QString mediaPathOf(const MediaItem& item)
{
    const CameraRaw& raw = item.attributes.cameraRaw;
    if (raw.decode != RawDecode::Clip || !media::isRawPath(item.path))
        return item.path;
    media::RawOptions options;
    options.settings = raw;
    options.frame = media::ImageSequence::isSequencePath(item.path);
    options.halfSize = !options.frame;
    return media::makeRawPath(item.path, options);
}

std::shared_ptr<const MediaPathMap> makeMediaPathMap(const MediaPoolState& pool)
{
    auto map = std::make_shared<MediaPathMap>();
    map->reserve(pool.items.size());
    for (const MediaItem& item : pool.items)
        map->insert(item.id, mediaPathOf(item));
    return map;
}

const RenderCacheChunk* RenderCacheView::find(int64_t frame) const
{
    const auto it = std::upper_bound(chunks.begin(), chunks.end(), frame,
        [](int64_t f, const RenderCacheChunk& c) { return f < c.start; });
    if (it == chunks.begin())
        return nullptr;
    const RenderCacheChunk& c = *std::prev(it);
    return frame < c.end ? &c : nullptr;
}

} // namespace kk
