// SPDX-License-Identifier: GPL-3.0-or-later
// OnnxFrameBackend — Practical-RIFE 4.25 lite (hzwer, MIT) and Real-ESRGAN general x4v3 (Xintao
// Wang et al., BSD-3-Clause) run with ONNX Runtime (MIT) on the CPU (spec 383, attribution.md).
#include "aiframes/FrameBackend.h"

#include <QCoreApplication>
#include <QThread>

#include <algorithm>
#include <cmath>

#ifdef KK_HAVE_ONNXRUNTIME
#include <array>
#include <onnxruntime_cxx_api.h>
#include <string>
#include <vector>
#endif

namespace kk::aiframes {

#ifdef KK_HAVE_ONNXRUNTIME

namespace {

constexpr int kRifeMultiple = 64; ///< RIFE takes sides that are multiples of this

Ort::Env& environment()
{
    static Ort::Env env(ORT_LOGGING_LEVEL_ERROR, "kinoklip-frames");
    return env;
}

/// @p image as planar RGB 0..1 of @p w x @p h, the edge pixels repeated where it is smaller.
std::vector<float> tensorOf(const QImage& image, int w, int h)
{
    const size_t plane = size_t(w) * size_t(h);
    std::vector<float> out(plane * 3);
    for (int y = 0; y < h; ++y) {
        const auto* line = reinterpret_cast<const quint16*>(
            image.constScanLine(std::min(y, image.height() - 1)));
        for (int x = 0; x < w; ++x) {
            const quint16* p = line + qsizetype(std::min(x, image.width() - 1)) * 4;
            for (int c = 0; c < 3; ++c)
                out[plane * size_t(c) + size_t(y) * size_t(w) + size_t(x)]
                    = float(p[c]) * (1.f / 65535.f);
        }
    }
    return out;
}

/// The top left @p size of a planar RGB tensor @p w wide as an opaque picture.
QImage imageOf(const float* data, int w, int h, QSize size)
{
    QImage out(size, QImage::Format_RGBA64_Premultiplied);
    const size_t plane = size_t(w) * size_t(h);
    for (int y = 0; y < size.height(); ++y) {
        auto* d = reinterpret_cast<quint16*>(out.scanLine(y));
        for (int x = 0; x < size.width(); ++x) {
            for (int c = 0; c < 3; ++c) {
                const float v = data[plane * size_t(c) + size_t(y) * size_t(w) + size_t(x)];
                d[x * 4 + c] = quint16(std::clamp(v, 0.f, 1.f) * 65535.f + 0.5f);
            }
            d[x * 4 + 3] = 65535;
        }
    }
    return out;
}

/// The upscaling model paints on its own: it was trained on damaged pictures and on a clean one it
/// invents contrast and features (measured: further from the true picture than plain resizing).
/// Its result is mixed half with the plainly resized source and then twice corrected until it
/// shrinks back to the source, which keeps the sharp edges and drops the invented tones.
void keepToSource(QImage& out, const QImage& source)
{
    constexpr float kModelShare = 0.5f;
    constexpr int kCorrections = 2;
    const int sw = source.width(), sh = source.height(), w = out.width(), h = out.height();
    if (w != sw * kModelScale || h != sh * kModelScale)
        return;
    const std::vector<float> small = tensorOf(source, sw, sh);
    std::vector<float> big = tensorOf(out, w, h);
    // Bilinear sample of a source sized plane at the output pixel (x, y).
    const auto up = [&](const float* plane, int x, int y) {
        const float fx = std::clamp((x + 0.5f) / kModelScale - 0.5f, 0.f, float(sw - 1));
        const float fy = std::clamp((y + 0.5f) / kModelScale - 0.5f, 0.f, float(sh - 1));
        const int x0 = int(fx), y0 = int(fy);
        const int x1 = std::min(x0 + 1, sw - 1), y1 = std::min(y0 + 1, sh - 1);
        const float ax = fx - float(x0), ay = fy - float(y0);
        const float top = plane[y0 * sw + x0] * (1.f - ax) + plane[y0 * sw + x1] * ax;
        const float bottom = plane[y1 * sw + x0] * (1.f - ax) + plane[y1 * sw + x1] * ax;
        return top * (1.f - ay) + bottom * ay;
    };
    std::vector<float> rest(size_t(sw) * size_t(sh));
    for (int c = 0; c < 3; ++c) {
        const float* from = small.data() + size_t(c) * size_t(sw) * size_t(sh);
        float* to = big.data() + size_t(c) * size_t(w) * size_t(h);
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x)
                to[y * w + x] = kModelShare * to[y * w + x] + (1.f - kModelShare) * up(from, x, y);
        for (int step = 0; step < kCorrections; ++step) {
            for (int y = 0; y < sh; ++y) {
                for (int x = 0; x < sw; ++x) {
                    float sum = 0.f;
                    for (int j = 0; j < kModelScale; ++j)
                        for (int i = 0; i < kModelScale; ++i)
                            sum += to[(y * kModelScale + j) * w + x * kModelScale + i];
                    rest[size_t(y) * size_t(sw) + size_t(x)]
                        = from[y * sw + x] - sum / float(kModelScale * kModelScale);
                }
            }
            for (int y = 0; y < h; ++y)
                for (int x = 0; x < w; ++x)
                    to[y * w + x] += up(rest.data(), x, y);
        }
    }
    out = imageOf(big.data(), w, h, out.size());
}

class OnnxFrameBackend final : public FrameBackend
{
public:
    OnnxFrameBackend(FrameModel model, const QString& path)
        : m_options()
    {
        m_options.SetIntraOpNumThreads(std::max(1, QThread::idealThreadCount() / 2));
        m_options.SetInterOpNumThreads(1);
        m_options.SetGraphOptimizationLevel(GraphOptimizationLevel::ORT_ENABLE_ALL);
#ifdef _WIN32
        m_session
            = std::make_unique<Ort::Session>(environment(), path.toStdWString().c_str(), m_options);
#else
        m_session
            = std::make_unique<Ort::Session>(environment(), path.toStdString().c_str(), m_options);
#endif
        Ort::AllocatorWithDefaultOptions allocator;
        for (size_t i = 0; i < m_session->GetInputCount(); ++i)
            m_inputs.emplace_back(m_session->GetInputNameAllocated(i, allocator).get());
        for (size_t i = 0; i < m_session->GetOutputCount(); ++i)
            m_outputs.emplace_back(m_session->GetOutputNameAllocated(i, allocator).get());
        const std::vector<std::string> want = model == FrameModel::SpeedWarp
            ? std::vector<std::string> {"img0", "img1", "timestep"}
            : std::vector<std::string> {"input"};
        for (const std::string& name : want) {
            if (std::find(m_inputs.begin(), m_inputs.end(), name) == m_inputs.end())
                throw std::runtime_error("the model has no input " + name);
        }
        if (m_outputs.size() != 1)
            throw std::runtime_error("the model does not give one picture");
    }

    QImage interpolate(const QImage& a, const QImage& b, float t) override
    {
        if (a.isNull() || a.size() != b.size())
            return {};
        const int w = (a.width() + kRifeMultiple - 1) / kRifeMultiple * kRifeMultiple;
        const int h = (a.height() + kRifeMultiple - 1) / kRifeMultiple * kRifeMultiple;
        std::vector<float> first = tensorOf(a, w, h);
        std::vector<float> second = tensorOf(b, w, h);
        float step = t;
        Ort::MemoryInfo mem = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
        const std::array<int64_t, 4> shape {1, 3, h, w};
        const std::array<int64_t, 4> stepShape {1, 1, 1, 1};
        std::array<Ort::Value, 3> values {
            Ort::Value::CreateTensor<float>(
                mem, first.data(), first.size(), shape.data(), shape.size()),
            Ort::Value::CreateTensor<float>(
                mem, second.data(), second.size(), shape.data(), shape.size()),
            Ort::Value::CreateTensor<float>(mem, &step, 1, stepShape.data(), stepShape.size())};
        const char* names[] = {"img0", "img1", "timestep"};
        return run(names, values.data(), values.size(), w, h, a.size());
    }

    QImage upscale(const QImage& image) override
    {
        if (image.isNull())
            return {};
        const int w = image.width(), h = image.height();
        std::vector<float> data = tensorOf(image, w, h);
        Ort::MemoryInfo mem = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
        const std::array<int64_t, 4> shape {1, 3, h, w};
        Ort::Value value = Ort::Value::CreateTensor<float>(
            mem, data.data(), data.size(), shape.data(), shape.size());
        const char* names[] = {"input"};
        QImage out
            = run(names, &value, 1, w * kModelScale, h * kModelScale, image.size() * kModelScale);
        if (!out.isNull())
            keepToSource(out, image);
        return out;
    }

private:
    QImage run(const char* const* names, Ort::Value* values, size_t count, int w, int h, QSize size)
    {
        try {
            const char* out[] = {m_outputs.front().c_str()};
            auto result
                = m_session->Run(Ort::RunOptions {nullptr}, names, values, count, out, 1);
            const auto shape = result.front().GetTensorTypeAndShapeInfo().GetShape();
            if (shape.size() != 4 || shape[1] != 3 || shape[2] != h || shape[3] != w)
                return {};
            return imageOf(result.front().GetTensorData<float>(), w, h, size);
        } catch (const std::exception&) {
            return {};
        }
    }

    Ort::SessionOptions m_options;
    std::unique_ptr<Ort::Session> m_session;
    std::vector<std::string> m_inputs, m_outputs;
};

} // namespace

std::unique_ptr<FrameBackend> createOnnxBackend(
    FrameModel model, const QString& modelPath, QString* why)
{
    try {
        return std::make_unique<OnnxFrameBackend>(model, modelPath);
    } catch (const std::exception& e) {
        if (why)
            *why = QCoreApplication::translate("kk::aiframes", "The AI model cannot be loaded: %1")
                       .arg(QString::fromUtf8(e.what()));
        return nullptr;
    }
}

#else

std::unique_ptr<FrameBackend> createOnnxBackend(FrameModel, const QString&, QString* why)
{
    if (why)
        *why = QCoreApplication::translate("kk::aiframes", "This build of Kinoklip has no AI runtime.");
    return nullptr;
}

#endif

} // namespace kk::aiframes
