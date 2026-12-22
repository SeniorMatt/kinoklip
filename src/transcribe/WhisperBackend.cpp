// SPDX-License-Identifier: GPL-3.0-or-later
#include "transcribe/WhisperBackend.h"

#include "transcribe/WhisperModels.h"

#include <QCoreApplication>
#include <QDebug>
#include <QDir>
#include <QFileInfo>
#include <QRegularExpression>
#include <QThread>

#ifdef KK_HAVE_WHISPER
#include <ggml-backend.h>
#include <whisper.h>
#endif

#include <mutex>

#include <algorithm>
#include <cstring>

#if defined(Q_OS_LINUX) && defined(Q_PROCESSOR_ARM_64)
#include <asm/hwcap.h>
#include <sys/auxv.h>
#endif

namespace kk::transcribe {

int defaultWhisperThreads(int logicalCpus)
{
    const int hw = std::max(1, logicalCpus);
#if defined(__x86_64__) || defined(_M_X64)
    if (hw >= 4)
        return std::clamp(hw / 2, 1, 8);
#endif
    return std::min(hw, 8);
}

#ifdef KK_HAVE_WHISPER
namespace {

QString g_engineInfo;

#ifdef KK_GGML_BACKEND_DL
// The folder with the CPU variants: only places inside the package, next to the program.
QString variantDir()
{
    const QString app = QCoreApplication::applicationDirPath();
    for (const QString& rel : {QStringLiteral("/kinoklip-ggml"), QStringLiteral("/../lib/kinoklip-ggml")}) {
        const QFileInfo fi(app + rel);
        if (fi.isDir())
            return fi.canonicalFilePath();
    }
    return {};
}
#endif

QString cpuFeatureLine()
{
    QString line;
    ggml_backend_reg_t reg = ggml_backend_reg_by_name("CPU");
    if (!reg)
        return line;
    auto fn = reinterpret_cast<ggml_backend_get_features_t>(
        ggml_backend_reg_get_proc_address(reg, "ggml_backend_get_features"));
    if (!fn)
        return line;
    for (const ggml_backend_feature* f = fn(reg); f && f->name; ++f)
        if (f->value && f->value[0] == '1')
            line += QStringLiteral(" %1").arg(QString::fromUtf8(f->name));
    return line.trimmed();
}

void loadEngine()
{
#ifdef KK_GGML_BACKEND_DL
    const QString dir = variantDir();
    if (dir.isEmpty()) {
        g_engineInfo = QStringLiteral("no CPU variants folder (kinoklip-ggml) in the package");
        qWarning().noquote() << "speech engine:" << g_engineInfo;
        return;
    }
    qunsetenv("GGML_BACKEND_PATH"); // never a folder the user's environment names
    QString chosen;
    QByteArray want = qgetenv("KK_WHISPER_CPU_VARIANT");
#if defined(Q_OS_LINUX) && defined(Q_PROCESSOR_ARM_64)
    // Not ggml's own pick on ARM64: it prefers the SVE builds, which are slower than the NEON ones on
    // 128-bit SVE (Neoverse N2, 33 s of audio: armv8.6_1 2.56 s, armv8.0_1 1.9 s, armv8.2_2 1.65 s).
    if (want.isEmpty()) {
        const unsigned long caps = getauxval(AT_HWCAP);
        const bool dot = caps & HWCAP_ASIMDDP;
        const bool fp16 = (caps & HWCAP_FPHP) && (caps & HWCAP_ASIMDHP);
        want = dot && fp16 ? "armv8.2_2" : dot ? "armv8.2_1" : "armv8.0_1";
    }
#endif
    if (!want.isEmpty()) {
        static const QRegularExpression ok(QStringLiteral("^[A-Za-z0-9._]+$"));
        const QString tag = QString::fromLatin1(want);
        if (ok.match(tag).hasMatch()) {
#ifdef Q_OS_WIN
            const QString file = QStringLiteral("%1/ggml-cpu-%2.dll").arg(dir, tag);
#else
            const QString file = QStringLiteral("%1/libggml-cpu-%2.so").arg(dir, tag);
#endif
            if (QFileInfo::exists(file) && ggml_backend_load(file.toUtf8().constData())) {
                chosen = QStringLiteral("ggml-cpu-") + tag;
                if (qEnvironmentVariableIsSet("KK_WHISPER_CPU_VARIANT"))
                    chosen += QStringLiteral(" (forced)");
            }
        }
    }
    if (chosen.isEmpty()) {
        ggml_backend_load_all_from_path(dir.toUtf8().constData());
        chosen = QStringLiteral("best of the variants in kinoklip-ggml");
    }
    const QString feats = cpuFeatureLine();
    if (!ggml_backend_reg_by_name("CPU")) {
        g_engineInfo = QStringLiteral("no CPU variant could be loaded from %1").arg(dir);
        qWarning().noquote() << "speech engine:" << g_engineInfo;
        return;
    }
    g_engineInfo = QStringLiteral("CPU variant %1, features: %2").arg(chosen, feats);
#else
    g_engineInfo = QStringLiteral("CPU code built in, features: %1").arg(cpuFeatureLine());
#endif
    qInfo().noquote() << "speech engine:" << g_engineInfo;
}

bool engineReady()
{
    static std::once_flag once;
    std::call_once(once, loadEngine);
    return ggml_backend_reg_by_name("CPU") != nullptr;
}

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
        if (!engineReady()) {
            if (error)
                *error = QStringLiteral("The speech engine could not start: %1").arg(g_engineInfo);
            return false;
        }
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
        p.n_threads = options.threads > 0 ? options.threads
                                          : defaultWhisperThreads(QThread::idealThreadCount());
        // Speech detection (Silero): whisper only sees the parts with speech, so it no longer invents
        // lines over silence or music. Times stay on the original timeline (whisper maps them back).
        const QByteArray vad = options.vadModelPath.toUtf8();
        if (!vad.isEmpty() && QFileInfo::exists(options.vadModelPath)) {
            p.vad = true;
            p.vad_model_path = vad.constData();
        }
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
                // not d.t0/d.t1: they are on the silence-free timeline when speech detection is on
                const int64_t tok0 = whisper_full_get_token_t0(ctx, i, t);
                const int64_t tok1 = whisper_full_get_token_t1(ctx, i, t);
                if (d.id >= eot)
                    continue; // timestamp and control tokens
                const char* piece = whisper_full_get_token_text(ctx, i, t);
                if (!piece || !*piece)
                    continue;
                if (piece[0] == ' ')
                    flush();
                if (bytes.empty())
                    wStart = tok0 * 10000;
                bytes += piece;
                wEnd = tok1 * 10000;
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

QString speechEngineInfo()
{
    engineReady();
    return g_engineInfo;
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

QString speechEngineInfo()
{
    return {};
}

#endif

} // namespace kk::transcribe
