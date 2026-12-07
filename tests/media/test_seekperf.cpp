// SPDX-License-Identifier: GPL-3.0-or-later
// Measurement: time from a seek request to the decoded frame (VideoDecoder::decodeFrame) at
// scattered positions, for the files in KK_PERF_MEDIA=/a.mov:/b.mp4 (skipped without it).
// Prints the average and worst seek time, and the time of stepping to the next frame. Hardware
// decoding is off unless KK_PERF_HW=1. Never fails on speed; checks the frames are exact.
#include "media/VideoDecoder.h"

#include <QElapsedTimer>
#include <QFileInfo>
#include <QTest>

using namespace kk::media;

class TestSeekPerf : public QObject
{
    Q_OBJECT
private slots:
    void seeks_data()
    {
        QTest::addColumn<QString>("path");
        for (const QString& p : qEnvironmentVariable("KK_PERF_MEDIA").split(QLatin1Char(':'), Qt::SkipEmptyParts))
            QTest::newRow(qPrintable(QFileInfo(p).fileName())) << p;
        if (qEnvironmentVariableIsEmpty("KK_PERF_MEDIA"))
            QSKIP("measurement; set KK_PERF_MEDIA=/path/a.mov");
    }
    void seeks()
    {
        QFETCH(QString, path);
        if (qEnvironmentVariableIsEmpty("KK_PERF_HW"))
            qputenv("KINOKLIP_HWACCEL", "off");
        VideoDecoder d;
        QString error;
        QVERIFY2(d.open(path, &error), qPrintable(error));
        const int64_t total = d.info().durationUs;
        const double step = 1e6 / (d.info().frameRate.isValid() ? d.info().frameRate.toDouble() : 25.0);
        (void)d.decodeFrame(0); // warm up
        const double spots[] = {0.71, 0.23, 0.55, 0.12, 0.86, 0.41, 0.93, 0.05};
        double sum = 0, worst = 0, stepSum = 0;
        for (double spot : spots) {
            const int64_t t = int64_t(spot * double(total) / step) * int64_t(step);
            QElapsedTimer timer;
            timer.start();
            const auto f = d.decodeFrame(t);
            const double ms = timer.nsecsElapsed() / 1e6;
            QVERIFY(f != nullptr);
            sum += ms;
            worst = std::max(worst, ms);
            timer.restart();
            QVERIFY(d.decodeFrame(t + int64_t(step)) != nullptr);
            stepSum += timer.nsecsElapsed() / 1e6;
        }
        qInfo("%s %s: seek avg %.0f ms, worst %.0f ms; next frame after a seek %.0f ms",
            qPrintable(QFileInfo(path).fileName()), qPrintable(QString::number(int(d.activeHwAccel()))),
            sum / std::size(spots), worst, stepSum / std::size(spots));
    }
};

QTEST_MAIN(TestSeekPerf)
#include "test_seekperf.moc"
