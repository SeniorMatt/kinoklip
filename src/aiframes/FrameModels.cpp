// SPDX-License-Identifier: GPL-3.0-or-later
#include "aiframes/FrameModels.h"

#include <QCoreApplication>

namespace kk::aiframes {

const matting::ModelInfo& frameModel(FrameModel model)
{
    auto tr = [](const char* text) { return QCoreApplication::translate("kk::aiframes", text); };
    static const matting::ModelInfo speedWarp {
        QStringLiteral("rife-4.25-lite"),
        QStringLiteral("RIFE 4.25 lite"),
        tr("Makes the frames between two frames for smooth slow motion."),
        QStringLiteral("rife_v425lite.onnx"),
        22677513,
        QStringLiteral("702802d0862ab78f2d72133c6bc3768e7e89b81756f7cd51d1055a2fe3d06577"),
        QUrl(QStringLiteral("https://huggingface.co/t9749/rife-4.25-lite-onnx/resolve/"
                            "8d1488a82e19fd2f2ca5b3ee1d1bfacd6787b9df/rife_v425lite.onnx")),
        QStringLiteral("MIT"),
        QUrl(QStringLiteral("https://github.com/hzwer/Practical-RIFE/blob/main/LICENSE")),
        QUrl(QStringLiteral("https://github.com/hzwer/Practical-RIFE")),
        tr("Far slower than real time on most computers. The file is a conversion of the authors' "
           "model, published on Hugging Face by another person."),
    };
    static const matting::ModelInfo superScale {
        QStringLiteral("realesr-general-x4v3"),
        QStringLiteral("Real-ESRGAN general x4v3"),
        tr("Enlarges a small clip and rebuilds its detail."),
        QStringLiteral("realesr-general-x4v3.onnx"),
        2452487,
        QStringLiteral("2320f29a244ab02758a81283d627d9d86f4f7621da18f3ff51f48ceff4856a8a"),
        QUrl(QStringLiteral("https://huggingface.co/julienkay/Real-ESRGAN-onnx/resolve/"
                            "1ce5efdac214aba21df96f678ccbb8f823c4ab56/onnx/realesr-general-x4v3.onnx")),
        QStringLiteral("BSD-3-Clause"),
        QUrl(QStringLiteral("https://github.com/xinntao/Real-ESRGAN/blob/master/LICENSE")),
        QUrl(QStringLiteral("https://github.com/xinntao/Real-ESRGAN")),
        tr("Far slower than real time on most computers. The file is a conversion of the authors' "
           "model, published on Hugging Face by another person."),
    };
    return model == FrameModel::SpeedWarp ? speedWarp : superScale;
}

} // namespace kk::aiframes
