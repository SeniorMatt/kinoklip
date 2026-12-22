// SPDX-License-Identifier: GPL-3.0-or-later
// FillModel — LaMa, the optional AI that paints what Object Removal can never see (spec 354):
// never bundled, downloaded only when the user asks. The session takes a 512 x 512 picture and
// hole mask; tests plug in a stand-in.
#pragma once

#include "matting/ModelCatalog.h"

#include <QImage>

#include <memory>

namespace kk::removal {

inline constexpr int kFillEdge = 512; ///< side of the square the model paints

/// The LaMa file (OpenCV model zoo's ONNX export, 93 MB).
[[nodiscard]] const matting::ModelInfo& fillModel();

class Inpainter
{
public:
    virtual ~Inpainter() = default;
    /// @p rgb: kFillEdge square, Format_RGB888; @p hole: the same size, Format_Grayscale8,
    /// 128 and above = paint it. Returns the whole painted square (RGB888); null on failure.
    [[nodiscard]] virtual QImage paint(const QImage& rgb, const QImage& hole) = 0;
};

/// LaMa with ONNX Runtime on the CPU, or nullptr with @p why.
[[nodiscard]] std::unique_ptr<Inpainter> createLamaInpainter(const QString& path, QString* why);

} // namespace kk::removal
