// SPDX-License-Identifier: GPL-3.0-or-later
// MaskSegmenter — one promptable segmentation session for Magic Mask (spec 226): the picture is
// set once, then a mask is asked for with point / box prompts. The real one (SamSegmenter.cpp)
// runs MobileSAM with ONNX Runtime; tests plug in a stand-in. Used by one thread only.
#pragma once

#include <QImage>
#include <QPoint>
#include <QRect>
#include <QString>
#include <QStringList>
#include <QVector>

#include <functional>
#include <memory>

namespace kk::magicmask {

/// A click on the picture, in picture pixels.
struct PromptPoint
{
    QPoint pos;
    bool positive = true; ///< true: this is part of the subject; false: it is not
    friend bool operator==(const PromptPoint&, const PromptPoint&) = default;
};

/// Everything the user told the model about the subject on one frame.
struct PromptSet
{
    QVector<PromptPoint> points;
    QRect box; ///< null rect: no box
    [[nodiscard]] bool isEmpty() const { return points.isEmpty() && box.isNull(); }
    friend bool operator==(const PromptSet&, const PromptSet&) = default;
};

class MaskSegmenter
{
public:
    virtual ~MaskSegmenter() = default;
    /// Sets the picture (Format_RGB888) the next mask() calls are about; heavy (the image encoder
    /// runs here). @return false on failure.
    [[nodiscard]] virtual bool setImage(const QImage& rgb) = 0;
    /// The mask of the subject (Format_Grayscale8, size of the picture, 255 = subject). @p prior
    /// is the mask of the previous frame (same size) or null; models may use it as a hint.
    /// Null image on failure.
    [[nodiscard]] virtual QImage mask(const PromptSet& prompts, const QImage& prior) = 0;
    /// Video models with a memory (SAM 2.1, spec 353): makes the last mask() answer the first
    /// frame of a track. False: this model has no memory, every frame needs prompts.
    [[nodiscard]] virtual bool remember() { return false; }
    /// After remember(): the subject on the picture of the last setImage(), found from what the
    /// model remembers of the earlier frames (an empty mask while it is out of sight). This frame
    /// is remembered too. Null image on failure.
    [[nodiscard]] virtual QImage follow() { return {}; }
};

/// True if this build has the inference runtime (same runtime as Background Removal).
[[nodiscard]] bool runtimeCompiledIn();

/// The MobileSAM session of the two ONNX files, or nullptr with @p why.
[[nodiscard]] std::unique_ptr<MaskSegmenter> createSamSegmenter(
    const QString& encoderPath, const QString& decoderPath, QString* why);

/// The SAM 2.1 video tracker (Hiera-Tiny, 512 px): the five graphs and constants.json found in
/// the files of sam2Models() (same order), or nullptr with @p why.
[[nodiscard]] std::unique_ptr<MaskSegmenter> createSam2Segmenter(
    const QStringList& paths, QString* why);

} // namespace kk::magicmask
