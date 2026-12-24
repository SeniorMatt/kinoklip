// SPDX-License-Identifier: GPL-3.0-or-later
// GlAiFrames — the renderer's side of the frame models (spec 383): the source frames are converted
// to RGB exactly as for Optical Flow, read back for the model only when its picture is not kept
// yet, and the finished picture is drawn like the in-between pictures of retimed clips. The model
// always gets the source's own size, so the viewer and an export share the same pictures.
#include "aiframes/FrameMath.h"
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
/// Super Scale: clips already larger than this are not "small", and the result has a limit too.
constexpr int kMaxScaleSource = 2048;
constexpr int kMaxScaleResult = 7680;
constexpr float kSharpness[] = {0.0f, 0.35f, 0.7f};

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

QSize GlRenderer::uprightSize(const media::VideoFrame& frame, const ClipData& clip)
{
    const QSize size(frame.width, frame.height);
    return GlVideo::lookFor(frame, clip.attributes).rotation % 180 != 0 ? size.transposed() : size;
}

GLuint GlRenderer::superScalePicture(const DecodedClip& d, QSizeF source, QSizeF fitted)
{
    auto& service = aiframes::FrameService::instance();
    const QSize size = uprightSize(*d.frame, *d.clip);
    const ClipAttributes& attributes = d.clip->attributes;
    const int factor
        = aiframes::superScaleFactor(attributes.superScale, source.width(), fitted.width());
    if (factor < 2 || std::max(size.width(), size.height()) > kMaxScaleSource
        || !service.available(aiframes::FrameModel::SuperScale))
        return 0;
    const bool between = d.frameB && d.weightB > 0.0f;
    const bool warp = between && d.process == RetimeProcess::SpeedWarp
        && service.available(aiframes::FrameModel::SpeedWarp);
    QByteArray key = sourceKey(d.path, *d.frame, *d.clip, size);
    GLuint warped = 0;
    if (between) {
        key += QByteArray::number(qint64(d.frameB->ptsUs)) + ' '
            + QByteArray::number(warp ? -1 : int(d.process)) + ' '
            + QByteArray::number(double(d.weightB), 'f', 3);
        // The model must not enlarge a stand-in for a Speed Warp picture still being made.
        if (warp && !(warped = speedWarpPicture(d, size)))
            return 0;
    }
    aiframes::FrameRequest request;
    request.model = aiframes::FrameModel::SuperScale;
    request.key = key;
    request.outSize = size * factor;
    if (std::max(request.outSize.width(), request.outSize.height()) > kMaxScaleResult)
        request.outSize.scale(kMaxScaleResult, kMaxScaleResult, Qt::KeepAspectRatio);
    request.sharpness = kSharpness[std::clamp(attributes.superScaleSharpness, 0, 2)];
    const aiframes::FramePtr picture = service.frame(
        request,
        [&]() -> std::pair<QImage, QImage> {
            if (warped)
                return {readPicture(*m_retimeTargets.back()), QImage()};
            if (between && retimedPicture(d, size))
                return {readPicture(*m_retimeTargets.back()), QImage()};
            const auto planes = std::static_pointer_cast<PlaneTextures>(d.entry->userData);
            PooledTarget t = m_kit->acquire(size);
            m_kit->bindTarget(*t);
            m_kit->clearTransparent();
            m_kit->setBlendOver(false);
            m_video.draw(*m_kit, *planes, *d.frame,
                GlKit::quadToNdc(QRectF(QPointF(0, 0), size), size), QRectF(0, 0, 1, 1), 1.0f,
                GlVideo::lookFor(*d.frame, attributes));
            return {readPicture(*t), QImage()};
        },
        m_waitForAi, m_aiCancelled.get());
    return picture ? uploadPicture(*picture) : 0;
}

} // namespace kk::render
