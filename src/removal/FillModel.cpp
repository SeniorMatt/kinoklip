// SPDX-License-Identifier: GPL-3.0-or-later
// LaMa (Suvorov et al., Apache-2.0, github.com/advimman/lama), ONNX export of the OpenCV model
// zoo (Apache-2.0), with ONNX Runtime (MIT). Inputs "image" (1 x 3 x 512 x 512, 0..1) and "mask"
// (1 x 1 x 512 x 512, 1 = hole); output 0..255.
#include "removal/FillModel.h"

#include <QCoreApplication>
#include <QThread>

#include <algorithm>
#include <cmath>
#include <vector>

#ifdef KK_HAVE_ONNXRUNTIME
#include <array>
#include <onnxruntime_cxx_api.h>
#endif

namespace kk::removal {

const matting::ModelInfo& fillModel()
{
    static const matting::ModelInfo model = [] {
        matting::ModelInfo m;
        m.id = QStringLiteral("lama-512-fp32");
        m.name = QStringLiteral("LaMa");
        m.description = QCoreApplication::translate("kk::removal",
            "Optional AI for Object Removal: paints background that no frame of the clip ever "
            "shows. It runs on your computer; nothing is sent anywhere.");
        m.fileName = QStringLiteral("inpainting_lama_2025jan.onnx");
        m.sizeBytes = 92591623;
        m.sha256
            = QStringLiteral("7df918ac3921d3daf0aae1d219776cf0dc4e4935f035af81841b40adcf74fdf2");
        m.url = QUrl(QStringLiteral("https://huggingface.co/opencv/inpainting_lama/resolve/"
                                    "aee6d22f0a13e5e35af1c9a1c3afd62841fc6f3f/"
                                    "inpainting_lama_2025jan.onnx"));
        m.licence = QStringLiteral("Apache-2.0 (LaMa and the ONNX export)");
        m.licenceUrl = QUrl(QStringLiteral("https://github.com/advimman/lama/blob/main/LICENSE"));
        m.sourceUrl = QUrl(QStringLiteral("https://huggingface.co/opencv/inpainting_lama"));
        return m;
    }();
    return model;
}

#ifdef KK_HAVE_ONNXRUNTIME

namespace {

class Lama final : public Inpainter
{
public:
    explicit Lama(const QString& path)
    {
        Ort::SessionOptions o;
        o.SetIntraOpNumThreads(std::max(1, QThread::idealThreadCount() / 2));
        o.SetInterOpNumThreads(1);
        o.DisableCpuMemArena();
#ifdef _WIN32
        m_session = std::make_unique<Ort::Session>(m_env, path.toStdWString().c_str(), o);
#else
        m_session = std::make_unique<Ort::Session>(m_env, path.toStdString().c_str(), o);
#endif
    }

    QImage paint(const QImage& rgb, const QImage& hole) override
    {
        const QSize square(kFillEdge, kFillEdge);
        if (rgb.size() != square || hole.size() != square || rgb.format() != QImage::Format_RGB888
            || hole.format() != QImage::Format_Grayscale8)
            return {};
        try {
            constexpr size_t kPixels = size_t(kFillEdge) * kFillEdge;
            std::vector<float> image(3 * kPixels), mask(kPixels);
            for (int y = 0; y < kFillEdge; ++y) {
                const uchar* p = rgb.constScanLine(y);
                const uchar* h = hole.constScanLine(y);
                for (int x = 0; x < kFillEdge; ++x) {
                    const size_t at = size_t(y) * kFillEdge + x;
                    for (int c = 0; c < 3; ++c)
                        image[size_t(c) * kPixels + at] = p[x * 3 + c] / 255.0f;
                    mask[at] = h[x] >= 128 ? 1.0f : 0.0f;
                }
            }
            Ort::MemoryInfo mem = Ort::MemoryInfo::CreateCpu(OrtDeviceAllocator, OrtMemTypeCPU);
            const std::array<int64_t, 4> imageShape {1, 3, kFillEdge, kFillEdge};
            const std::array<int64_t, 4> maskShape {1, 1, kFillEdge, kFillEdge};
            std::array<Ort::Value, 2> in {
                Ort::Value::CreateTensor<float>(
                    mem, image.data(), image.size(), imageShape.data(), 4),
                Ort::Value::CreateTensor<float>(
                    mem, mask.data(), mask.size(), maskShape.data(), 4)};
            const char* inNames[] = {"image", "mask"};
            const char* outNames[] = {"output"};
            auto out = m_session->Run(
                Ort::RunOptions {nullptr}, inNames, in.data(), in.size(), outNames, 1);
            if (out[0].GetTensorTypeAndShapeInfo().GetElementCount() != 3 * kPixels)
                return {};
            const float* d = out[0].GetTensorData<float>();
            QImage result(square, QImage::Format_RGB888);
            for (int y = 0; y < kFillEdge; ++y) {
                uchar* p = result.scanLine(y);
                for (int x = 0; x < kFillEdge; ++x)
                    for (int c = 0; c < 3; ++c)
                        p[x * 3 + c] = uchar(std::clamp(
                            std::lround(d[size_t(c) * kPixels + size_t(y) * kFillEdge + x]), 0l,
                            255l));
            }
            return result;
        } catch (const std::exception&) {
            return {};
        }
    }

private:
    Ort::Env m_env {ORT_LOGGING_LEVEL_ERROR, "kinoklip-lama"};
    std::unique_ptr<Ort::Session> m_session;
};

} // namespace

std::unique_ptr<Inpainter> createLamaInpainter(const QString& path, QString* why)
{
    try {
        return std::make_unique<Lama>(path);
    } catch (const std::exception& e) {
        if (why)
            *why = QCoreApplication::translate("kk::removal", "The model could not be loaded: %1")
                       .arg(QString::fromUtf8(e.what()));
        return nullptr;
    }
}

#else

std::unique_ptr<Inpainter> createLamaInpainter(const QString&, QString* why)
{
    if (why)
        *why = QCoreApplication::translate(
            "kk::removal", "This build of Kinoklip has no AI runtime (ONNX Runtime).");
    return nullptr;
}

#endif

} // namespace kk::removal
