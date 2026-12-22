// SPDX-License-Identifier: GPL-3.0-or-later
// 5.1 surround export (issue #100): a 5.1 timeline exports a six-channel file with the 5.1
// layout, a sound panned to one speaker lands in that channel, the stereo override gives a
// two-channel downmix, a stereo timeline stays stereo, and the channel choice is saved.
#include "ExportTestUtil.h"
#include "export/ExportFormats.h"
#include "export/ExportJob.h"
#include "export/ExportPresets.h"

#include <QJsonObject>
#include <QTest>

#include <algorithm>
#include <vector>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
}

using namespace kk;
using namespace kk::test;

namespace {

struct Probe
{
    int channels = 0;
    bool is51 = false;
};

Probe probe(const QString& path)
{
    Probe p;
    AVFormatContext* format = nullptr;
    if (avformat_open_input(&format, path.toUtf8().constData(), nullptr, nullptr) != 0)
        return p;
    if (avformat_find_stream_info(format, nullptr) >= 0) {
        for (unsigned i = 0; i < format->nb_streams; ++i) {
            const AVCodecParameters* cp = format->streams[i]->codecpar;
            if (cp->codec_type != AVMEDIA_TYPE_AUDIO)
                continue;
            p.channels = cp->ch_layout.nb_channels;
            const AVChannelLayout five = AV_CHANNEL_LAYOUT_5POINT1;
            const AVChannelLayout five2 = AV_CHANNEL_LAYOUT_5POINT1_BACK;
            p.is51 = av_channel_layout_compare(&cp->ch_layout, &five) == 0
                || av_channel_layout_compare(&cp->ch_layout, &five2) == 0;
            break;
        }
    }
    avformat_close_input(&format);
    return p;
}

/// Peak per channel of a 16-bit PCM WAV with @p channels channels (data chunk is scanned).
std::vector<double> wavPeaks(const QString& path, int channels)
{
    QFile f(path);
    std::vector<double> peaks(size_t(channels), 0.0);
    if (!f.open(QIODevice::ReadOnly))
        return peaks;
    const QByteArray all = f.readAll();
    qsizetype pos = 12;
    while (pos + 8 <= all.size()) {
        const QByteArray id = all.mid(pos, 4);
        quint32 size = 0;
        memcpy(&size, all.constData() + pos + 4, 4);
        if (id == "data") {
            const qsizetype end = std::min<qsizetype>(all.size(), pos + 8 + qsizetype(size));
            const auto* s = reinterpret_cast<const qint16*>(all.constData() + pos + 8);
            const qsizetype n = (end - pos - 8) / 2;
            for (qsizetype i = 0; i < n; ++i) {
                const size_t ch = size_t(i % channels);
                peaks[ch] = std::max(peaks[ch], std::abs(double(s[i])) / 32768.0);
            }
            break;
        }
        pos += 8 + qsizetype(size) + qsizetype(size & 1);
    }
    return peaks;
}

struct Decoded
{
    int channels = 0;
    QString layout;
    std::vector<double> peaks;
};

/// Decodes the first sound stream: its layout as FFmpeg names it and the peak of every channel. The
/// first and last tenth of a second are left out (codec start and end).
Decoded decode(const QString& path)
{
    Decoded d;
    AVFormatContext* format = nullptr;
    if (avformat_open_input(&format, path.toUtf8().constData(), nullptr, nullptr) != 0)
        return d;
    avformat_find_stream_info(format, nullptr);
    const AVCodec* codec = nullptr;
    const int stream = av_find_best_stream(format, AVMEDIA_TYPE_AUDIO, -1, -1, &codec, 0);
    AVCodecContext* ctx = stream >= 0 ? avcodec_alloc_context3(codec) : nullptr;
    AVPacket* packet = av_packet_alloc();
    AVFrame* frame = av_frame_alloc();
    std::vector<std::vector<double>> samples;
    if (ctx && avcodec_parameters_to_context(ctx, format->streams[stream]->codecpar) >= 0
        && avcodec_open2(ctx, codec, nullptr) >= 0) {
        const auto drain = [&] {
            while (avcodec_receive_frame(ctx, frame) >= 0) {
                const int n = frame->ch_layout.nb_channels;
                samples.resize(size_t(n));
                const auto format_ = AVSampleFormat(frame->format);
                const bool planar = av_sample_fmt_is_planar(format_);
                for (int i = 0; i < frame->nb_samples; ++i) {
                    for (int ch = 0; ch < n; ++ch) {
                        const uint8_t* p = planar ? frame->extended_data[ch] : frame->extended_data[0];
                        const int at = planar ? i : i * n + ch;
                        double v = 0;
                        switch (av_get_packed_sample_fmt(format_)) {
                        case AV_SAMPLE_FMT_FLT: v = reinterpret_cast<const float*>(p)[at]; break;
                        case AV_SAMPLE_FMT_S16: v = reinterpret_cast<const int16_t*>(p)[at] / 32768.0; break;
                        case AV_SAMPLE_FMT_S32: v = reinterpret_cast<const int32_t*>(p)[at] / 2147483648.0; break;
                        default: qFatal("unexpected sample format");
                        }
                        samples[size_t(ch)].push_back(std::abs(v));
                    }
                }
            }
        };
        while (av_read_frame(format, packet) >= 0) {
            if (packet->stream_index == stream && avcodec_send_packet(ctx, packet) >= 0)
                drain();
            av_packet_unref(packet);
        }
        avcodec_send_packet(ctx, nullptr);
        drain();
        char name[64] = {};
        av_channel_layout_describe(&ctx->ch_layout, name, sizeof name);
        d.layout = QString::fromLatin1(name);
        d.channels = ctx->ch_layout.nb_channels;
    }
    for (const std::vector<double>& s : samples) {
        const size_t skip = 4800;
        d.peaks.push_back(s.size() > 3 * skip ? *std::max_element(s.begin() + skip, s.end() - skip) : 0.0);
    }
    d.peaks.resize(8);
    av_frame_free(&frame);
    av_packet_free(&packet);
    avcodec_free_context(&ctx);
    avformat_close_input(&format);
    return d;
}

} // namespace

class TestSurroundExport : public QObject
{
    Q_OBJECT

    QTemporaryDir m_dir;

    // Exports a 1 kHz tone panned to @p pan on a timeline of @p format.
    ExportResult exportTone(const SurroundPan& pan, BusFormat format, int channelsOverride,
        const QString& name, const QString& container = QStringLiteral("wav"),
        const QString& codec = QStringLiteral("pcm_s16le"))
    {
        const QString wav = m_dir.filePath(QStringLiteral("tone.wav"));
        if (!QFile::exists(wav)) {
            [&] {
                QVERIFY(writeWav(wav, 48000 * 2, [](int i) {
                    return 0.5 * std::sin(2.0 * 3.14159265358979 * 1000.0 * i / 48000.0);
                }));
            }();
        }
        Project project;
        const ImportResult imported = project.importMedia({wav});
        ExportResult bad;
        if (imported.importedIds.size() != 1)
            return bad;
        project.beginEdit(QStringLiteral("surround"));
        TimelineData& tl = project.timeline()->mutableData();
        tl.fps = {25, 1};
        addClip(tl, TrackType::Audio, 0,
            mediaClip(tl, imported.importedIds[0], 0, 50, 0, 2'000'000));
        tl.audioTracks[0].mix.surround = pan;
        tl.audioTracks[0].mix.mono = true; // a mono track sits on one point of the room
        tl.mixer.format = format;
        project.endEdit();

        ExportSettings s;
        if (!ExportPresets().apply(QStringLiteral("audio_wav"), s))
            return bad;
        s.container = container;
        s.videoEnabled = false;
        s.audio.codec = codec;
        s.audio.bitrateKbps = 448;
        s.audio.channels = channelsOverride;
        s.normalize();
        s.outputPath = m_dir.filePath(name);
        ExportJob job(
            s, project.timeline()->snapshot(), makeMediaPathMap(project.mediaPool()->state()));
        return job.run();
    }

private Q_SLOTS:
    void initTestCase()
    {
        QVERIFY(m_dir.isValid());
    }

    void effectiveChannelsLogic()
    {
        ExportSettings s;
        s.audio.codec = QStringLiteral("pcm_s16le");
        QCOMPARE(s.audio.effectiveChannels(BusFormat::Stereo), 2);
        QCOMPARE(s.audio.effectiveChannels(BusFormat::Surround51), 6);
        QCOMPARE(s.audio.effectiveChannels(BusFormat::Surround71), 8);
        QCOMPARE(s.audio.effectiveChannels(BusFormat::Mono), 1);
        s.audio.codec = QStringLiteral("ac3");
        QCOMPARE(s.audio.effectiveChannels(BusFormat::Surround71), 2);
        s.audio.codec = QStringLiteral("pcm_s16le");
        s.audio.channels = 2;
        QCOMPARE(s.audio.effectiveChannels(BusFormat::Mono), 2);
        QCOMPARE(s.audio.effectiveChannels(BusFormat::Surround71), 2);
        QCOMPARE(s.audio.effectiveChannels(BusFormat::Surround51), 2);
        s.audio.channels = 0;
        s.audio.codec = QStringLiteral("mp3");
        QCOMPARE(s.audio.effectiveChannels(BusFormat::Surround51), 2);
    }

    void channelChoiceIsSaved()
    {
        ExportSettings s;
        s.audio.channels = 2;
        const ExportSettings back = ExportSettings::fromJson(s.toJson(), ExportSettings());
        QCOMPARE(back.audio.channels, 2);
        ExportSettings d;
        QVERIFY(!d.toJson().value(QStringLiteral("audio")).toObject().contains(
            QStringLiteral("channels")));
    }

    void sixChannelFileWithLayout()
    {
        const ExportResult r = exportTone({0.0, 1.0, 0.0}, BusFormat::Surround51, 0,
            QStringLiteral("c.wav"));
        QVERIFY2(r.ok, qPrintable(r.error));
        const Probe p = probe(r.outputPath);
        QCOMPARE(p.channels, 6);
        QVERIFY2(p.is51, "layout is not 5.1");
    }

    void soundLandsInItsSpeaker()
    {
        // Centre front: only the C channel (index 2) carries the tone.
        const ExportResult r = exportTone({0.0, 1.0, 0.0}, BusFormat::Surround51, 0,
            QStringLiteral("c2.wav"));
        QVERIFY2(r.ok, qPrintable(r.error));
        const std::vector<double> peaks = wavPeaks(r.outputPath, 6);
        QVERIFY2(peaks[kSurC] > 0.2, "centre channel is silent");
        for (int ch : {int(kSurL), int(kSurR), int(kSurLfe), int(kSurLs), int(kSurRs)})
            QVERIFY2(peaks[size_t(ch)] < 0.01,
                qPrintable(QStringLiteral("channel %1 leaks %2").arg(ch).arg(peaks[size_t(ch)])));

        // Hard rear left: Ls carries the tone, C stays silent.
        const ExportResult r2 = exportTone({-1.0, -1.0, 0.0}, BusFormat::Surround51, 0,
            QStringLiteral("ls.wav"));
        QVERIFY2(r2.ok, qPrintable(r2.error));
        const std::vector<double> p2 = wavPeaks(r2.outputPath, 6);
        QVERIFY2(p2[kSurLs] > 0.2, "left surround is silent");
        QVERIFY2(p2[kSurC] < 0.01, "centre leaks into a rear pan");
        QVERIFY2(p2[kSurRs] < 0.01, "right surround leaks into a left rear pan");
    }

    // Every codec that offers 5.1: the file has the standard layout, and what was panned to the left
    // surround comes back out of the left surround (codecs reorder channels inside).
    void everyCodecKeepsLayoutAndSpeakers_data()
    {
        QTest::addColumn<QString>("container");
        QTest::addColumn<QString>("codec");
        QTest::newRow("wav") << "wav" << "pcm_s24le";
        QTest::newRow("m4a") << "m4a" << "aac";
        QTest::newRow("flac") << "flac" << "flac";
        QTest::newRow("opus") << "opus" << "opus";
        QTest::newRow("mkv ac3") << "mkv" << "ac3";
        QTest::newRow("mkv opus") << "mkv" << "opus";
        int codecs = 0;
        for (const AudioCodecInfo& c : exportAudioCodecs())
            codecs += c.maxChannels >= 6 && !c.id.startsWith(QLatin1String("pcm_")) ? 1 : 0;
        QCOMPARE(codecs, 4); // a new 5.1 codec needs a row here
    }

    void everyCodecKeepsLayoutAndSpeakers()
    {
        QFETCH(QString, container);
        QFETCH(QString, codec);
        const ExportResult r = exportTone({-1.0, -1.0, 0.0}, BusFormat::Surround51, 0,
            QStringLiteral("c_%1.%2").arg(codec, findContainer(container)->extension), container, codec);
        QVERIFY2(r.ok, qPrintable(r.error));
        const Decoded d = decode(r.outputPath);
        QCOMPARE(d.channels, 6);
        // AC-3 has one 5.1, which FFmpeg calls "5.1(side)".
        QCOMPARE(d.layout, codec == QLatin1String("ac3") ? QStringLiteral("5.1(side)") : QStringLiteral("5.1"));
        for (int ch = 0; ch < 6; ++ch) {
            if (ch == int(kSurLs))
                QVERIFY2(d.peaks[size_t(ch)] > 0.2, "left surround is silent");
            else
                QVERIFY2(d.peaks[size_t(ch)] < 0.03,
                    qPrintable(QStringLiteral("channel %1 has %2").arg(ch).arg(d.peaks[size_t(ch)])));
        }
    }

    // 7.1 and mono: every speaker comes back out of its own channel, in every format that carries
    // them. One tone per export, so a swapped pair cannot pass.
    void sevenOneKeepsEverySpeaker_data()
    {
        QTest::addColumn<QString>("container");
        QTest::addColumn<QString>("codec");
        QTest::newRow("wav") << "wav" << "pcm_s24le";
        QTest::newRow("mov pcm") << "mov" << "pcm_s24le";
        QTest::newRow("m4a") << "m4a" << "aac";
        QTest::newRow("mp4 aac") << "mp4" << "aac";
        QTest::newRow("flac") << "flac" << "flac";
        QTest::newRow("opus") << "opus" << "opus";
        QTest::newRow("mkv opus") << "mkv" << "opus";
        QTest::newRow("mkv pcm") << "mkv" << "pcm_s24le";
    }

    void sevenOneKeepsEverySpeaker()
    {
        QFETCH(QString, container);
        QFETCH(QString, codec);
        const std::pair<SurroundPan, int> spots[] = {{{-1.0, 1.0, 0.0}, kSurL},
            {{1.0, 1.0, 0.0}, kSurR}, {{0.0, 1.0, 0.0}, kSurC}, {{-1.0, -1.0, 0.0}, k71Lb},
            {{1.0, -1.0, 0.0}, k71Rb}, {{-1.0, 0.0, 0.0}, k71Ls}, {{1.0, 0.0, 0.0}, k71Rs}};
        for (const auto& [pan, speaker] : spots) {
            const ExportResult r = exportTone(pan, BusFormat::Surround71, 0,
                QStringLiteral("s%1_%2.%3").arg(speaker).arg(codec, findContainer(container)->extension),
                container, codec);
            QVERIFY2(r.ok, qPrintable(r.error));
            const Decoded d = decode(r.outputPath);
            QCOMPARE(d.channels, 8);
            // Matroska stores no channel mask for PCM: eight channels in the 7.1 order, unnamed.
        const bool unnamed = container == QLatin1String("mkv") && codec.startsWith(QLatin1String("pcm_"));
        QCOMPARE(d.layout, unnamed ? QStringLiteral("8 channels") : QStringLiteral("7.1"));
            for (int ch = 0; ch < 8; ++ch) {
                if (ch == speaker)
                    QVERIFY2(d.peaks[size_t(ch)] > 0.2,
                        qPrintable(QStringLiteral("speaker %1 is silent").arg(ch)));
                else
                    QVERIFY2(d.peaks[size_t(ch)] < 0.03,
                        qPrintable(QStringLiteral("speaker %1: channel %2 has %3")
                                       .arg(speaker).arg(ch).arg(d.peaks[size_t(ch)])));
            }
        }
    }

    void monoFileHasOneChannel_data()
    {
        QTest::addColumn<QString>("container");
        QTest::addColumn<QString>("codec");
        QTest::newRow("wav") << "wav" << "pcm_s16le";
        QTest::newRow("m4a") << "m4a" << "aac";
        QTest::newRow("mp3") << "mp3" << "mp3";
        QTest::newRow("mkv ac3") << "mkv" << "ac3";
        QTest::newRow("opus") << "opus" << "opus";
        QTest::newRow("flac") << "flac" << "flac";
    }

    void monoFileHasOneChannel()
    {
        QFETCH(QString, container);
        QFETCH(QString, codec);
        const ExportResult r = exportTone({}, BusFormat::Mono, 0,
            QStringLiteral("m_%1.%2").arg(codec, findContainer(container)->extension), container, codec);
        QVERIFY2(r.ok, qPrintable(r.error));
        QCOMPARE(probe(r.outputPath).channels, 1);
        if (codec == QLatin1String("pcm_s16le")) // the tone's level, not doubled and not at -3 dB
            QVERIFY(std::abs(wavPeaks(r.outputPath, 1)[0] - 0.5) < 0.01);
    }

    void stereoOverrideGivesDownmix()
    {
        const ExportResult r = exportTone({0.0, 1.0, 0.0}, BusFormat::Surround51, 2,
            QStringLiteral("down.wav"));
        QVERIFY2(r.ok, qPrintable(r.error));
        QCOMPARE(probe(r.outputPath).channels, 2);
        QVERIFY2(audioRms(r.outputPath, 48000) > 0.05, "downmix is silent");
    }

    void stereoTimelineStaysStereo()
    {
        const ExportResult r = exportTone({0.0, 1.0, 0.0}, BusFormat::Stereo, 0,
            QStringLiteral("st.wav"));
        QVERIFY2(r.ok, qPrintable(r.error));
        QCOMPARE(probe(r.outputPath).channels, 2);
    }
};

QTEST_MAIN(TestSurroundExport)
#include "test_surroundexport.moc"
