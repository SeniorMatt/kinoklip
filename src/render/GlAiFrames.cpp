// SPDX-License-Identifier: GPL-3.0-or-later
// GlAiFrames — the renderer's side of the frame models (spec 383): the source frames are converted
// to RGB exactly as for Optical Flow, read back for the model only when its picture is not kept
// yet, and the finished picture is drawn like the in-between pictures of retimed clips. The model
// always gets the source's own size, so the viewer and an export share the same pictures.
#include "aiframes/FrameService.h"
#include "render/GlRenderer.h"

#include <QDataStream>
#include <QDateTime>
#include <QFileInfo>

#include <algorithm>
#include <vector>

namespace kk::render {

namespace {

/// Largest long side handed to a frame model.
constexpr int kMaxAiEdge = 4096;

} // namespace

QImage GlRenderer::readPicture(const RenderTarget& target)
{
    const QSize size = target.size;
    std::vector<float> data(size_t(size.width()) * size_t(size.height()) * 4);
    m_kit->bindTarget(target);
    m_gl->glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
    m_gl->glReadPixels(0, 0, size.width(), size.height(), GL_RGBA, GL_FLOAT, data.data());
    QImage image(size, QImage::Format_RGBA64_Premultiplied);
    const float* from = data.data();
    for (int y = 0; y < size.height(); ++y) {
        auto* to = reinterpret_cast<quint16*>(image.scanLine(y));
        for (int x = 0; x < size.width() * 4; ++x)
            to[x] = quint16(std::clamp(*from++, 0.0f, 1.0f) * 65535.0f + 0.5f);
    }
    return image;
}

GLuint GlRenderer::uploadPicture(const QImage& image)
{
    PooledTarget target = m_kit->acquire(image.size());
    if (!target)
        return 0;
    m_gl->glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
    m_gl->glBindTexture(GL_TEXTURE_2D, target->texture);
    std::vector<float> row(size_t(image.width()) * 4);
    for (int y = 0; y < image.height(); ++y) {
        const auto* from = reinterpret_cast<const quint16*>(image.constScanLine(y));
        for (size_t x = 0; x < row.size(); ++x)
            row[x] = float(from[x]) * (1.0f / 65535.0f);
        m_gl->glTexSubImage2D(
            GL_TEXTURE_2D, 0, 0, y, image.width(), 1, GL_RGBA, GL_FLOAT, row.data());
    }
    const GLuint texture = target->texture;
    m_retimeTargets.push_back(std::move(target));
    return texture;
}

/// Everything the converted frames of @p clip depend on.
static QByteArray sourceKey(const QString& path, const media::VideoFrame& frame,
    const ClipData& clip, QSize size)
{
    const QFileInfo info(path);
    const VideoLook look = GlVideo::lookFor(frame, clip.attributes);
    QByteArray key;
    QDataStream s(&key, QIODevice::WriteOnly);
    s << path << info.size() << info.lastModified().toMSecsSinceEpoch() << qint64(frame.ptsUs)
      << size << look.rotation << int(look.range) << look.alphaMode << look.keepField;
    return key;
}

GLuint GlRenderer::speedWarpPicture(const DecodedClip& d, QSize size)
{
    auto& service = aiframes::FrameService::instance();
    if (!service.available(aiframes::FrameModel::SpeedWarp))
        return 0;
    if (std::max(size.width(), size.height()) > kMaxAiEdge)
        size.scale(kMaxAiEdge, kMaxAiEdge, Qt::KeepAspectRatio);
    aiframes::FrameRequest request;
    request.model = aiframes::FrameModel::SpeedWarp;
    request.key = sourceKey(d.path, *d.frame, *d.clip, size)
        + QByteArray::number(qint64(d.frameB->ptsUs));
    request.t = d.weightB;
    const aiframes::FramePtr picture = service.frame(
        request,
        [&] {
            auto [a, b] = retimeInputs(d, size);
            return std::pair(readPicture(*a), readPicture(*b));
        },
        m_waitForAi, m_aiCancelled.get());
    return picture ? uploadPicture(*picture) : 0;
}

} // namespace kk::render
