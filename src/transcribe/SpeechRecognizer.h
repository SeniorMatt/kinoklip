// SPDX-License-Identifier: GPL-3.0-or-later
// SpeechRecognizer — speech to text for Create Subtitles from Audio (spec 227; Optional AI). The
// real one (WhisperRecognizer.cpp) runs OpenAI's Whisper through whisper.cpp (MIT) on the CPU;
// tests plug in a stand-in. Used by one thread at a time.
#pragma once

#include <QString>
#include <QVector>

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

namespace kk::transcribe {

/// One recognised stretch of speech: [startUs, endUs) of the audio and its text.
struct Segment
{
    int64_t startUs = 0;
    int64_t endUs = 0;
    QString text;
    friend bool operator==(const Segment&, const Segment&) = default;
};

struct RecognizeOptions
{
    /// Whisper language code ("en", "de", "ru", ...); empty or "auto" detects the language.
    QString language;
    int threads = 0; ///< 0 = half of the cores
};

/// What a run found out besides the text.
struct RecognizeResult
{
    QVector<Segment> segments;
    QString detectedLanguage; ///< the language that was used ("en", ...); empty if unknown
};

class SpeechRecognizer
{
public:
    virtual ~SpeechRecognizer() = default;
    /// Recognises @p pcm16k (mono float, 16 000 Hz, -1..1). @p progress gets 0..100 (may be
    /// empty); @p cancel (may be null) is polled while it runs. @return false with @p error on
    /// failure; a cancelled run returns true with the segments found so far.
    [[nodiscard]] virtual bool recognize(const std::vector<float>& pcm16k,
        const RecognizeOptions& options, const std::function<void(int percent)>& progress,
        const std::atomic<bool>* cancel, RecognizeResult* result, QString* error)
        = 0;
};

/// Sample rate Whisper expects.
inline constexpr int kSampleRate = 16000;

/// True if this build has whisper.cpp.
[[nodiscard]] bool runtimeCompiledIn();
/// The Whisper session of the ggml model file @p modelPath, or nullptr with @p why.
[[nodiscard]] std::unique_ptr<SpeechRecognizer> createWhisperRecognizer(
    const QString& modelPath, QString* why);

} // namespace kk::transcribe
