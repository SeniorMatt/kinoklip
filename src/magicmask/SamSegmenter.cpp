// SPDX-License-Identifier: GPL-3.0-or-later
// SamSegmenter — MobileSAM (Zhang et al., Apache-2.0, github.com/ChaoningZhang/MobileSAM; ONNX
// export by Acly, MIT) with ONNX Runtime (MIT) on the CPU. Two files: the image encoder (input
// "input_image", an H x W x 3 float picture 0..255 with its long side resized to 1024; it
// normalises and pads inside; output 1 x 256 x 64 x 64 embeddings) and the mask decoder
// (embeddings, prompt points in the 1024 scale with labels 1 / 0, a box as two points with labels
// 2 / 3, a 256 x 256 mask hint, the picture size; output logits at the picture size). Tensor
// names and shapes were checked against the files. The encoder runs once per frame, the decoder
// per prompt set.
#include "magicmask/MaskSegmenter.h"

#include <QCoreApplication>
#include <QThread>

#include <algorithm>
#include <cmath>

#ifdef KK_HAVE_ONNXRUNTIME
#include <array>
#include <onnxruntime_cxx_api.h>
#include <vector>
#endif

namespace kk::magicmask {

#ifdef KK_HAVE_ONNXRUNTIME

namespace {

constexpr int kEdge = 1024; ///< long side the encoder expects
constexpr int kHint = 256; ///< side of the mask hint
constexpr float kHintLogit = 8.0f; ///< hint strength: +-8 logits for set / unset pixels

/// Alpha of a decoder logit: SAM's own threshold is 0 (alpha 0.5); the logit is turned into a
/// coverage through a steep sigmoid, so the edge pixels keep their partial coverage instead of
/// the 0 / 255 staircase (#80).
uchar softEdge(float logit)
{
    return uchar(std::lround(255.0f / (1.0f + std::exp(-logit * 1.6f))));
}

Ort::Env& environment()
{
    static Ort::Env env(ORT_LOGGING_LEVEL_ERROR, "kinoklip-magicmask");
    return env;
}

std::unique_ptr<Ort::Session> open(const QString& path, Ort::SessionOptions& options)
{
#ifdef _WIN32
    return std::make_unique<Ort::Session>(environment(), path.toStdWString().c_str(), options);
#else
    return std::make_unique<Ort::Session>(environment(), path.toStdString().c_str(), options);
#endif
}

class SamSegmenter final : public MaskSegmenter
{
public:
    SamSegmenter(const QString& encoderPath, const QString& decoderPath)
    {
        m_options.SetIntraOpNumThreads(std::max(1, QThread::idealThreadCount() / 2));
        m_options.SetInterOpNumThreads(1);
        m_options.SetGraphOptimizationLevel(GraphOptimizationLevel::ORT_ENABLE_ALL);
        m_encoder = open(encoderPath, m_options);
        m_decoder = open(decoderPath, m_options);
        Ort::AllocatorWithDefaultOptions allocator;
        if (m_encoder->GetInputCount() != 1
            || std::string(m_encoder->GetInputNameAllocated(0, allocator).get()) != "input_image")
            throw std::runtime_error("the first file is not the MobileSAM image encoder");
        if (m_decoder->GetInputCount() != 6)
            throw std::runtime_error("the second file is not the MobileSAM mask decoder");
    }

    bool setImage(const QImage& rgb) override
    {
        if (rgb.isNull() || rgb.format() != QImage::Format_RGB888)
            return false;
        try {
            m_width = rgb.width();
            m_height = rgb.height();
            m_scale = double(kEdge) / std::max(m_width, m_height);
            const int w = std::max(1, int(m_width * m_scale + 0.5));
            const int h = std::max(1, int(m_height * m_scale + 0.5));
            const QImage small = rgb.scaled(w, h, Qt::IgnoreAspectRatio, Qt::SmoothTransformation)
                                     .convertToFormat(QImage::Format_RGB888);
            m_input.resize(size_t(w) * h * 3);
            for (int y = 0; y < h; ++y) {
                const uchar* row = small.constScanLine(y);
                float* out = m_input.data() + size_t(y) * w * 3;
                for (int i = 0; i < w * 3; ++i)
                    out[i] = float(row[i]);
            }
            Ort::MemoryInfo mem = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
            const std::array<int64_t, 3> shape {h, w, 3};
            Ort::Value input = Ort::Value::CreateTensor<float>(
                mem, m_input.data(), m_input.size(), shape.data(), shape.size());
            const char* inNames[] = {"input_image"};
            const char* outNames[] = {"image_embeddings"};
            auto out = m_encoder->Run(Ort::RunOptions {nullptr}, inNames, &input, 1, outNames, 1);
            const float* data = out[0].GetTensorData<float>();
            m_embeddings.assign(data, data + out[0].GetTensorTypeAndShapeInfo().GetElementCount());
            return m_embeddings.size() == size_t(256) * 64 * 64;
        } catch (const std::exception&) {
            m_embeddings.clear();
            return false;
        }
    }

    QImage mask(const PromptSet& prompts, const QImage& prior) override
    {
        if (m_embeddings.empty() || prompts.isEmpty())
            return {};
        try {
            std::vector<float> coords;
            std::vector<float> labels;
            auto add = [&](double x, double y, float label) {
                coords.push_back(float(x * m_scale));
                coords.push_back(float(y * m_scale));
                labels.push_back(label);
            };
            for (const PromptPoint& p : prompts.points)
                add(p.pos.x(), p.pos.y(), p.positive ? 1.0f : 0.0f);
            if (!prompts.box.isNull()) {
                add(prompts.box.left(), prompts.box.top(), 2.0f);
                add(prompts.box.right() + 1, prompts.box.bottom() + 1, 3.0f);
            } else {
                add(0, 0, -1.0f); // the padding point SAM expects when there is no box
            }
            std::vector<float> hint(size_t(kHint) * kHint, 0.0f);
            float hasHint = 0.0f;
            if (!prior.isNull() && prior.format() == QImage::Format_Grayscale8) {
                const QImage s
                    = prior.scaled(kHint, kHint, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
                for (int y = 0; y < kHint; ++y)
                    for (int x = 0; x < kHint; ++x)
                        hint[size_t(y) * kHint + x]
                            = (s.constScanLine(y)[x] / 255.0f - 0.5f) * 2.0f * kHintLogit;
                hasHint = 1.0f;
            }
            const int64_t n = int64_t(labels.size());
            Ort::MemoryInfo mem = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
            const std::array<int64_t, 4> embShape {1, 256, 64, 64};
            const std::array<int64_t, 3> coordShape {1, n, 2};
            const std::array<int64_t, 2> labelShape {1, n};
            const std::array<int64_t, 4> hintShape {1, 1, kHint, kHint};
            const std::array<int64_t, 1> oneShape {1};
            const std::array<int64_t, 1> sizeShape {2};
            std::array<float, 2> imageSize {float(m_height), float(m_width)};
            std::array<Ort::Value, 6> inputs {
                Ort::Value::CreateTensor<float>(mem, m_embeddings.data(), m_embeddings.size(),
                    embShape.data(), embShape.size()),
                Ort::Value::CreateTensor<float>(
                    mem, coords.data(), coords.size(), coordShape.data(), coordShape.size()),
                Ort::Value::CreateTensor<float>(
                    mem, labels.data(), labels.size(), labelShape.data(), labelShape.size()),
                Ort::Value::CreateTensor<float>(
                    mem, hint.data(), hint.size(), hintShape.data(), hintShape.size()),
                Ort::Value::CreateTensor<float>(mem, &hasHint, 1, oneShape.data(), 1),
                Ort::Value::CreateTensor<float>(mem, imageSize.data(), 2, sizeShape.data(), 1)};
            const char* inNames[] = {"image_embeddings", "point_coords", "point_labels",
                "mask_input", "has_mask_input", "orig_im_size"};
            const char* outNames[] = {"masks"};
            auto out = m_decoder->Run(
                Ort::RunOptions {nullptr}, inNames, inputs.data(), inputs.size(), outNames, 1);
            if (out[0].GetTensorTypeAndShapeInfo().GetElementCount()
                != size_t(m_width) * size_t(m_height))
                return {};
            const float* logits = out[0].GetTensorData<float>();
            QImage result(m_width, m_height, QImage::Format_Grayscale8);
            for (int y = 0; y < m_height; ++y) {
                uchar* row = result.scanLine(y);
                const float* src = logits + size_t(y) * m_width;
                for (int x = 0; x < m_width; ++x)
                    row[x] = softEdge(src[x]);
            }
            return result;
        } catch (const std::exception&) {
            return {};
        }
    }

private:
    Ort::SessionOptions m_options;
    std::unique_ptr<Ort::Session> m_encoder;
    std::unique_ptr<Ort::Session> m_decoder;
    std::vector<float> m_input;
    std::vector<float> m_embeddings;
    int m_width = 0;
    int m_height = 0;
    double m_scale = 1.0;
};

} // namespace

bool runtimeCompiledIn()
{
    return true;
}

std::unique_ptr<MaskSegmenter> createSamSegmenter(
    const QString& encoderPath, const QString& decoderPath, QString* why)
{
    try {
        return std::make_unique<SamSegmenter>(encoderPath, decoderPath);
    } catch (const std::exception& e) {
        if (why)
            *why = QCoreApplication::translate("kk::magicmask", "The model could not be loaded: %1")
                       .arg(QString::fromUtf8(e.what()));
        return nullptr;
    }
}

#else

bool runtimeCompiledIn()
{
    return false;
}

std::unique_ptr<MaskSegmenter> createSamSegmenter(const QString&, const QString&, QString* why)
{
    if (why)
        *why = QCoreApplication::translate(
            "kk::magicmask", "This build of Kinoklip has no AI runtime (ONNX Runtime).");
    return nullptr;
}

#endif

} // namespace kk::magicmask
