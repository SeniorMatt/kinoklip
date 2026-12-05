// SPDX-License-Identifier: GPL-3.0-or-later
// WhisperRecognizer — OpenAI Whisper (MIT, github.com/openai/whisper) run by whisper.cpp (MIT,
// github.com/ggml-org/whisper.cpp, vendored in third_party/whisper.cpp) on the CPU. Greedy
// decoding, no translation; the segments carry whisper.cpp's own timestamps (10 ms units).
#include "transcribe/SpeechRecognizer.h"

#include <QCoreApplication>
#include <QThread>

#include <algorithm>

#ifdef KK_HAVE_WHISPER
#include <whisper.h>
#endif

namespace kk::transcribe {

#ifdef KK_HAVE_WHISPER

namespace {

class WhisperRecognizer final : public SpeechRecognizer
{
public:
    explicit WhisperRecognizer(const QString& path)
    {
        whisper_context_params cp = whisper_context_default_params();
        cp.use_gpu = false;
        m_ctx = whisper_init_from_file_with_params(path.toUtf8().constData(), cp);
        if (!m_ctx)
            throw std::runtime_error("the file is not a Whisper model");
    }
    ~WhisperRecognizer() override
    {
        if (m_ctx)
            whisper_free(m_ctx);
    }

    bool recognize(const std::vector<float>& pcm, const RecognizeOptions& options,
        const std::function<void(int)>& progress, const std::atomic<bool>* cancel,
        RecognizeResult* result, QString* error) override
    {
        if (pcm.size() < size_t(kSampleRate) / 2) { // under half a second: nothing to hear
            result->segments.clear();
            return true;
        }
        whisper_full_params p = whisper_full_default_params(WHISPER_SAMPLING_GREEDY);
        p.print_progress = false;
        p.print_realtime = false;
        p.print_special = false;
        p.print_timestamps = false;
        p.translate = false;
        p.no_context = true; // each 30 s window on its own: no runaway repetition across windows
        p.single_segment = false;
        const QByteArray language = options.language.trimmed().toLatin1();
        const bool autoDetect = language.isEmpty() || language == "auto";
        p.language = autoDetect ? "auto" : language.constData();
        p.detect_language
            = false; // "auto" in language detects while decoding; true would stop after it
        p.n_threads
            = options.threads > 0 ? options.threads : std::max(1, QThread::idealThreadCount() / 2);
        struct State
        {
            const std::function<void(int)>* progress;
            const std::atomic<bool>* cancel;
        } state {&progress, cancel};
        p.progress_callback_user_data = &state;
        p.progress_callback = [](whisper_context*, whisper_state*, int percent, void* user) {
            auto* s = static_cast<State*>(user);
            if (s->progress && *s->progress)
                (*s->progress)(percent);
        };
        p.abort_callback_user_data = &state;
        p.abort_callback = [](void* user) {
            auto* s = static_cast<State*>(user);
            return s->cancel && s->cancel->load(std::memory_order_relaxed);
        };
        const int rc = whisper_full(m_ctx, p, pcm.data(), int(pcm.size()));
        const bool cancelled = cancel && cancel->load();
        if (rc != 0 && !cancelled) {
            *error
                = QCoreApplication::translate("kk::transcribe", "Speech recognition failed (%1).")
                      .arg(rc);
            return false;
        }
        result->segments.clear();
        const int n = whisper_full_n_segments(m_ctx);
        for (int i = 0; i < n; ++i) {
            Segment s;
            s.startUs = int64_t(whisper_full_get_segment_t0(m_ctx, i)) * 10000;
            s.endUs = int64_t(whisper_full_get_segment_t1(m_ctx, i)) * 10000;
            s.text = QString::fromUtf8(whisper_full_get_segment_text(m_ctx, i)).trimmed();
            if (!s.text.isEmpty())
                result->segments.push_back(s);
        }
        const int lang = whisper_full_lang_id(m_ctx);
        if (lang >= 0)
            result->detectedLanguage = QString::fromLatin1(whisper_lang_str(lang));
        return true;
    }

private:
    whisper_context* m_ctx = nullptr;
};

} // namespace

bool runtimeCompiledIn()
{
    return true;
}

std::unique_ptr<SpeechRecognizer> createWhisperRecognizer(const QString& modelPath, QString* why)
{
    try {
        return std::make_unique<WhisperRecognizer>(modelPath);
    } catch (const std::exception& e) {
        if (why)
            *why
                = QCoreApplication::translate("kk::transcribe", "The model could not be loaded: %1")
                      .arg(QString::fromUtf8(e.what()));
        return nullptr;
    }
}

#else

bool runtimeCompiledIn()
{
    return false;
}

std::unique_ptr<SpeechRecognizer> createWhisperRecognizer(const QString&, QString* why)
{
    if (why)
        *why = QCoreApplication::translate(
            "kk::transcribe", "This build of Kinoklip has no speech recognition (whisper.cpp).");
    return nullptr;
}

#endif

} // namespace kk::transcribe
