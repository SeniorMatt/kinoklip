// SPDX-License-Identifier: GPL-3.0-or-later
// DepthBackend — Depth Anything V2 Small (Yang et al., Apache-2.0,
// github.com/DepthAnything/Depth-Anything-V2) run with ONNX Runtime (MIT) on the CPU (spec 382).
// The model takes the picture (RGB, ImageNet normalisation, NCHW, sides a multiple of 14) and
// returns a relative inverse depth: larger values are nearer. Each frame is scaled to 0..255
// between its own 0.5 % and 99.5 % values, so a few outliers cannot squash the range.
#include "matting/DepthMap.h"
#include "matting/MatteBackend.h"

#include <QThread>

#include <algorithm>

#ifdef KK_HAVE_ONNXRUNTIME
#include <array>
#include <onnxruntime_cxx_api.h>
#include <stdexcept>
#include <string>
#include <vector>
#endif

namespace kk::matting {

#ifdef KK_HAVE_ONNXRUNTIME

namespace {

class DepthBackend final : public MatteBackend
{
public:
    explicit DepthBackend(const QString& path)
        : m_env(ORT_LOGGING_LEVEL_ERROR, "kinoklip-depth")
    {
        Ort::SessionOptions options;
        options.SetIntraOpNumThreads(std::max(1, QThread::idealThreadCount() / 2));
        options.SetInterOpNumThreads(1);
        options.SetGraphOptimizationLevel(GraphOptimizationLevel::ORT_ENABLE_ALL);
#ifdef _WIN32
        m_session = std::make_unique<Ort::Session>(m_env, path.toStdWString().c_str(), options);
#else
        m_session = std::make_unique<Ort::Session>(m_env, path.toStdString().c_str(), options);
#endif
        if (m_session->GetInputCount() != 1 || m_session->GetOutputCount() < 1)
            throw std::runtime_error("this is not a depth model");
        Ort::AllocatorWithDefaultOptions allocator;
        m_input = m_session->GetInputNameAllocated(0, allocator).get();
        m_output = m_session->GetOutputNameAllocated(0, allocator).get();
    }

    QImage process(const QImage& rgb, MatteQuality, bool) override
    {
        if (rgb.format() != QImage::Format_RGB888 || rgb.isNull())
            return {};
        try {
            const auto snap = [](int v) { return std::max(14, (v + 7) / 14 * 14); };
            const int w = snap(rgb.width()), h = snap(rgb.height());
            const QImage in = QSize(w, h) == rgb.size()
                ? rgb
                : rgb.scaled(w, h, Qt::IgnoreAspectRatio, Qt::SmoothTransformation)
                      .convertToFormat(QImage::Format_RGB888);
            const size_t plane = size_t(w) * size_t(h);
            std::vector<float> data(plane * 3);
            constexpr float kMean[3] = {0.485f, 0.456f, 0.406f};
            constexpr float kStd[3] = {0.229f, 0.224f, 0.225f};
            for (int y = 0; y < h; ++y) {
                const uchar* line = in.constScanLine(y);
                for (int c = 0; c < 3; ++c) {
                    float* out = data.data() + size_t(c) * plane + size_t(y) * size_t(w);
                    for (int x = 0; x < w; ++x)
                        out[x] = (float(line[3 * x + c]) / 255.f - kMean[c]) / kStd[c];
                }
            }
            Ort::MemoryInfo mem = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
            const std::array<int64_t, 4> shape {1, 3, h, w};
            Ort::Value input = Ort::Value::CreateTensor<float>(
                mem, data.data(), data.size(), shape.data(), shape.size());
            const char* inName = m_input.c_str();
            const char* outName = m_output.c_str();
            auto outputs
                = m_session->Run(Ort::RunOptions {nullptr}, &inName, &input, 1, &outName, 1);
            const auto dims = outputs[0].GetTensorTypeAndShapeInfo().GetShape();
            if (dims.size() < 2 || dims.back() <= 0 || dims[dims.size() - 2] <= 0)
                return {};
            const int ow = int(dims.back()), oh = int(dims[dims.size() - 2]);
            QImage map
                = depthFromValues(outputs[0].GetTensorData<float>(), ow, oh);
            if (map.size() != rgb.size())
                map = map.scaled(rgb.size(), Qt::IgnoreAspectRatio, Qt::SmoothTransformation)
                          .convertToFormat(QImage::Format_Grayscale8);
            return map;
        } catch (const std::exception&) {
            return {};
        }
    }

private:
    Ort::Env m_env;
    std::unique_ptr<Ort::Session> m_session;
    std::string m_input, m_output;
};

} // namespace

std::unique_ptr<MatteBackend> createDepthBackend(const QString& modelPath, QString* why)
{
    try {
        return std::make_unique<DepthBackend>(modelPath);
    } catch (const std::exception& e) {
        if (why)
            *why = QString::fromUtf8(e.what());
        return nullptr;
    }
}

#else

std::unique_ptr<MatteBackend> createDepthBackend(const QString&, QString*)
{
    return nullptr;
}

#endif

} // namespace kk::matting
