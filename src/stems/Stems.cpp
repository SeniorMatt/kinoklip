// SPDX-License-Identifier: GPL-3.0-or-later
// Open-Unmix (Stöter, Uhlich, Liutkus, Mitsufuji; MIT) run with ONNX Runtime on the CPU. The
// STFT around the network is the one of open-unmix-pytorch (torch.stft, centred, Hann).
#include "stems/Stems.h"

#include "media/AudioDecoder.h"
#include "media/WavWriter.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QStandardPaths>
#include <QThread>

extern "C" {
#include <libavutil/channel_layout.h>
#include <libswresample/swresample.h>
}

#include <algorithm>
#include <cmath>
#include <complex>
#include <mutex>

#ifdef KK_HAVE_ONNXRUNTIME
#include <onnxruntime_cxx_api.h>
#endif

namespace kk::stems {

namespace {

QString tr(const char* text)
{
    return QCoreApplication::translate("kk::stems", text);
}

BackendFactory& testFactory()
{
    static BackendFactory factory;
    return factory;
}

using Complex = std::complex<float>;

/// Iterative radix-2 FFT of kFft points.
void fft(std::vector<Complex>& a, bool inverse)
{
    static const std::vector<Complex> roots = [] {
        std::vector<Complex> r(kFft / 2);
        for (int i = 0; i < kFft / 2; ++i)
            r[size_t(i)] = std::polar(1.0, -2.0 * M_PI * i / kFft);
        return r;
    }();
    for (int i = 1, j = 0; i < kFft; ++i) {
        int bit = kFft >> 1;
        for (; j & bit; bit >>= 1)
            j ^= bit;
        j |= bit;
        if (i < j)
            std::swap(a[size_t(i)], a[size_t(j)]);
    }
    for (int len = 2; len <= kFft; len <<= 1) {
        const int step = kFft / len;
        for (int i = 0; i < kFft; i += len) {
            for (int k = 0; k < len / 2; ++k) {
                const Complex w = inverse ? std::conj(roots[size_t(k * step)]) : roots[size_t(k * step)];
                const Complex u = a[size_t(i + k)];
                const Complex v = a[size_t(i + k + len / 2)] * w;
                a[size_t(i + k)] = u + v;
                a[size_t(i + k + len / 2)] = u - v;
            }
        }
    }
}

const std::vector<float>& window()
{
    static const std::vector<float> w = [] {
        std::vector<float> v(kFft);
        for (int i = 0; i < kFft; ++i)
            v[size_t(i)] = float(0.5 - 0.5 * std::cos(2.0 * M_PI * i / kFft));
        return v;
    }();
    return w;
}

/// Interleaved stereo float at @p from Hz to @p to Hz; the filter's delay is taken out.
std::vector<float> resample(const std::vector<float>& in, int from, int to)
{
    AVChannelLayout stereo = AV_CHANNEL_LAYOUT_STEREO;
    SwrContext* swr = nullptr;
    if (swr_alloc_set_opts2(&swr, &stereo, AV_SAMPLE_FMT_FLT, to, &stereo, AV_SAMPLE_FMT_FLT, from,
            0, nullptr)
            < 0
        || swr_init(swr) < 0) {
        swr_free(&swr);
        return {};
    }
    const int frames = int(in.size() / 2);
    const int room = int(int64_t(frames) * to / from) + 4096;
    std::vector<float> out(size_t(room) * 2);
    auto* dst = reinterpret_cast<uint8_t*>(out.data());
    const auto* src = reinterpret_cast<const uint8_t*>(in.data());
    int done = std::max(0, swr_convert(swr, &dst, room, &src, frames));
    dst = reinterpret_cast<uint8_t*>(out.data() + size_t(done) * 2);
    done += std::max(0, swr_convert(swr, &dst, room - done, nullptr, 0));
    swr_free(&swr);
    out.resize(size_t(done) * 2);
    return out;
}

#ifdef KK_HAVE_ONNXRUNTIME
class OnnxBackend final : public Backend
{
public:
    explicit OnnxBackend(const QString& path)
    {
        static Ort::Env env(ORT_LOGGING_LEVEL_ERROR, "kinoklip-stems");
        Ort::SessionOptions options;
        options.SetIntraOpNumThreads(std::max(1, QThread::idealThreadCount() / 2));
        options.SetInterOpNumThreads(1);
        options.SetGraphOptimizationLevel(GraphOptimizationLevel::ORT_ENABLE_ALL);
#ifdef _WIN32
        m_session = std::make_unique<Ort::Session>(env, path.toStdWString().c_str(), options);
#else
        m_session = std::make_unique<Ort::Session>(env, path.toStdString().c_str(), options);
#endif
    }

    bool run(const std::vector<float>& mag, int frames, std::vector<float>& out,
        QString* error) override
    {
        try {
            Ort::MemoryInfo mem = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
            const std::array<int64_t, 4> shape {1, 2, kBins, frames};
            Ort::Value input = Ort::Value::CreateTensor<float>(mem,
                const_cast<float*>(mag.data()), mag.size(), shape.data(), shape.size());
            const char* in[] = {"mag"};
            const char* names[] = {"stems"};
            auto result = m_session->Run(Ort::RunOptions {nullptr}, in, &input, 1, names, 1);
            const size_t n = result[0].GetTensorTypeAndShapeInfo().GetElementCount();
            if (n != mag.size() * kStems)
                throw std::runtime_error("unexpected output of the model");
            const float* data = result[0].GetTensorData<float>();
            out.assign(data, data + n);
            return true;
        } catch (const std::exception& e) {
            if (error)
                *error = QString::fromUtf8(e.what());
            return false;
        }
    }

private:
    std::unique_ptr<Ort::Session> m_session;
};
#endif

} // namespace

QStringList stemNames()
{
    return {tr("Vocals"), tr("Drums"), tr("Bass"), tr("Other")};
}

const matting::ModelInfo& model()
{
    static const matting::ModelInfo info {
        QStringLiteral("open-unmix-umxhq"),
        QStringLiteral("Open-Unmix UMX-HQ"),
        tr("Splits a song into vocals, drums, bass and the rest."),
        QStringLiteral("umxhq.onnx"),
        142496426,
        QStringLiteral("b26b5f5a4ff0e919825d28b355bac648908a271f00990bf8ca2f238c87863ec9"),
        QUrl(QStringLiteral("https://huggingface.co/rostrumstudios/umxhq/resolve/"
                            "6fbcfeab53e846b0fdbf4ae94ea5217453f785b9/umxhq.onnx")),
        QStringLiteral("MIT"),
        QUrl(QStringLiteral("https://zenodo.org/records/3370489")),
        QUrl(QStringLiteral("https://github.com/sigsep/open-unmix-pytorch")),
        tr("Needs about 1 GB of memory while it works. The file is a conversion of the authors' "
           "model, published on Hugging Face by another person."),
    };
    return info;
}

bool available()
{
#ifdef KK_HAVE_ONNXRUNTIME
    return true;
#else
    return bool(testFactory());
#endif
}

void setBackendFactoryForTests(BackendFactory factory)
{
    testFactory() = std::move(factory);
}

bool hasTestBackend()
{
    return bool(testFactory());
}

std::unique_ptr<Backend> makeBackend(const QString& path, QString* error)
{
    if (testFactory())
        return testFactory()();
#ifdef KK_HAVE_ONNXRUNTIME
    try {
        return std::make_unique<OnnxBackend>(path);
    } catch (const std::exception& e) {
        if (error)
            *error = QString::fromUtf8(e.what());
    }
#else
    Q_UNUSED(path);
    if (error)
        *error = tr("This build cannot run AI models.");
#endif
    return nullptr;
}

bool separate(Backend& backend, const std::vector<float>& stereo,
    std::array<std::vector<float>, kStems>& out, QString* error)
{
    const int samples = int(stereo.size() / 2);
    for (auto& s : out)
        s.assign(size_t(samples) * 2, 0.f);
    if (samples <= 0)
        return true;
    // Centred frames: half a window of the signal mirrored at both ends.
    const int frames = 1 + samples / kHop;
    const auto mirrored = [samples](int i) {
        if (samples == 1)
            return 0;
        const int period = 2 * (samples - 1);
        i = ((i % period) + period) % period;
        return i < samples ? i : period - i;
    };
    std::vector<Complex> spectrum(size_t(2) * kBins * size_t(frames));
    std::vector<float> mag(spectrum.size());
    std::vector<Complex> buffer(kFft);
    const std::vector<float>& w = window();
    const auto at = [frames](int c, int bin, int t) {
        return (size_t(c) * kBins + size_t(bin)) * size_t(frames) + size_t(t);
    };
    for (int c = 0; c < 2; ++c) {
        for (int t = 0; t < frames; ++t) {
            for (int i = 0; i < kFft; ++i)
                buffer[size_t(i)]
                    = stereo[size_t(mirrored(t * kHop - kFft / 2 + i)) * 2 + size_t(c)] * w[size_t(i)];
            fft(buffer, false);
            for (int bin = 0; bin < kBins; ++bin) {
                spectrum[at(c, bin, t)] = buffer[size_t(bin)];
                mag[at(c, bin, t)] = std::abs(buffer[size_t(bin)]);
            }
        }
    }
    std::vector<float> estimate;
    if (!backend.run(mag, frames, estimate, error) || estimate.size() != mag.size() * kStems)
        return false;

    std::vector<float> weight(size_t(samples), 0.f);
    for (int t = 0; t < frames; ++t) {
        for (int i = 0; i < kFft; ++i) {
            const int n = t * kHop - kFft / 2 + i;
            if (n >= 0 && n < samples)
                weight[size_t(n)] += w[size_t(i)] * w[size_t(i)];
        }
    }
    for (int stem = 0; stem < kStems; ++stem) {
        for (int c = 0; c < 2; ++c) {
            for (int t = 0; t < frames; ++t) {
                for (int bin = 0; bin < kBins; ++bin) {
                    const size_t k = at(c, bin, t);
                    float total = 0.f;
                    for (int s = 0; s < kStems; ++s)
                        total += estimate[size_t(s) * mag.size() + k] * estimate[size_t(s) * mag.size() + k];
                    const float own = estimate[size_t(stem) * mag.size() + k];
                    // Nothing claimed: it belongs to the rest.
                    const float mask
                        = total > 1e-12f ? own * own / total : stem == kStems - 1 ? 1.f : 0.f;
                    buffer[size_t(bin)] = spectrum[k] * mask;
                    if (bin > 0 && bin < kBins - 1)
                        buffer[size_t(kFft - bin)] = std::conj(buffer[size_t(bin)]);
                }
                fft(buffer, true);
                for (int i = 0; i < kFft; ++i) {
                    const int n = t * kHop - kFft / 2 + i;
                    if (n >= 0 && n < samples)
                        out[size_t(stem)][size_t(n) * 2 + size_t(c)]
                            += buffer[size_t(i)].real() / kFft * w[size_t(i)];
                }
            }
            for (int n = 0; n < samples; ++n) {
                if (weight[size_t(n)] > 1e-8f)
                    out[size_t(stem)][size_t(n) * 2 + size_t(c)] /= weight[size_t(n)];
            }
        }
    }
    return true;
}

QStringList outputFiles(const Request& request)
{
    QStringList files;
    for (const QString& stem : stemNames())
        files.append(QDir(request.directory)
                .filePath(QStringLiteral("%1 - %2.wav").arg(request.baseName, stem)));
    return files;
}

QString stemsDirectory(const QString& path, int audioTrack)
{
    const QFileInfo file(path);
    const QString key = QStringLiteral("%1|%2|%3|%4|%5")
                            .arg(file.absoluteFilePath())
                            .arg(file.size())
                            .arg(file.lastModified().toMSecsSinceEpoch())
                            .arg(audioTrack)
                            .arg(model().id);
    const QByteArray hash
        = QCryptographicHash::hash(key.toUtf8(), QCryptographicHash::Sha1).toHex().left(16);
    return QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)
        + QStringLiteral("/stems/") + QString::fromLatin1(hash);
}

bool separateFile(const Request& request, const std::atomic<bool>* cancel,
    const std::function<void(double)>& progress, QString* error)
{
    const QStringList files = outputFiles(request);
    if (std::all_of(files.begin(), files.end(), [](const QString& f) { return QFile::exists(f); }))
        return true;
    const auto fail = [&](const QString& why) {
        if (error)
            *error = why;
        return false;
    };
    media::AudioDecoder decoder;
    QString why;
    if (!decoder.open(request.path, &why, request.audioTrack))
        return fail(why);
    std::unique_ptr<Backend> backend = makeBackend(matting::modelPath(model()), &why);
    if (!backend)
        return fail(why);
    if (!QDir().mkpath(request.directory))
        return fail(tr("The folder for the stems could not be made."));

    constexpr int rate = media::AudioDecoder::kSampleRate;
    // Multiples of 160 samples: a whole number of samples at 44.1 kHz too.
    constexpr int64_t kCore = 30 * rate; // one piece
    constexpr int64_t kContext = 2 * rate; // heard before and after it, then dropped
    constexpr int64_t kFade = rate / 2; // the pieces cross over

    std::array<media::WavWriter, kStems> writers;
    const auto discard = [&](const QString& why_) {
        for (int i = 0; i < kStems; ++i) {
            writers[size_t(i)].close();
            QFile::remove(files[i] + QStringLiteral(".part"));
        }
        return why_.isEmpty() ? false : fail(why_);
    };
    for (int i = 0; i < kStems; ++i) {
        if (!writers[size_t(i)].open(files[i] + QStringLiteral(".part"), rate, 2, 24))
            return discard(writers[size_t(i)].error());
    }

    const int64_t total = decoder.lengthSamples();
    std::array<std::vector<float>, kStems> tail; // what the piece before knows of this one
    for (int64_t start = 0; start < total; start += kCore) {
        if (cancel && cancel->load())
            return discard({});
        const int64_t from = start - kContext;
        const int64_t length = kContext + kCore + kFade + kContext;
        std::vector<float> mix(size_t(length) * 2);
        decoder.read(from, mix.data(), int(length));
        std::array<std::vector<float>, kStems> parts;
        if (!separate(*backend, resample(mix, rate, kModelRate), parts, &why))
            return discard(why);
        for (auto& p : parts) {
            p = resample(p, kModelRate, rate);
            p.resize(size_t(length) * 2, 0.f);
        }
        // The rest is what the three leave of the mix, so the four add up to it.
        for (size_t n = 0; n < mix.size(); ++n)
            parts[3][n] = mix[n] - parts[0][n] - parts[1][n] - parts[2][n];
        const int64_t core = std::min(kCore, total - start);
        for (int i = 0; i < kStems; ++i) {
            float* body = parts[size_t(i)].data() + kContext * 2;
            std::vector<float>& before = tail[size_t(i)];
            for (size_t n = 0; n < before.size(); ++n) {
                const float mixIn = float(n / 2 + 1) / float(before.size() / 2 + 1);
                body[n] = before[n] + (body[n] - before[n]) * mixIn;
            }
            if (!writers[size_t(i)].write(body, core))
                return discard(writers[size_t(i)].error());
            before.assign(body + kCore * 2, body + (kCore + kFade) * 2);
        }
        if (progress)
            progress(double(start + core) / double(total));
    }
    for (int i = 0; i < kStems; ++i) {
        if (!writers[size_t(i)].close())
            return discard(writers[size_t(i)].error());
    }
    for (int i = 0; i < kStems; ++i) {
        QFile::remove(files[i]);
        if (!QFile::rename(files[i] + QStringLiteral(".part"), files[i]))
            return discard(tr("The stems could not be saved."));
    }
    return true;
}

} // namespace kk::stems
