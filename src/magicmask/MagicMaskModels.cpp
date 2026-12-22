// SPDX-License-Identifier: GPL-3.0-or-later
#include "magicmask/MagicMaskModels.h"

#include <QCoreApplication>

namespace kk::magicmask {

namespace {

matting::ModelInfo make(const char* id, const char* name, const char* file, qint64 size,
    const char* sha, const char* url, const QString& description)
{
    matting::ModelInfo m;
    m.id = QString::fromLatin1(id);
    m.name = QString::fromLatin1(name);
    m.description = description;
    m.fileName = QString::fromLatin1(file);
    m.sizeBytes = size;
    m.sha256 = QString::fromLatin1(sha);
    m.url = QUrl(QString::fromLatin1(url));
    // MobileSAM is Apache-2.0; the ONNX export of Acly (the files we use) is MIT.
    m.licence = QStringLiteral("Apache-2.0 (MobileSAM), MIT (ONNX export)");
    m.licenceUrl
        = QUrl(QStringLiteral("https://github.com/ChaoningZhang/MobileSAM/blob/master/LICENSE"));
    m.sourceUrl = QUrl(QStringLiteral("https://huggingface.co/Acly/MobileSAM"));
    return m;
}

} // namespace

const matting::ModelInfo& encoderModel()
{
    static const matting::ModelInfo model
        = make("mobilesam-encoder-fp32", "MobileSAM image encoder", "mobile_sam_image_encoder.onnx",
            28157093, "580f5fb648ea1062c0aabc26217aed56921985f03f0cbbd852bba81d760cc749",
            "https://huggingface.co/Acly/MobileSAM/resolve/main/mobile_sam_image_encoder.onnx",
            QCoreApplication::translate("kk::magicmask",
                "Optional AI for Magic Mask: looks at a picture so the subject you click on can be "
                "found. It runs on your computer; nothing is sent anywhere."));
    return model;
}

const matting::ModelInfo& decoderModel()
{
    static const matting::ModelInfo model = make("mobilesam-decoder-single-fp32",
        "MobileSAM mask decoder", "sam_mask_decoder_single.onnx", 16501323,
        "93915fc7c993ab9d59ab8c9ccd3bce37f7509c81ab4150a74abd4d2abbd8570d",
        "https://huggingface.co/Acly/MobileSAM/resolve/main/sam_mask_decoder_single.onnx",
        QCoreApplication::translate("kk::magicmask",
            "Optional AI for Magic Mask: turns your clicks into the outline of the subject."));
    return model;
}

bool mobileSamInstalled()
{
    return matting::isInstalled(encoderModel()) && matting::isInstalled(decoderModel());
}

const QVector<matting::ModelInfo>& sam2Models()
{
    struct File
    {
        const char* id;
        const char* file;
        const char* remote;
        qint64 size;
        const char* sha;
    };
    static const QVector<matting::ModelInfo> models = [] {
        const File files[] = {
            {"sam2.1-tiny-512-encoder", "sam2.1_tiny_512_vision_encoder.onnx",
                "onnx/vision_encoder.onnx", 58385353,
                "24e9ccf5994be5c8dd93ebe771a4cc4f8bb122d0524555ac3ba4e7141710b133"},
            {"sam2.1-tiny-512-decoder", "sam2.1_tiny_512_mask_decoder.onnx",
                "onnx/mask_decoder.onnx", 8898805,
                "6bc158b0d028777ca2e25203ece0f27429c436de39a5c7fe301b3858d6059789"},
            {"sam2.1-tiny-512-memory-encoder", "sam2.1_tiny_512_memory_encoder.onnx",
                "onnx/memory_encoder.onnx", 2807753,
                "8b2bb6810444cee684ef938b7464c5645653f236014f5497c3db3654818cc7ce"},
            {"sam2.1-tiny-512-memory-attention", "sam2.1_tiny_512_memory_attention.onnx",
                "onnx/memory_attention.onnx", 13029470,
                "67c4e4da01bc7f501b88294bb19a8200362915ece04e9d7e367a437658f342c9"},
            {"sam2.1-tiny-512-pointer-tpos", "sam2.1_tiny_512_pointer_tpos.onnx",
                "onnx/pointer_tpos.onnx", 34228,
                "3ab5bfce40ed01208301b2d8f596b9c9f7f493dcd7e09ef01ec22e5be3694bd7"},
            {"sam2.1-tiny-512-constants", "sam2.1_tiny_512_constants.json", "constants.json", 9781,
                "67583810f4b80b762285377a5cc1066bbe19cdf8ef7fc87ff6aa78fc79830ef2"},
        };
        const QString repo = QStringLiteral(
            "https://huggingface.co/diffusionstudio/sam2.1-tiny-video-onnx-fp16");
        // The revision is fixed: the checksums belong to it.
        const QString base
            = repo + QStringLiteral("/resolve/66673b5db39371b7dd7847f4d3bc0d4f4179b79e/");
        QVector<matting::ModelInfo> out;
        for (const File& f : files) {
            matting::ModelInfo m;
            m.id = QString::fromLatin1(f.id);
            m.name = QStringLiteral("SAM 2.1 Tiny (%1)").arg(QString::fromLatin1(f.remote).section(u'/', -1));
            m.description = QCoreApplication::translate("kk::magicmask",
                "Optional AI for Magic Mask: follows the subject you click on through the video, "
                "remembering what it looked like. It runs on your computer; nothing is sent "
                "anywhere.");
            m.fileName = QString::fromLatin1(f.file);
            m.sizeBytes = f.size;
            m.sha256 = QString::fromLatin1(f.sha);
            m.url = QUrl(base + QLatin1String(f.remote));
            m.licence = QStringLiteral("Apache-2.0 (SAM 2.1 and the ONNX export)");
            m.licenceUrl
                = QUrl(QStringLiteral("https://github.com/facebookresearch/sam2/blob/main/LICENSE"));
            m.sourceUrl = QUrl(repo);
            out.push_back(m);
        }
        return out;
    }();
    return models;
}

bool sam2Installed()
{
    for (const matting::ModelInfo& m : sam2Models())
        if (!matting::isInstalled(m))
            return false;
    return true;
}

matting::ModelInfo sam2Summary()
{
    matting::ModelInfo m = sam2Models().first();
    m.name = QStringLiteral("SAM 2.1 Tiny");
    m.sizeBytes = 0;
    for (const matting::ModelInfo& file : sam2Models())
        m.sizeBytes += file.sizeBytes;
    return m;
}

bool modelsInstalled()
{
    return sam2Installed() || mobileSamInstalled();
}

} // namespace kk::magicmask
