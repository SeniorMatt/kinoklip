// SPDX-License-Identifier: GPL-3.0-or-later
// Sam2Segmenter — SAM 2.1 Hiera-Tiny (Meta, Apache-2.0) as a video tracker with ONNX Runtime
// (MIT) on the CPU: the ONNX export of Diffusion Studio (Apache-2.0,
// huggingface.co/diffusionstudio/sam2.1-tiny-video-onnx-fp16), 512 x 512 input. Five graphs:
// the image encoder, the mask decoder, the memory encoder, the memory attention (looks up the
// current picture in the memory of earlier frames) and the small pointer position graph. The
// memory bank itself is Sam2Memory. Spec 353.
#include "magicmask/MaskPropagation.h"
#include "magicmask/MaskSegmenter.h"
#include "magicmask/Sam2Memory.h"

#include <QCoreApplication>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QThread>

#include <algorithm>
#include <cmath>

#ifdef KK_HAVE_ONNXRUNTIME
#include <array>
#include <onnxruntime_cxx_api.h>
#endif

namespace kk::magicmask {

#ifdef KK_HAVE_ONNXRUNTIME

namespace {

constexpr int kEdge = 512; ///< side of the square the encoder sees
constexpr int kSide = kEdge / 16; ///< side of its coarsest feature map
constexpr int kCells = kSide * kSide;
constexpr int kChannels = 256;

/// One graph: its names are read from the file, the outputs are asked for by name.
struct Graph
{
    std::unique_ptr<Ort::Session> session;

    Graph(Ort::Env& env, const QString& path, const Ort::SessionOptions& options)
    {
#ifdef _WIN32
        session = std::make_unique<Ort::Session>(env, path.toStdWString().c_str(), options);
#else
        session = std::make_unique<Ort::Session>(env, path.toStdString().c_str(), options);
#endif
    }

    template <size_t N, size_t M>
    std::vector<Ort::Value> run(const std::array<const char*, N>& names,
        std::array<Ort::Value, N>& inputs, const std::array<const char*, M>& outputs)
    {
        return session->Run(Ort::RunOptions {nullptr}, names.data(), inputs.data(), N,
            outputs.data(), M);
    }
};

Ort::Value tensor(std::vector<float>& data, std::initializer_list<int64_t> shape)
{
    static Ort::MemoryInfo mem = Ort::MemoryInfo::CreateCpu(OrtDeviceAllocator, OrtMemTypeCPU);
    return Ort::Value::CreateTensor<float>(
        mem, data.data(), data.size(), shape.begin(), shape.size());
}

std::vector<float> copy(const Ort::Value& v)
{
    const float* p = v.GetTensorData<float>();
    return std::vector<float>(p, p + v.GetTensorTypeAndShapeInfo().GetElementCount());
}

/// channels x cells (the encoder's order) to cells x channels (the attention's).
std::vector<float> flatten(const std::vector<float>& chw)
{
    std::vector<float> out(size_t(kCells) * kChannels);
    for (int c = 0; c < kChannels; ++c)
        for (int i = 0; i < kCells; ++i)
            out[size_t(i) * kChannels + c] = chw[size_t(c) * kCells + i];
    return out;
}

/// The decoder's kEdge x kEdge logits, stretched to the picture's size as soft coverage.
QImage coverageImage(const std::vector<float>& logits, int width, int height)
{
    QImage result(width, height, QImage::Format_Grayscale8);
    const double sx = double(kEdge) / width, sy = double(kEdge) / height;
    for (int y = 0; y < height; ++y) {
        const double fy = std::clamp((y + 0.5) * sy - 0.5, 0.0, kEdge - 1.0);
        const int y0 = int(fy), y1 = std::min(y0 + 1, kEdge - 1);
        const float wy = float(fy - y0);
        uchar* row = result.scanLine(y);
        for (int x = 0; x < width; ++x) {
            const double fx = std::clamp((x + 0.5) * sx - 0.5, 0.0, kEdge - 1.0);
            const int x0 = int(fx), x1 = std::min(x0 + 1, kEdge - 1);
            const float wx = float(fx - x0);
            const float a = logits[size_t(y0) * kEdge + x0] * (1 - wx)
                + logits[size_t(y0) * kEdge + x1] * wx;
            const float b = logits[size_t(y1) * kEdge + x0] * (1 - wx)
                + logits[size_t(y1) * kEdge + x1] * wx;
            const float v = a * (1 - wy) + b * wy;
            row[x] = uchar(std::lround(255.0f / (1.0f + std::exp(-v * 1.6f))));
        }
    }
    return result;
}

Ort::Env& sam2Environment()
{
    static Ort::Env env(ORT_LOGGING_LEVEL_ERROR, "kinoklip-sam2");
    return env;
}

Ort::SessionOptions sam2Options()
{
    Ort::SessionOptions o;
    o.SetIntraOpNumThreads(std::max(1, QThread::idealThreadCount() / 2));
    o.SetInterOpNumThreads(1);
    o.SetGraphOptimizationLevel(GraphOptimizationLevel::ORT_ENABLE_ALL);
    o.DisableCpuMemArena(); // the arena keeps more than twice what the graphs need
    return o;
}

class Sam2Segmenter final : public MaskSegmenter
{
public:
    Sam2Segmenter(const QStringList& paths, std::vector<float> temporal)
        : m_options(sam2Options())
        , m_encoder(sam2Environment(), paths.at(0), m_options)
        , m_decoder(sam2Environment(), paths.at(1), m_options)
        , m_memoryEncoder(sam2Environment(), paths.at(2), m_options)
        , m_attention(sam2Environment(), paths.at(3), m_options)
        , m_pointerPositions(sam2Environment(), paths.at(4), m_options)
        , m_memory(kCells, std::move(temporal))
    { }

    bool setImage(const QImage& rgb) override
    {
        m_features2.clear();
        m_hasLast = false;
        if (rgb.isNull() || rgb.format() != QImage::Format_RGB888)
            return false;
        try {
            m_width = rgb.width();
            m_height = rgb.height();
            const QImage small
                = rgb.scaled(kEdge, kEdge, Qt::IgnoreAspectRatio, Qt::SmoothTransformation)
                      .convertToFormat(QImage::Format_RGB888);
            std::vector<float> input(size_t(3) * kEdge * kEdge);
            constexpr float kMean[] = {0.485f, 0.456f, 0.406f}, kStd[] = {0.229f, 0.224f, 0.225f};
            for (int y = 0; y < kEdge; ++y) {
                const uchar* row = small.constScanLine(y);
                for (int x = 0; x < kEdge; ++x)
                    for (int c = 0; c < 3; ++c)
                        input[size_t(c) * kEdge * kEdge + size_t(y) * kEdge + x]
                            = (row[x * 3 + c] / 255.0f - kMean[c]) / kStd[c];
            }
            std::array<Ort::Value, 1> in {tensor(input, {1, 3, kEdge, kEdge})};
            auto out = m_encoder.run<1, 5>({"pixel_values"}, in,
                {"feats0", "feats1", "feats2", "feats2_no_mem", "vision_pos_embed"});
            m_features0 = copy(out[0]);
            m_features1 = copy(out[1]);
            m_features2 = copy(out[2]);
            m_featuresAlone = copy(out[3]);
            m_position = copy(out[4]);
            return m_features2.size() == size_t(kChannels) * kCells;
        } catch (const std::exception&) {
            m_features2.clear();
            return false;
        }
    }

    QImage mask(const PromptSet& prompts, const QImage&) override
    {
        if (m_features2.empty() || prompts.isEmpty())
            return {};
        std::vector<float> coords;
        std::vector<int32_t> labels;
        auto add = [&](double x, double y, int32_t label) {
            coords.push_back(float(x * kEdge / m_width));
            coords.push_back(float(y * kEdge / m_height));
            labels.push_back(label);
        };
        for (const PromptPoint& p : prompts.points)
            add(p.pos.x(), p.pos.y(), p.positive ? 1 : 0);
        if (!prompts.box.isNull()) {
            add(prompts.box.left(), prompts.box.top(), 2);
            add(prompts.box.right() + 1, prompts.box.bottom() + 1, 3);
        } else {
            add(0, 0, -1); // the padding point SAM expects when there is no box
        }
        return decode(m_featuresAlone, coords, labels, true);
    }

    bool remember() override
    {
        if (!m_hasLast)
            return false;
        Sam2Frame frame;
        if (!encodeMemory(true, frame))
            return false;
        m_memory.start(std::move(frame));
        return true;
    }

    QImage follow() override
    {
        if (m_features2.empty() || m_memory.isEmpty())
            return {};
        try {
            std::vector<float> distances = m_memory.pointerDistances();
            std::array<Ort::Value, 1> d {tensor(distances, {kSam2Pointers})};
            const std::vector<float> pointerPositions = copy(
                m_pointerPositions.run<1, 1>({"normalized_diffs"}, d, {"pointer_pos"})[0]);
            std::vector<float> memory, positions;
            if (!m_memory.assemble(pointerPositions, memory, positions))
                return {};
            std::vector<float> current = flatten(m_features2);
            std::vector<float> currentPosition = flatten(m_position);
            const int64_t rows = m_memory.rows();
            std::array<Ort::Value, 4> in {tensor(current, {kCells, 1, kChannels}),
                tensor(currentPosition, {kCells, 1, kChannels}),
                tensor(memory, {rows, 1, kSam2MemoryChannels}),
                tensor(positions, {rows, 1, kSam2MemoryChannels})};
            const std::vector<float> conditioned = copy(m_attention.run<4, 1>(
                {"current_vision_features", "current_vision_position_embeddings", "memory",
                    "memory_pos"},
                in, {"conditioned_feats"})[0]);
            std::vector<float> coords {0.0f, 0.0f};
            std::vector<int32_t> labels {-1};
            const QImage out = decode(conditioned, coords, labels, false);
            if (out.isNull())
                return {};
            Sam2Frame frame;
            if (!encodeMemory(false, frame))
                return {};
            m_memory.add(std::move(frame));
            return out;
        } catch (const std::exception&) {
            return {};
        }
    }

private:
    QImage decode(std::vector<float> features, std::vector<float>& coords,
        std::vector<int32_t>& labels, bool keepAsCandidate)
    {
        try {
            const int64_t n = int64_t(labels.size());
            Ort::MemoryInfo mem = Ort::MemoryInfo::CreateCpu(OrtDeviceAllocator, OrtMemTypeCPU);
            const std::array<int64_t, 3> labelShape {1, 1, n};
            std::array<Ort::Value, 5> in {
                tensor(m_features0, {1, 32, kEdge / 4, kEdge / 4}),
                tensor(m_features1, {1, 64, kEdge / 8, kEdge / 8}),
                tensor(features, {1, kChannels, kSide, kSide}), tensor(coords, {1, 1, n, 2}),
                Ort::Value::CreateTensor<int32_t>(mem, labels.data(), labels.size(),
                    labelShape.data(), labelShape.size())};
            auto out = m_decoder.run<5, 3>(
                {"feats0", "feats1", "feats2_cond", "input_points", "input_labels"}, in,
                {"high_res_mask", "object_score_logits", "object_pointer"});
            m_logits = copy(out[0]);
            m_score = copy(out[1]);
            m_pointer = copy(out[2]);
            if (m_logits.size() != size_t(kEdge) * kEdge || m_score.empty()
                || m_pointer.size() != kSam2PointerSize)
                return {};
            m_hasLast = keepAsCandidate;
            return coverageImage(m_logits, m_width, m_height);
        } catch (const std::exception&) {
            return {};
        }
    }

    bool encodeMemory(bool fromPrompts, Sam2Frame& frame)
    {
        try {
            std::vector<float> score {m_score.front()};
            std::vector<float> binarize {fromPrompts ? 1.0f : 0.0f};
            std::array<Ort::Value, 4> in {tensor(m_features2, {1, kChannels, kSide, kSide}),
                tensor(m_logits, {1, 1, kEdge, kEdge}), tensor(score, {1, 1}), tensor(binarize, {})};
            auto out = m_memoryEncoder.run<4, 2>(
                {"feats2", "high_res_mask", "object_score_logits", "binarize"}, in,
                {"memory_tokens", "memory_pos"});
            frame.tokens = copy(out[0]);
            frame.positions = copy(out[1]);
            std::copy(m_pointer.begin(), m_pointer.end(), frame.pointer.begin());
            return true;
        } catch (const std::exception&) {
            return false;
        }
    }

    Ort::SessionOptions m_options;
    Graph m_encoder, m_decoder, m_memoryEncoder, m_attention, m_pointerPositions;
    Sam2Memory m_memory;
    std::vector<float> m_features0, m_features1, m_features2, m_featuresAlone, m_position;
    std::vector<float> m_logits, m_score, m_pointer;
    bool m_hasLast = false;
    int m_width = 0;
    int m_height = 0;
};

} // namespace

std::unique_ptr<MaskSegmenter> createSam2Segmenter(const QStringList& paths, QString* why)
{
    try {
        std::vector<float> temporal;
        if (paths.size() == 6) {
            QFile f(paths.at(5));
            if (f.open(QIODevice::ReadOnly)) {
                const QJsonArray rows = QJsonDocument::fromJson(f.readAll())
                                            .object()
                                            .value(QStringLiteral(
                                                "memory_temporal_positional_encoding"))
                                            .toArray();
                for (const QJsonValue& row : rows)
                    for (const QJsonValue& v : row.toArray())
                        temporal.push_back(float(v.toDouble()));
            }
        }
        if (temporal.size() != size_t(kSam2MemoryFrames) * kSam2MemoryChannels)
            throw std::runtime_error("constants.json is not the SAM 2.1 one");
        return std::make_unique<Sam2Segmenter>(paths, std::move(temporal));
    } catch (const std::exception& e) {
        if (why)
            *why = QCoreApplication::translate("kk::magicmask", "The model could not be loaded: %1")
                       .arg(QString::fromUtf8(e.what()));
        return nullptr;
    }
}

#else

std::unique_ptr<MaskSegmenter> createSam2Segmenter(const QStringList&, QString* why)
{
    if (why)
        *why = QCoreApplication::translate(
            "kk::magicmask", "This build of Kinoklip has no AI runtime (ONNX Runtime).");
    return nullptr;
}

#endif

} // namespace kk::magicmask
