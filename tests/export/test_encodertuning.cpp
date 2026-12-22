// SPDX-License-Identifier: GPL-3.0-or-later
// Advanced x264 / x265 settings (spec 325): defaults untouched, saved in settings and presets,
// judged by the encoder before the render, and really in the file (ffprobe, x264's SEI).
#include "../render/RenderTestUtil.h"
#include "export/ExportJob.h"
#include "export/VideoEncoder.h"
#include "render/Compositor.h"

#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>

extern "C" {
#include <libavcodec/avcodec.h>
}

using namespace kk;
using namespace kk::test;

class TestEncoderTuning : public QObject
{
    Q_OBJECT

    static VideoExportSettings video(const QString& codec)
    {
        VideoExportSettings v;
        v.codec = codec;
        v.encoder = EncoderBackend::Software;
        return v;
    }

    static QString check(const VideoExportSettings& v)
    {
        return exporter::checkEncoderTuning(v, QSize(320, 180), Rational {25, 1});
    }

private Q_SLOTS:
    void defaultsAndRoundTrip()
    {
        ExportSettings s;
        QVERIFY(!s.video.usesTuning());
        QVERIFY(!s.toJson().value(QStringLiteral("video")).toObject().contains(
            QStringLiteral("tuning")));
        s.video.tuning = {QStringLiteral("slower"), QStringLiteral("film"), QStringLiteral("high"),
            QStringLiteral("4.1"), 9000, 18000, true, 4, 5, QStringLiteral("aq-mode=3")};
        const ExportSettings back = ExportSettings::fromJson(s.toJson(), ExportSettings {});
        QVERIFY(back.video.tuning == s.video.tuning);
        // A preset without the key resets to the defaults.
        const ExportSettings plain = ExportSettings::fromJson(ExportSettings {}.toJson(), s);
        QVERIFY(plain.video.tuning == EncoderTuning {});
    }

    void encoderJudges_data()
    {
        QTest::addColumn<QString>("codec");
        QTest::addColumn<QString>("extra");
        QTest::addColumn<bool>("accepted");
        for (const char* codec : {"h264", "hevc"}) {
            QTest::addRow("%s good", codec) << codec << "aq-mode=2:psy-rd=1.0" << true;
            QTest::addRow("%s unknown key", codec) << codec << "no-such-option=3" << false;
            QTest::addRow("%s bad value", codec) << codec << "aq-mode=banana" << false;
        }
    }
    void encoderJudges()
    {
        QFETCH(QString, codec);
        QFETCH(QString, extra);
        QFETCH(bool, accepted);
        if (!avcodec_find_encoder_by_name(codec == QLatin1String("h264") ? "libx264" : "libx265"))
            QSKIP("encoder not in this FFmpeg build");
        VideoExportSettings v = video(codec);
        v.tuning.extra = extra;
        const QString message = check(v);
        qInfo().noquote() << "TUNING" << codec << extra << "->" << message;
        QCOMPARE(message.isEmpty(), accepted);
    }

    void everyChoiceOpens_data()
    {
        QTest::addColumn<QString>("codec");
        QTest::newRow("h264") << "h264";
        QTest::newRow("hevc") << "hevc";
    }
    void everyChoiceOpens()
    {
        QFETCH(QString, codec);
        for (const char* preset : {"ultrafast", "medium", "placebo"}) {
            VideoExportSettings v = video(codec);
            v.tuning.preset = QLatin1String(preset);
            v.tuning.tune = QStringLiteral("grain");
            v.tuning.profile = codec == QLatin1String("h264") ? QStringLiteral("high")
                                                              : QStringLiteral("main");
            v.tuning.level = QStringLiteral("4.1");
            v.tuning.bFrames = 3;
            v.tuning.refFrames = 3;
            v.tuning.maxRateKbps = 8000;
            v.tuning.bufferKbits = 16000;
            QCOMPARE(check(v), QString());
        }
    }

    void twoPassRender_data() { everyChoiceOpens_data(); }
    void twoPassRender()
    {
        QFETCH(QString, codec);
        if (QStandardPaths::findExecutable(QStringLiteral("ffprobe")).isEmpty())
            QSKIP("ffprobe not installed");
        QTemporaryDir dir;
        TimelineData tl = emptyTimeline();
        addClip(tl, TrackType::Video, 0, titleClip(tl, QStringLiteral("Two passes"), 0, 50, 48));
        Compositor compositor;
        ExportSettings s;
        s.video = video(codec);
        s.video.rateControl = RateControl::Bitrate;
        s.video.bitrateKbps = 800;
        s.video.tuning.twoPass = true;
        s.video.tuning.profile = codec == QLatin1String("h264") ? QStringLiteral("main")
                                                                : QStringLiteral("main");
        s.video.tuning.refFrames = 2;
        s.audio.enabled = false;
        s.outputPath = dir.filePath(QStringLiteral("two.mp4"));
        ExportJob job(s, std::make_shared<const TimelineData>(tl),
            std::make_shared<MediaPathMap>());
        job.setCompositor(&compositor);
        int64_t totalFrames = 0;
        const ExportResult r
            = job.run([&](const ExportProgress& p) { totalFrames = p.totalFrames; });
        QVERIFY2(r.ok, qPrintable(r.error));
        QCOMPARE(totalFrames, int64_t(100));
        QProcess p;
        p.start(QStringLiteral("ffprobe"),
            {QStringLiteral("-v"), QStringLiteral("error"), QStringLiteral("-count_frames"),
                QStringLiteral("-show_entries"), QStringLiteral("stream=profile,nb_read_frames"),
                QStringLiteral("-of"), QStringLiteral("csv=p=0"), s.outputPath});
        QVERIFY(p.waitForFinished());
        QCOMPARE(QString::fromUtf8(p.readAll()).trimmed(), QStringLiteral("Main,50"));
        // x264 / x265 write their options into the stream: the second pass used the first.
        QFile f(s.outputPath);
        QVERIFY(f.open(QIODevice::ReadOnly));
        const QByteArray bytes = f.readAll();
        QVERIFY(bytes.contains(codec == QLatin1String("h264") ? "rc=2pass" : "stats-read=2"));
    }
};

int main(int argc, char** argv)
{
    return glTestMain<TestEncoderTuning>(argc, argv);
}

#include "test_encodertuning.moc"
