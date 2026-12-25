// SPDX-License-Identifier: GPL-3.0-or-later
// Separate Stems (spec 390). With a stand-in model: the pieces around the network (transforms,
// resampling, chunks, files, the dialog). With KK_STEMS_MODEL (the ONNX file) and KK_WHISPER_CLIP
// (a speech .wav) set, as in CI: the real model on a mix whose parts are known.
#include "core/EditOps.h"
#include "core/MediaPool.h"
#include "core/Project.h"
#include "core/Timeline.h"
#include "media/AudioDecoder.h"
#include "media/WavWriter.h"
#include "stems/Stems.h"
#include "ui/dialogs/StemsDialog.h"

#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>

#include <cmath>
#include <numbers>
#include <random>

using namespace kk;

namespace {

constexpr int kRate = 48000;
using Samples = std::vector<float>; ///< interleaved stereo

/// Gives everything below 300 Hz to the bass and the rest to the vocals.
class SplitBackend : public stems::Backend
{
public:
    bool run(const std::vector<float>& mag, int frames, std::vector<float>& out, QString*) override
    {
        out.assign(mag.size() * stems::kStems, 0.f);
        const int low = 300 * stems::kFft / stems::kModelRate;
        for (size_t i = 0; i < mag.size(); ++i) {
            const int bin = int(i / size_t(frames) % stems::kBins);
            out[size_t(bin < low ? 2 : 0) * mag.size() + i] = 1.f;
        }
        return true;
    }
};

bool writeWav(const QString& path, const Samples& s)
{
    media::WavWriter w;
    return w.open(path, kRate, 2, 24) && w.write(s.data(), int64_t(s.size() / 2)) && w.close();
}

Samples readWav(const QString& path)
{
    media::AudioDecoder d;
    if (!d.open(path))
        return {};
    Samples s(size_t(d.lengthSamples()) * 2);
    d.read(0, s.data(), int(d.lengthSamples()));
    return s;
}

void addTone(Samples& s, double hz, double level)
{
    for (size_t i = 0; i < s.size() / 2; ++i) {
        const float v = float(level * std::sin(2.0 * std::numbers::pi * hz * double(i) / kRate));
        s[i * 2] += v;
        s[i * 2 + 1] += v;
    }
}

double rms(const Samples& a, const Samples& b, size_t from, size_t to)
{
    double sum = 0.0;
    for (size_t i = from; i < to; ++i)
        sum += double(a[i] - b[i]) * double(a[i] - b[i]);
    return std::sqrt(sum / double(to - from));
}

/// Signal to distortion ratio in dB of an estimate of @p truth.
double sdr(const Samples& truth, const Samples& estimate)
{
    double signal = 0.0, noise = 0.0;
    for (size_t i = 0; i < truth.size() && i < estimate.size(); ++i) {
        signal += double(truth[i]) * truth[i];
        noise += double(truth[i] - estimate[i]) * double(truth[i] - estimate[i]);
    }
    return 10.0 * std::log10((signal + 1e-12) / (noise + 1e-12));
}

} // namespace

class TestStems : public QObject
{
    Q_OBJECT
private slots:
    void initTestCase() { QStandardPaths::setTestModeEnabled(true); }
    void cleanup() { stems::setBackendFactoryForTests({}); }

    void stemsAddUpAndStayInTime()
    {
        stems::setBackendFactoryForTests([] { return std::make_unique<SplitBackend>(); });
        QTemporaryDir dir;
        // 65 s: three pieces. A low and a high tone, and clicks at known samples.
        Samples low(size_t(65 * kRate) * 2), high(low.size());
        addTone(low, 80.0, 0.3);
        addTone(high, 2000.0, 0.2);
        Samples mix(low.size());
        for (size_t i = 0; i < mix.size(); ++i)
            mix[i] = low[i] + high[i];
        const size_t clicks[] = {12345, size_t(30 * kRate) - 7, size_t(61 * kRate) + 3};
        for (const size_t c : clicks) {
            for (int k = -2; k <= 2; ++k)
                mix[(c + size_t(k)) * 2] += 0.4f * float(3 - std::abs(k)) / 3.f;
        }
        const QString path = dir.filePath(QStringLiteral("song.wav"));
        QVERIFY(writeWav(path, mix));

        stems::Request request {path, -1, dir.filePath(QStringLiteral("out")), QStringLiteral("song")};
        std::atomic<bool> cancel {true};
        QString error;
        QVERIFY(!stems::separateFile(request, &cancel, {}, &error));
        QVERIFY(error.isEmpty());
        QVERIFY(QDir(request.directory).isEmpty());

        double last = 0.0;
        QVERIFY2(stems::separateFile(request, nullptr, [&](double p) { last = p; }, &error),
            qPrintable(error));
        QCOMPARE(last, 1.0);
        const QStringList files = stems::outputFiles(request);
        std::array<Samples, stems::kStems> out;
        for (int i = 0; i < stems::kStems; ++i) {
            out[size_t(i)] = readWav(files[i]);
            QCOMPARE(out[size_t(i)].size(), mix.size());
        }
        Samples sum(mix.size());
        for (const Samples& s : out) {
            for (size_t i = 0; i < sum.size(); ++i)
                sum[i] += s[i];
        }
        QVERIFY(rms(sum, mix, 0, mix.size()) < 1e-5);
        // Away from the clicks each tone is where it belongs, across the joins too.
        const size_t from = size_t(29 * kRate) * 2 + 40000, to = size_t(33 * kRate) * 2;
        QVERIFY(rms(out[2], low, from, to) < 0.01);
        QVERIFY(rms(out[0], high, from, to) < 0.01);
        // The clicks peak on their sample.
        for (const size_t c : clicks) {
            size_t peak = c - 100;
            const auto level = [&](size_t n) { return out[0][n * 2] - high[n * 2]; };
            for (size_t n = c - 100; n < c + 100; ++n) {
                if (level(n) > level(peak))
                    peak = n;
            }
            QCOMPARE(peak, c);
        }
    }

    void dialogPutsStemsUnderTheClip()
    {
        stems::setBackendFactoryForTests([] { return std::make_unique<SplitBackend>(); });
        QTemporaryDir dir;
        Samples mix(size_t(4 * kRate) * 2);
        addTone(mix, 440.0, 0.3);
        const QString path = dir.filePath(QStringLiteral("tune.wav"));
        QVERIFY(writeWav(path, mix));
        Project project;
        const QString id = project.importMedia({path}).importedIds.value(0);
        QVERIFY(!id.isEmpty());
        ClipData clip;
        clip.kind = ClipKind::Media;
        clip.mediaId = id;
        clip.start = 10;
        clip.duration = 50;
        clip.sourceInUs = 1'000'000;
        clip.sourceDurationUs = 4'000'000;
        project.beginEdit(QStringLiteral("clip"));
        const quint64 placed = editops::overwriteClip(
            project.timeline()->mutableData(), {TrackType::Audio, 0}, clip);
        project.endEdit();
        const auto tracks = project.timeline()->data().audioTracks.size();

        StemsDialog dialog(&project, {}, {placed});
        QVERIFY(!dialog.isEmpty());
        dialog.start();
        QTRY_COMPARE_WITH_TIMEOUT(dialog.result(), int(QDialog::Accepted), 30000);
        const TimelineData& data = project.timeline()->data();
        QCOMPARE(data.audioTracks.size(), tracks + 4);
        QVERIFY(!editops::clipById(data, placed)->enabled);
        for (size_t t = tracks; t < data.audioTracks.size(); ++t) {
            const ClipData& part = data.audioTracks[t].clips.at(0);
            QCOMPARE(part.start, 10);
            QCOMPARE(part.duration, 50);
            QCOMPARE(part.sourceInUs, 1'000'000);
            QVERIFY(part.enabled && part.mediaId != id);
        }
        QCOMPARE(data.audioTracks[tracks].name, stems::stemNames().first());
        // Asked again: the same files, no new pool items.
        const auto items = project.mediaPool()->state().items.size();
        StemsDialog again(&project, {id}, {});
        again.start();
        QTRY_COMPARE_WITH_TIMEOUT(again.result(), int(QDialog::Accepted), 30000);
        QCOMPARE(project.mediaPool()->state().items.size(), items);
    }

    void realModelSeparatesAKnownMix()
    {
        const QString model = qEnvironmentVariable("KK_STEMS_MODEL");
        const QString speech = qEnvironmentVariable("KK_WHISPER_CLIP");
        if (!stems::available() || !QFileInfo::exists(model) || !QFileInfo::exists(speech))
            QSKIP("KK_STEMS_MODEL / KK_WHISPER_CLIP not set, or no ONNX Runtime.");
        matting::setModelsDirectoryForTests(QFileInfo(model).absolutePath());

        // Speech as the voice; kick, snare and hats; a bass line; an organ chord.
        const Samples voice = readWav(speech);
        QVERIFY(!voice.empty());
        std::array<Samples, stems::kStems> truth;
        for (Samples& s : truth)
            s.assign(voice.size(), 0.f);
        truth[0] = voice;
        const size_t frames = voice.size() / 2;
        std::mt19937 random(1);
        std::uniform_real_distribution<float> noise(-1.f, 1.f);
        const double notes[] = {55.0, 65.4, 73.4, 49.0};
        double phase = 0.0;
        for (size_t i = 0; i < frames; ++i) {
            const double t = double(i) / kRate;
            const double beat = std::fmod(t, 0.5);
            const int count = int(t / 0.5);
            double drums = 0.4 * std::exp(-beat * 40) * noise(random) * (count % 2);
            if (count % 2 == 0)
                drums += 0.6 * std::exp(-beat * 18)
                    * std::sin(2 * std::numbers::pi * (50 * beat - 2.0 * std::exp(-beat * 30)));
            drums += 0.08 * std::exp(-std::fmod(t, 0.25) * 90) * noise(random);
            phase += notes[int(t / 2.0) % 4] / kRate;
            double bass = 0.0;
            for (int h = 1; h <= 6; ++h)
                bass += 0.18 / h * std::sin(2 * std::numbers::pi * h * phase);
            double chord = 0.0;
            for (const double f : {261.6, 329.6, 392.0}) {
                for (int h = 1; h <= 4; ++h)
                    chord += 0.04 / h * std::sin(2 * std::numbers::pi * f * h * t);
            }
            for (int c = 0; c < 2; ++c) {
                truth[1][i * 2 + size_t(c)] = float(drums);
                truth[2][i * 2 + size_t(c)] = float(bass);
                truth[3][i * 2 + size_t(c)] = float(chord);
            }
        }
        Samples mix(voice.size(), 0.f);
        for (const Samples& s : truth) {
            for (size_t i = 0; i < mix.size(); ++i)
                mix[i] += 0.7f * s[i];
        }
        for (Samples& s : truth) {
            for (float& v : s)
                v *= 0.7f;
        }
        QTemporaryDir dir;
        const QString path = dir.filePath(QStringLiteral("mix.wav"));
        QVERIFY(writeWav(path, mix));
        stems::Request request {path, -1, dir.filePath(QStringLiteral("out")), QStringLiteral("mix")};
        QString error;
        QElapsedTimer timer;
        timer.start();
        QVERIFY2(stems::separateFile(request, nullptr, {}, &error), qPrintable(error));
        const double seconds = double(timer.elapsed()) / 1000.0;
        qInfo() << "STEMS time:" << seconds << "s for" << double(frames) / kRate
                << "s of sound (one piece is 34.5 s of work)";
        const QStringList files = stems::outputFiles(request);
        double gain[stems::kStems];
        for (int i = 0; i < stems::kStems; ++i) {
            const double got = sdr(truth[size_t(i)], readWav(files[i]));
            gain[i] = got - sdr(truth[size_t(i)], mix);
            qInfo().noquote() << "STEMS" << stems::stemNames()[i] << "SDR" << got << "dB, gain"
                              << gain[i] << "dB";
        }
        QVERIFY(gain[0] > 4.0);
        QVERIFY(gain[1] > 3.0);
        matting::setModelsDirectoryForTests({});
    }
};

QTEST_MAIN(TestStems)
#include "test_stems.moc"
