// SPDX-License-Identifier: GPL-3.0-or-later
// Pre- and post-processing as in YOLOX's own ONNX Runtime demo (demo/ONNXRuntime,
// yolox/utils/demo_utils.py): letterbox to 416 x 416 on grey 114, BGR values 0..255, output
// rows (cx, cy, w, h, objectness, 80 COCO classes) on the grids of strides 8, 16 and 32.
#include "reframe/SubjectDetector.h"

#include <QCoreApplication>
#include <QPainter>
#include <QThread>
#include <QUrl>

#include <algorithm>
#include <cmath>
#include <vector>

#ifdef KK_HAVE_ONNXRUNTIME
#include <array>
#include <onnxruntime_cxx_api.h>
#endif

namespace kk::reframe {

const matting::ModelInfo& detectorModel()
{
    static const matting::ModelInfo model = [] {
        matting::ModelInfo m;
        m.id = QStringLiteral("yolox-tiny");
        m.name = QStringLiteral("YOLOX-Tiny");
        m.description = QCoreApplication::translate("kk::reframe",
            "An AI model that finds people, animals and other things, so Smart Reframe knows "
            "what to follow. It runs on your computer; nothing is sent anywhere.");
        m.fileName = QStringLiteral("yolox_tiny.onnx");
        m.sizeBytes = 20219662;
        m.sha256
            = QStringLiteral("427cc366d34e27ff7a03e2899b5e3671425c262ea2291f88bb942bc1cc70b0f7");
        m.url = QUrl(QStringLiteral("https://github.com/Megvii-BaseDetection/YOLOX/releases/"
                                    "download/0.1.1rc0/yolox_tiny.onnx"));
        m.licence = QStringLiteral("Apache-2.0");
        m.licenceUrl = QUrl(
            QStringLiteral("https://github.com/Megvii-BaseDetection/YOLOX/blob/main/LICENSE"));
        m.sourceUrl = QUrl(QStringLiteral("https://github.com/Megvii-BaseDetection/YOLOX"));
        m.memoryNote = QCoreApplication::translate(
            "kk::reframe", "Small and quick enough for the processor.");
        return m;
    }();
    return model;
}

#ifdef KK_HAVE_ONNXRUNTIME

namespace {

constexpr int kSide = 416;

class YoloxDetector final : public SubjectDetector
{
public:
    explicit YoloxDetector(const QString& path)
    {
        static Ort::Env env(ORT_LOGGING_LEVEL_ERROR, "kinoklip-yolox");
        Ort::SessionOptions options;
        options.SetIntraOpNumThreads(std::max(1, QThread::idealThreadCount() / 2));
        options.SetInterOpNumThreads(1);
#ifdef _WIN32
        m_session = std::make_unique<Ort::Session>(env, path.toStdWString().c_str(), options);
#else
        m_session = std::make_unique<Ort::Session>(env, path.toStdString().c_str(), options);
#endif
        Ort::AllocatorWithDefaultOptions allocator;
        if (m_session->GetInputCount() != 1 || m_session->GetOutputCount() < 1)
            throw std::runtime_error("the file is not the YOLOX model");
        m_input = m_session->GetInputNameAllocated(0, allocator).get();
        m_output = m_session->GetOutputNameAllocated(0, allocator).get();
    }

    std::optional<Subject> detect(
        const QImage& picture, const std::optional<Subject>& previous) override
    {
        if (picture.isNull())
            return std::nullopt;
        const double scale
            = std::min(double(kSide) / picture.width(), double(kSide) / picture.height());
        QImage box(kSide, kSide, QImage::Format_RGB888);
        box.fill(QColor(114, 114, 114));
        {
            QPainter painter(&box);
            painter.setRenderHint(QPainter::SmoothPixmapTransform);
            painter.drawImage(
                QRectF(0, 0, picture.width() * scale, picture.height() * scale), picture);
        }
        std::vector<float> data(3 * kSide * kSide);
        for (int y = 0; y < kSide; ++y) {
            const uchar* line = box.constScanLine(y);
            for (int x = 0; x < kSide; ++x) {
                for (int c = 0; c < 3; ++c) // BGR planes
                    data[c * kSide * kSide + y * kSide + x] = line[x * 3 + 2 - c];
            }
        }
        try {
            Ort::MemoryInfo mem = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
            const std::array<int64_t, 4> shape {1, 3, kSide, kSide};
            Ort::Value input = Ort::Value::CreateTensor<float>(
                mem, data.data(), data.size(), shape.data(), shape.size());
            const char* in[] = {m_input.c_str()};
            const char* out[] = {m_output.c_str()};
            auto result = m_session->Run(Ort::RunOptions {nullptr}, in, &input, 1, out, 1);
            constexpr int kRows = 52 * 52 + 26 * 26 + 13 * 13;
            if (result[0].GetTensorTypeAndShapeInfo().GetElementCount() != size_t(kRows) * 85)
                return std::nullopt;
            return pick(result[0].GetTensorData<float>(), picture.size(), scale, previous);
        } catch (const std::exception&) {
            return std::nullopt;
        }
    }

private:
    static std::optional<Subject> pick(const float* rows, QSize size, double scale,
        const std::optional<Subject>& previous)
    {
        std::optional<Subject> best;
        double bestValue = 0;
        const float* row = rows;
        for (const int stride : {8, 16, 32}) {
            const int cells = kSide / stride;
            for (int gy = 0; gy < cells; ++gy) {
                for (int gx = 0; gx < cells; ++gx, row += 85) {
                    int cls = 0;
                    for (int c = 1; c < 80; ++c) {
                        if (row[5 + c] > row[5 + cls])
                            cls = c;
                    }
                    const double confidence = double(row[4]) * row[5 + cls];
                    if (confidence < 0.3)
                        continue;
                    const double cx = (row[0] + gx) * stride / scale;
                    const double cy = (row[1] + gy) * stride / scale;
                    const double bw = std::exp(row[2]) * stride / scale;
                    const double bh = std::exp(row[3]) * stride / scale;
                    // COCO: 0 = person, 14..23 = animals.
                    const double kind = cls == 0 ? 1.0 : (cls >= 14 && cls <= 23 ? 0.8 : 0.35);
                    Subject s;
                    s.x = std::clamp(cx / size.width(), 0.0, 1.0);
                    // A person's face matters more than the middle of the body.
                    s.y = std::clamp(
                        (cls == 0 ? cy - 0.15 * bh : cy) / size.height(), 0.0, 1.0);
                    s.weight = confidence;
                    double value = confidence * kind
                        * std::sqrt(std::min(1.0, bw * bh / (size.width() * size.height())));
                    value *= 1.0 - 0.5 * std::abs(s.x - 0.5);
                    if (previous) {
                        const double d = (s.x - previous->x) * (s.x - previous->x)
                            + (s.y - previous->y) * (s.y - previous->y);
                        value *= 1.0 + 1.5 * std::exp(-d / 0.02);
                    }
                    if (value > bestValue) {
                        bestValue = value;
                        best = s;
                    }
                }
            }
        }
        return best;
    }

    std::unique_ptr<Ort::Session> m_session;
    std::string m_input, m_output;
};

} // namespace

bool detectorAvailable()
{
    return true;
}

std::shared_ptr<SubjectDetector> createDetector(const QString& modelPath, QString* why)
{
    try {
        return std::make_shared<YoloxDetector>(modelPath);
    } catch (const std::exception& e) {
        if (why)
            *why = QCoreApplication::translate("kk::reframe", "The model could not be loaded: %1")
                       .arg(QString::fromUtf8(e.what()));
        return nullptr;
    }
}

#else

bool detectorAvailable()
{
    return false;
}

std::shared_ptr<SubjectDetector> createDetector(const QString&, QString* why)
{
    if (why)
        *why = QCoreApplication::translate(
            "kk::reframe", "This build of Kinoklip has no AI runtime (ONNX Runtime).");
    return nullptr;
}

#endif

} // namespace kk::reframe
