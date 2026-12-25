// SPDX-License-Identifier: GPL-3.0-or-later
// Playback on 5.1 speakers (spec 386), through the real audio path: a PulseAudio server with a
// six-channel null sink, the app's QAudioSink output, and a recording of the sink's monitor.
// Runs where the pulseaudio tools are installed (CI); elsewhere it is skipped.
#include "playback/AudioOutput.h"
#include "playback/AudioRing.h"

#include <QProcess>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>

#include <cmath>
#include <vector>

using namespace kk;

class TestSurroundPlay : public QObject
{
    Q_OBJECT

    QTemporaryDir m_dir;
    QProcess m_server;

    static QByteArray pactl(const QStringList& args, bool* ok = nullptr)
    {
        QProcess p;
        p.start(QStringLiteral("pactl"), args);
        const bool done = p.waitForFinished(10000) && p.exitCode() == 0;
        if (ok)
            *ok = done;
        return p.readAllStandardOutput();
    }

private slots:
    void initTestCase()
    {
        for (const char* tool : {"pulseaudio", "pactl", "parec"}) {
            if (QStandardPaths::findExecutable(QLatin1String(tool)).isEmpty())
                QSKIP("no PulseAudio tools here");
        }
        // Its own server, whatever the machine runs: nothing is ever heard.
        qputenv("XDG_RUNTIME_DIR", m_dir.path().toUtf8());
        qputenv("HOME", m_dir.path().toUtf8());
        qputenv("PULSE_SERVER", ("unix:" + m_dir.filePath(QStringLiteral("pulse/native"))).toUtf8());
        qunsetenv("KK_NO_AUDIO");
        qputenv("QT_AUDIO_BACKEND", "pulseaudio");
        m_server.start(QStringLiteral("pulseaudio"),
            {QStringLiteral("-n"), QStringLiteral("--exit-idle-time=-1"), QStringLiteral("-L"),
                QStringLiteral("module-native-protocol-unix")});
        QVERIFY(m_server.waitForStarted());
        QTRY_VERIFY_WITH_TIMEOUT(
            [] {
                bool ok = false;
                pactl({QStringLiteral("info")}, &ok);
                return ok;
            }(),
            30000);
        bool ok = false;
        pactl({QStringLiteral("load-module"), QStringLiteral("module-null-sink"),
                  QStringLiteral("sink_name=kk51"), QStringLiteral("channels=6"),
                  QStringLiteral("channel_map=front-left,front-right,front-center,lfe,"
                                 "rear-left,rear-right")},
            &ok);
        QVERIFY(ok);
        pactl({QStringLiteral("set-default-sink"), QStringLiteral("kk51")}, &ok);
        QVERIFY(ok);
    }

    void cleanupTestCase()
    {
        if (m_server.state() != QProcess::NotRunning) {
            m_server.terminate();
            m_server.waitForFinished(5000);
        }
    }

    void eachChannelOfTheRingReachesItsSpeaker()
    {
        auto output = createDefaultAudioOutput();
        QTRY_VERIFY_WITH_TIMEOUT(output->isAvailable() && output->maxChannels() >= 6, 10000);
        QProcess record;
        record.start(QStringLiteral("parec"),
            {QStringLiteral("--device=kk51.monitor"), QStringLiteral("--format=float32le"),
                QStringLiteral("--rate=48000"), QStringLiteral("--channels=6"),
                QStringLiteral("--channel-map=front-left,front-right,front-center,lfe,"
                               "rear-left,rear-right"),
                QStringLiteral("--latency-msec=50")});
        QVERIFY(record.waitForStarted());

        // Each channel its own steady level.
        AudioRing ring(48000 * 3);
        ring.setChannels(6);
        std::vector<float> frames(size_t(48000 * 2) * 6);
        for (size_t i = 0; i < frames.size(); ++i)
            frames[i] = 0.1f * float(i % 6 + 1);
        ring.write(frames.data(), frames.size() / 6);
        QVERIFY(output->start(&ring));
        QTest::qWait(2500);
        int64_t played = 0, at = 0;
        output->playedFrames(&played, &at);
        const QByteArray streams = pactl({QStringLiteral("list"), QStringLiteral("sink-inputs")});
        const QString state = QStringLiteral("%1; ring read %2, played %3; %4")
                                  .arg(output->description())
                                  .arg(ring.totalRead())
                                  .arg(played)
                                  .arg(QString::fromUtf8(streams).simplified().left(600));
        output->stop();
        QTest::qWait(300);
        record.terminate();
        record.waitForFinished(5000);
        const QByteArray data = record.readAllStandardOutput();
        const auto* x = reinterpret_cast<const float*>(data.constData());
        const size_t count = size_t(data.size()) / (6 * sizeof(float));
        double peak[6] = {};
        for (size_t i = 0; i < count; ++i) {
            for (int c = 0; c < 6; ++c)
                peak[c] = std::max(peak[c], double(std::abs(x[i * 6 + size_t(c)])));
        }
        QStringList heard;
        for (double p : peak)
            heard << QString::number(p, 'f', 3);
        for (int c = 0; c < 6; ++c) {
            QVERIFY2(std::abs(peak[c] - 0.1 * (c + 1)) < 0.02,
                qPrintable(heard.join(QLatin1Char(' ')) + QStringLiteral(" - ") + state));
        }
    }
};

QTEST_MAIN(TestSurroundPlay)
#include "test_surroundplay.moc"
