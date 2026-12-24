// SPDX-License-Identifier: GPL-3.0-or-later
// FrameBackend — one model session that makes pictures (spec 383): the frame between two frames
// (Speed Warp) or a larger one (Super Scale). The real ones (OnnxFrameBackend.cpp) run ONNX
// Runtime; tests plug in a stand-in. A backend is used by one thread only.
#pragma once

#include <QImage>
#include <QString>

#include <functional>
#include <memory>

namespace kk::aiframes {

enum class FrameModel {
    SpeedWarp = 0, ///< RIFE: the frame between two frames
    SuperScale = 1 ///< Real-ESRGAN: a frame four times as large
};

/// The factor the Super Scale model enlarges by.
inline constexpr int kModelScale = 4;

class FrameBackend
{
public:
    virtual ~FrameBackend() = default;
    /// Pictures are QImage::Format_RGBA64_Premultiplied tiles; alpha is not read. A null image
    /// means failure. SpeedWarp: the picture at @p t (0 = @p a, 1 = @p b), same size.
    [[nodiscard]] virtual QImage interpolate(const QImage& a, const QImage& b, float t) = 0;
    /// SuperScale: @p image, kModelScale times as large.
    [[nodiscard]] virtual QImage upscale(const QImage& image) = 0;
};

using BackendFactory = std::function<std::unique_ptr<FrameBackend>(
    FrameModel model, const QString& modelPath, QString* why)>;

/// The ONNX Runtime session of @p model, or nullptr with @p why (no runtime in this build, file
/// unreadable, not the expected model).
[[nodiscard]] std::unique_ptr<FrameBackend> createOnnxBackend(
    FrameModel model, const QString& modelPath, QString* why);

} // namespace kk::aiframes
