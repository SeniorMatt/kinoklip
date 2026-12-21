// SPDX-License-Identifier: GPL-3.0-or-later
#include "transcribe/WhisperBackend.h"

#include "transcribe/WhisperModels.h"

#include <QThread>

#ifdef KK_HAVE_WHISPER
#include <whisper.h>
#endif

#include <algorithm>
#include <cstring>

namespace kk::transcribe {

#ifdef KK_HAVE_WHISPER
namespace {

struct Hooks
{
    const std::atomic<bool>* cancel = nullptr;
    const std::function<void(double)>* progress = nullptr;
};

void silentLog(ggml_log_level, const char*, void*) { }

class WhisperBackend final : public Backend
{
public:
    bool transcribe(const std::vector<float>& pcm, const BackendOptions& options,
        const std::atomic<bool>* cancel, const std::function<void(double)>& progress,
        Transcript* out, QString* error) override
    {
        whisper_log_set(silentLog, nullptr);
        whisper_context_params cp = whisper_context_default_params();
        cp.use_gpu = false;
        whisper_context* ctx = whisper_init_from_file_with_params(
            options.modelPath.toUtf8().constData(), cp);
        if (!ctx) {
            if (error)
                *error = QStringLiteral("The speech model could not be loaded: %1")
                             .arg(options.modelPath);
            return false;
        }
        whisper_full_params p = whisper_full_default_params(WHISPER_SAMPLING_GREEDY);
        const QByteArray lang = options.language.toLatin1();
        p.language = lang.isEmpty() ? "auto" : lang.constData();
        p.detect_language = false; // "auto" in language already detects
        p.translate = false;
        p.token_timestamps = true;
        p.no_context = true;
        p.suppress_nst = true; // no "[Music]" style tags
        p.no_speech_thold = 0.6f;
        p.print_progress = false;
        p.print_realtime = false;
        p.print_timestamps = false;
        p.print_special = false;
        const int hw = std::max(1, QThread::idealThreadCount());
        p.n_threads = options.threads > 0 ? options.threads : std::min(hw, 8);
        Hooks hooks{cancel, &progress};
        p.progress_callback = [](whisper_context*, whisper_state*, int percent, void* user) {
            auto* h = static_cast<Hooks*>(user);
            if (h->progress && *h->progress)
                (*h->progress)(std::clamp(percent / 100.0, 0.0, 1.0));
        };
        p.progress_callback_user_data = &hooks;
        p.abort_callback = [](void* user) {
            auto* h = static_cast<Hooks*>(user);
            return h->cancel && h->cancel->load(std::memory_order_relaxed);
        };
        p.abort_callback_user_data = &hooks;

        const int rc = whisper_full(ctx, p, pcm.data(), int(pcm.size()));
        const bool cancelled = cancel && cancel->load(std::memory_order_relaxed);
        if (cancelled || rc != 0) {
            if (!cancelled && error)
                *error = QStringLiteral("The speech engine failed (code %1).").arg(rc);
            whisper_free(ctx);
            return false;
        }
        collect(ctx, out);
        const int langId = whisper_full_lang_id(ctx);
        out->language = langId >= 0 ? QString::fromLatin1(whisper_lang_str(langId)) : options.language;
        whisper_free(ctx);
        if (progress)
            progress(1.0);
        return true;
    }

private:
    static void collect(whisper_context* ctx, Transcript* out)
    {
        out->segments.clear();
        const whisper_token eot = whisper_token_eot(ctx);
        const int n = whisper_full_n_segments(ctx);
        for (int i = 0; i < n; ++i) {
            Segment seg;
            seg.startUs = int64_t(whisper_full_get_segment_t0(ctx, i)) * 10000;
            seg.endUs = int64_t(whisper_full_get_segment_t1(ctx, i)) * 10000;
            seg.text = QString::fromUtf8(whisper_full_get_segment_text(ctx, i)).trimmed();
            // Group tokens into words: a token that starts with a space begins a new word.
            std::string bytes;
            int64_t wStart = 0, wEnd = 0;
            auto flush = [&] {
                const QString text = QString::fromUtf8(bytes.data(), int(bytes.size())).trimmed();
                if (!text.isEmpty()) {
                    Word w;
                    w.text = text;
                    w.startUs = std::clamp(wStart, seg.startUs, seg.endUs);
                    w.endUs = std::clamp(std::max(wEnd, wStart), w.startUs, seg.endUs);
                    seg.words.append(w);
                }
                bytes.clear();
            };
            const int nt = whisper_full_n_tokens(ctx, i);
            for (int t = 0; t < nt; ++t) {
                const whisper_token_data d = whisper_full_get_token_data(ctx, i, t);
                if (d.id >= eot)
                    continue; // timestamp and control tokens
                const char* piece = whisper_full_get_token_text(ctx, i, t);
                if (!piece || !*piece)
                    continue;
                if (piece[0] == ' ')
                    flush();
                if (bytes.empty())
                    wStart = d.t0 * 10000;
                bytes += piece;
                wEnd = d.t1 * 10000;
            }
            flush();
            if (!seg.text.isEmpty() || !seg.words.isEmpty())
                out->segments.append(seg);
        }
    }
};

} // namespace

std::unique_ptr<Backend> makeWhisperBackend()
{
    return std::make_unique<WhisperBackend>();
}

#else // !KK_HAVE_WHISPER

namespace {
class MissingBackend final : public Backend
{
public:
    bool transcribe(const std::vector<float>&, const BackendOptions&, const std::atomic<bool>*,
        const std::function<void(double)>&, Transcript*, QString* error) override
    {
        if (error)
            *error = whisperUnavailableReason();
        return false;
    }
};
} // namespace

std::unique_ptr<Backend> makeWhisperBackend()
{
    return std::make_unique<MissingBackend>();
}

#endif

} // namespace kk::transcribe
