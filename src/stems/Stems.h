// SPDX-License-Identifier: GPL-3.0-or-later
// Stems — splits a song into vocals, drums, bass and the rest with Open-Unmix UMX-HQ (optional
// AI, spec 390). The model file is downloaded only when the user asks (matting/ModelDownload.h).
#pragma once

#include "matting/ModelCatalog.h"

#include <QString>
#include <QStringList>

#include <array>
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

namespace kk::stems {

/// Vocals, drums, bass, other: the order of the model's outputs and of the files.
inline constexpr int kStems = 4;
/// The names of the stems, translated.
[[nodiscard]] QStringList stemNames();

[[nodiscard]] const matting::ModelInfo& model();
/// True when this build can run the model (ONNX Runtime).
[[nodiscard]] bool available();

inline constexpr int kModelRate = 44100;
inline constexpr int kFft = 4096;
inline constexpr int kHop = 1024;
inline constexpr int kBins = kFft / 2 + 1;

/// One model session: magnitude spectrogram in, the four estimated spectrograms out.
class Backend
{
public:
    virtual ~Backend() = default;
    /// @p mag: 2 channels x kBins x @p frames. @p out: kStems times that. False: @p error.
    virtual bool run(
        const std::vector<float>& mag, int frames, std::vector<float>& out, QString* error)
        = 0;
};
using BackendFactory = std::function<std::unique_ptr<Backend>()>;
/// The ONNX Runtime session of the installed model; null with @p error when it cannot be made.
[[nodiscard]] std::unique_ptr<Backend> makeBackend(const QString& path, QString* error);
/// Tests: a stand-in instead of the model (empty = the real one again).
void setBackendFactoryForTests(BackendFactory factory);
[[nodiscard]] bool hasTestBackend();

/// Splits interleaved stereo at kModelRate: every frequency of the mix is shared between the
/// four stems by the power the model gives each (a ratio mask), so they add up to the mix.
bool separate(Backend& backend, const std::vector<float>& stereo,
    std::array<std::vector<float>, kStems>& out, QString* error);

struct Request
{
    QString path; ///< the media file
    int audioTrack = -1; ///< as media::AudioDecoder::open()
    QString directory; ///< where the four files go (stemsDirectory())
    QString baseName; ///< "<baseName> - Vocals.wav" ...
};

/// The files a request makes, in stem order.
[[nodiscard]] QStringList outputFiles(const Request& request);
/// The folder of the stems of this file as it is now (path, size, time and model), under the
/// application's data folder, so that asking again reuses them.
[[nodiscard]] QString stemsDirectory(const QString& path, int audioTrack);

/// Writes the four stems of the file as 48 kHz 24-bit WAV, exactly as long as its sound and in
/// time with it to the sample (the other stem is what the three leave of the mix). Works in
/// pieces of 30 s; @p cancel (may be null) is polled. Existing files are reused. On failure or
/// cancel returns false and leaves no file; a cancel leaves @p error empty.
bool separateFile(const Request& request, const std::atomic<bool>* cancel,
    const std::function<void(double)>& progress, QString* error);

} // namespace kk::stems
