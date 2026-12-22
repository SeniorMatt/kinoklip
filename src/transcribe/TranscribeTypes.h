// SPDX-License-Identifier: GPL-3.0-or-later
// Transcribe — types shared by the speech-to-text pieces behind Timeline > Create Subtitles from
// Audio (spec 290): a transcript with word times, and the backend interface the real engine
// (whisper.cpp, WhisperBackend.h) and the tests' fake both implement.
#pragma once

#include <QString>
#include <QVector>

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

namespace kk::transcribe {

/// One spoken word with its time (µs from the start of the transcribed audio).
struct Word
{
    QString text; ///< no white space inside; punctuation stays attached
    int64_t startUs = 0;
    int64_t endUs = 0;
    friend bool operator==(const Word&, const Word&) = default;
};

/// A phrase the engine heard: its text, its time and (when the engine gives them) its words.
struct Segment
{
    int64_t startUs = 0;
    int64_t endUs = 0;
    QString text;
    QVector<Word> words; ///< may be empty: the words are then spread over the segment
    friend bool operator==(const Segment&, const Segment&) = default;
};

struct Transcript
{
    QVector<Segment> segments;
    QString language; ///< the language the engine used / detected (ISO 639-1), may be empty
};

/// What a backend is told about one run.
struct BackendOptions
{
    QString modelPath; ///< the model file (WhisperModels)
    QString language; ///< ISO 639-1 code; empty = detect it
    int threads = 0; ///< 0 = pick from the CPU (defaultWhisperThreads)
    QString vadModelPath; ///< Silero speech detector; empty = no detection, whisper hears everything
};

/// A speech-to-text engine. transcribe() runs on a worker thread and may take minutes.
class Backend
{
public:
    virtual ~Backend() = default;
    /// Transcribes @p pcm (16 kHz, mono, float -1..1). @p cancel (may be null) is polled often;
    /// @p progress (may be empty) gets 0..1. On failure (or cancel) returns false; a failure sets
    /// @p error, a cancel leaves it empty.
    virtual bool transcribe(const std::vector<float>& pcm, const BackendOptions& options,
        const std::atomic<bool>* cancel, const std::function<void(double)>& progress,
        Transcript* out, QString* error)
        = 0;
};

/// Makes the backend of a run (called on the worker thread). Tests pass one that returns a fake.
using BackendFactory = std::function<std::unique_ptr<Backend>()>;

/// Sample rate the engine reads.
inline constexpr int kSampleRate = 16000;

} // namespace kk::transcribe
