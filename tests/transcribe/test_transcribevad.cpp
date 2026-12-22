// SPDX-License-Identifier: GPL-3.0-or-later
// Speech detection (Silero VAD) and the speech engine's CPU selection.
//  - pure checks (always run): the pinned VAD model entry, the thread count, the engine starts and says
//    which CPU variant it chose;
//  - real checks (need KK_WHISPER_MODEL, KK_WHISPER_VAD, KK_WHISPER_CLIP; CI downloads them pinned by
//    hash): speech, a long silence, speech again keeps the word times on the original timeline; music and
//    noise alone give no subtitles; "speed" prints the time of one run (CI runs it once with
//    KK_WHISPER_CPU_VARIANT=<baseline> and once without to compare the variants).
#include "transcribe/WhisperBackend.h"
#include "transcribe/WhisperModels.h"

#include <QElapsedTimer>
#include <QFile>
#include <QTest>
#include <QtMath>

#include <atomic>
#include <random>

using namespace kk;
using namespace kk::transcribe;

namespace {

// 16 kHz mono 16-bit WAV (the whisper.cpp sample) to float samples.
std::vector<float> readWav(const QString& path)
{
    QFile f(path);
    std::vector<float> out;
    if (!f.open(QIODevice::ReadOnly))
        return out;
    const QByteArray d = f.readAll();
    const int at = d.indexOf("data");
    if (at < 0 || d.size() < at + 8)
        return out;
    const auto* s = reinterpret_cast<const qint16*>(d.constData() + at + 8);
    const qsizetype n = (d.size() - at - 8) / 2;
    out.resize(size_t(n));
    for (qsizetype i = 0; i < n; ++i)
        out[size_t(i)] = float(s[i]) / 32768.0f;
    return out;
}

struct Paths
{
    QString model, vad, clip;
    bool ok() const
    {
        return QFile::exists(model) && QFile::exists(vad) && QFile::exists(clip) && whisperAvailable();
    }
};

Paths paths()
{
    return {qEnvironmentVariable("KK_WHISPER_MODEL"), qEnvironmentVariable("KK_WHISPER_VAD"),
        qEnvironmentVariable("KK_WHISPER_CLIP")};
}

bool run(const std::vector<float>& pcm, bool vad, Transcript* t, QString* error)
{
    const Paths p = paths();
    BackendOptions o;
    o.modelPath = p.model;
    o.language = QStringLiteral("en");
    if (vad)
        o.vadModelPath = p.vad;
    auto backend = makeWhisperBackend();
    return backend->transcribe(pcm, o, nullptr, {}, t, error);
}

// all words (lower case) with their start in seconds
QList<QPair<QString, double>> words(const Transcript& t)
{
    QList<QPair<QString, double>> w;
    for (const Segment& s : t.segments)
        for (const Word& x : s.words)
            w.append({x.text.toLower(), double(x.startUs) / 1e6});
    return w;
}

} // namespace

class TestTranscribeVad : public QObject
{
    Q_OBJECT
private slots:
    void vadModelIsPinned()
    {
        const matting::ModelInfo& m = whisperVadModel();
        QCOMPARE(m.sizeBytes, qint64(885098));
        QCOMPARE(m.sha256.size(), 64);
        QVERIFY(m.url.toString().startsWith(QStringLiteral("https://huggingface.co/ggml-org/whisper-vad/resolve/")));
        QVERIFY(m.url.toString().contains(QStringLiteral("9ffd54a1e1ee413ddf265af9913beaf518d1639b")));
        QVERIFY(m.licence.contains(QStringLiteral("MIT")));
        QVERIFY(!m.fileName.isEmpty());
    }

    void threadCount()
    {
        QCOMPARE(defaultWhisperThreads(0), 1);
        QCOMPARE(defaultWhisperThreads(1), 1);
        QCOMPARE(defaultWhisperThreads(2), 2);
        for (int hw : {3, 4, 8, 16, 32, 64}) {
            const int n = defaultWhisperThreads(hw);
            QVERIFY2(n >= 1 && n <= 8 && n <= hw, qPrintable(QString::number(hw)));
        }
    }

    void engineStartsAndSaysWhichVariant()
    {
        if (!whisperAvailable())
            QSKIP("This build has no speech engine.");
        const QString info = speechEngineInfo();
        qInfo().noquote() << "speech engine:" << info;
        QVERIFY2(!info.isEmpty(), "no engine info");
        QVERIFY2(!info.startsWith(QStringLiteral("no ")), qPrintable(info));
    }

    void speechSilenceSpeechKeepsTheTimeline()
    {
        const Paths p = paths();
        if (!p.ok())
            QSKIP("KK_WHISPER_MODEL / KK_WHISPER_VAD / KK_WHISPER_CLIP not set.");
        const std::vector<float> clip = readWav(p.clip);
        QVERIFY(clip.size() > 16000 * 5);
        const double clipSec = double(clip.size()) / 16000.0;
        const int gapSec = 25;
        std::vector<float> pcm = clip;
        std::mt19937 rng(7);
        std::normal_distribution<float> hiss(0.0f, 0.0005f); // room tone, not digital zero
        for (int i = 0; i < gapSec * 16000; ++i)
            pcm.push_back(hiss(rng));
        pcm.insert(pcm.end(), clip.begin(), clip.end());

        Transcript t;
        QString err;
        QVERIFY2(run(pcm, true, &t, &err), qPrintable(err));
        const auto w = words(t);
        qInfo() << "words:" << w.size();
        // jfk.wav says "country" twice: the clip's two hits come first, the repeat's two come after the gap
        std::vector<double> hits;
        for (const auto& x : w)
            if (x.first.contains(QStringLiteral("country")))
                hits.push_back(x.second);
        QVERIFY2(hits.size() >= 4, qPrintable(QStringLiteral("'country' heard %1 times, want 4").arg(hits.size())));
        const double secondPart = clipSec + gapSec;
        QVERIFY2(hits[0] < clipSec, qPrintable(QString::number(hits[0])));
        // the repeated sentence sits at the same place inside its part, after the silence
        QVERIFY2(hits[2] > secondPart && hits[2] < secondPart + clipSec, qPrintable(QString::number(hits[2])));
        QVERIFY2(qAbs((hits[2] - secondPart) - hits[0]) < 1.5,
            qPrintable(QStringLiteral("%1 vs %2").arg(hits[2] - secondPart).arg(hits[0])));
        QVERIFY2(qAbs((hits[3] - secondPart) - hits[1]) < 1.5,
            qPrintable(QStringLiteral("%1 vs %2").arg(hits[3] - secondPart).arg(hits[1])));
        // nothing is placed in the long silence
        for (const Segment& s : t.segments) {
            const double a = double(s.startUs) / 1e6, b = double(s.endUs) / 1e6;
            QVERIFY2(!(a > clipSec + 3 && b < secondPart - 3), "a line inside the silence");
        }
    }

    void musicAndNoiseAloneGiveNoSubtitles()
    {
        const Paths p = paths();
        if (!p.ok())
            QSKIP("KK_WHISPER_MODEL / KK_WHISPER_VAD / KK_WHISPER_CLIP not set.");
        std::vector<float> pcm;
        std::mt19937 rng(3);
        std::normal_distribution<float> hiss(0.0f, 0.05f);
        const int n = 16000 * 20;
        pcm.resize(size_t(n));
        for (int i = 0; i < n; ++i) {
            const double t = double(i) / 16000.0;
            // a steady chord with a slow beat, plus noise: music-like, no speech
            const double chord = std::sin(2 * M_PI * 220 * t) + 0.7 * std::sin(2 * M_PI * 277.18 * t)
                + 0.5 * std::sin(2 * M_PI * 329.63 * t);
            pcm[size_t(i)] = float(0.15 * chord * (0.6 + 0.4 * std::sin(2 * M_PI * 2.0 * t))) + hiss(rng);
        }
        Transcript t;
        QString err;
        QVERIFY2(run(pcm, true, &t, &err), qPrintable(err));
        QString all;
        for (const Segment& s : t.segments)
            all += s.text + QLatin1Char('|');
        QVERIFY2(t.segments.isEmpty(), qPrintable(all));
    }

    void speed()
    {
        const Paths p = paths();
        if (!p.ok() || qEnvironmentVariable("KK_WHISPER_SPEED").isEmpty())
            QSKIP("KK_WHISPER_SPEED not set.");
        const std::vector<float> clip = readWav(p.clip);
        std::vector<float> pcm;
        for (int i = 0; i < 3; ++i)
            pcm.insert(pcm.end(), clip.begin(), clip.end());
        Transcript t;
        QString err;
        QElapsedTimer timer;
        timer.start();
        QVERIFY2(run(pcm, true, &t, &err), qPrintable(err));
        const double sec = double(timer.elapsed()) / 1000.0;
        // one greppable line for the CI log
        qInfo().noquote() << QStringLiteral("SPEED %1 s for %2 s of audio | %3")
                                 .arg(sec, 0, 'f', 2).arg(double(pcm.size()) / 16000.0, 0, 'f', 1)
                                 .arg(speechEngineInfo());
    }
};

QTEST_MAIN(TestTranscribeVad)
#include "test_transcribevad.moc"
