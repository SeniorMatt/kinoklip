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

extern "C" {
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

} // namespace

class TestSurroundExport : public QObject
{
    Q_OBJECT

    QTemporaryDir m_dir;

    // Exports a 1 kHz tone panned to @p pan on a timeline of @p format.
    ExportResult exportTone(const SurroundPan& pan, BusFormat format, int channelsOverride,
        const QString& name)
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
        s.audio.codec = QStringLiteral("pcm_s16le");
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
        s.audio.channels = 2;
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
