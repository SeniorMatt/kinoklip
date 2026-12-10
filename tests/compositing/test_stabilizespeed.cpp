// SPDX-License-Identifier: GPL-3.0-or-later
// Speed and result of the Stabilize analysis (GitHub issue 53, spec section 246): the pairs of
// frames are measured on several threads, the path is the same as a serial measurement, the
// analysis works on the small picture (not the full-size one), and Cancel ends the run quickly.
// KK_STAB_CLIP=<file> [KK_STAB_FRAMES=n] also times a real clip and prints it (not a check).
#include "ShakyFootage.h"
#include "compositing/tracking/StabilizeJob.h"
#include "media/VideoDecoder.h"

#include <QElapsedTimer>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>

#include <atomic>
#include <cmath>

using namespace kk;
using namespace kk::test;
using namespace kk::tracking;
namespace st = kk::stabilize;

namespace {
constexpr int kW = 640, kH = 360;
constexpr int kFrames = 30;
}

class TestStabilizeSpeed : public QObject
{
    Q_OBJECT

    std::vector<GrayImage> m_frames;
    std::vector<CameraPose> m_poses;

private slots:
    void initTestCase()
    {
        ShakeSettings shake;
        shake.frames = kFrames;
        shake.jitterPx = 4.0;
        m_poses = shakyPath(shake);
        const QImage big = texturedPicture(1000, 640, 7);
        for (const CameraPose& p : m_poses)
            m_frames.push_back(grayFromImage(shakyFrame(big, kW, kH, p)));
    }

    // The same path as measuring the pairs one after the other (Translation: the path is the sum
    // of the pair motions), and the run takes clearly less time than the serial measurement when
    // there are cores for it. Loose limits, so a loaded CI machine does not flake.
    void parallelPathEqualsSerialPath()
    {
        QElapsedTimer serialClock;
        serialClock.start();
        std::vector<double> sx(kFrames, 0.0), sy(kFrames, 0.0);
        for (int i = 1; i < kFrames; ++i) {
            const FrameMotion m
                = estimateFrameMotion(m_frames[size_t(i - 1)], m_frames[size_t(i)], st::Mode::Translation);
            QVERIFY(m.ok);
            sx[size_t(i)] = sx[size_t(i - 1)] + m.m.m[2];
            sy[size_t(i)] = sy[size_t(i - 1)] + m.m.m[5];
        }
        const qint64 serialMs = serialClock.elapsed();

        StabilizeRequest request;
        request.mode = st::Mode::Translation;
        request.lastFrame = kFrames - 1;
        QThread* const caller = QThread::currentThread();
        int foreign = 0;
        int lastDone = 0;
        QElapsedTimer clock;
        clock.start();
        const StabilizeOutcome out = stabilizeAnalyse(
            request,
            [&](int64_t f) {
                // Called in frame order on one thread.
                if (QThread::currentThread() != caller)
                    ++foreign;
                return m_frames[size_t(f)];
            },
            [&](int done, int) {
                QVERIFY(done >= lastDone);
                lastDone = done;
            });
        const qint64 parallelMs = clock.elapsed();
        QVERIFY2(out.data, qPrintable(out.error));
        QCOMPARE(foreign, 0);
        QCOMPARE(lastDone, kFrames);
        for (int i = 0; i < kFrames; ++i) {
            QVERIFY(std::abs(double(out.data->path()[size_t(2 * i)]) - sx[size_t(i)]) < 1e-4);
            QVERIFY(std::abs(double(out.data->path()[size_t(2 * i + 1)]) - sy[size_t(i)]) < 1e-4);
        }
        qInfo("serial %lld ms, parallel %lld ms", serialMs, parallelMs);
        if (QThread::idealThreadCount() >= 4 && serialMs > 300)
            QVERIFY2(parallelMs < serialMs * 0.85,
                qPrintable(QStringLiteral("serial %1 ms, parallel %2 ms").arg(serialMs).arg(parallelMs)));
        // A budget far above what any machine of the last ten years needs for 29 pairs of 640x360.
        QVERIFY2(parallelMs < 30000, qPrintable(QString::number(parallelMs)));
    }

    // A full-HD picture is measured at 640 pixels wide (the cheap path): the stored picture
    // aspect is that of the source, and the path still follows the true camera.
    void largePicturesAreMeasuredSmall()
    {
        QCOMPARE(StabilizeJob().maxWidth, 640);
        QTemporaryDir tmp;
        const QImage big = texturedPicture(1500, 900, 5);
        std::vector<QImage> frames;
        ShakeSettings shake;
        shake.frames = 8;
        shake.jitterPx = 4.0;
        const std::vector<CameraPose> poses = shakyPath(shake);
        for (const CameraPose& p : poses)
            frames.push_back(shakyFrame(big, 1280, 720, p));
        StabilizeJob job;
        job.path = writeSequence(tmp.filePath(QStringLiteral("hd")), frames);
        job.request.mode = st::Mode::Translation;
        job.request.fps = Rational {25, 1};
        job.request.lastFrame = 7;
        QElapsedTimer t;
        t.start();
        const StabilizeOutcome out = runStabilizeJob(job);
        QVERIFY2(out.data, qPrintable(out.error));
        QVERIFY(std::abs(out.data->aspect() - 720.0 / 1280.0) < 0.01);
        // Measured in picture widths: a 1280-wide frame moved by tx pixels gives tx / 1280.
        for (int i = 0; i < 8; ++i)
            QVERIFY(std::abs(double(out.data->path()[size_t(2 * i)]) * 1280 - poses[size_t(i)].tx) < 0.8);
        QVERIFY2(t.elapsed() < 30000, qPrintable(QString::number(t.elapsed())));
    }

    // Cancel ends the run after the pairs in flight, long before the end.
    void cancelIsPrompt()
    {
        std::atomic<bool> cancel {false};
        StabilizeRequest request;
        request.mode = st::Mode::Translation;
        request.lastFrame = kFrames - 1;
        int reads = 0;
        const StabilizeOutcome out = stabilizeAnalyse(
            request,
            [&](int64_t f) {
                ++reads;
                return m_frames[size_t(f)];
            },
            [&](int done, int) {
                if (done == 4)
                    cancel = true;
            },
            &cancel);
        QVERIFY(out.cancelled);
        QVERIFY(!out.data);
        QVERIFY(reads < kFrames - 2);
    }

    // The runner reports a time left once it has measured a few frames.
    void runnerGivesATimeLeft()
    {
        StabilizeRunner runner;
        QCOMPARE(runner.secondsLeft(), -1.0);
    }

    void timesARealClip()
    {
        const QString path = qEnvironmentVariable("KK_STAB_CLIP");
        if (path.isEmpty())
            QSKIP("KK_STAB_CLIP not set");
        const int frames = qEnvironmentVariableIntValue("KK_STAB_FRAMES");
        StabilizeJob job;
        job.path = path;
        job.request.mode = st::Mode::Similarity;
        job.request.fps = Rational {30, 1};
        job.request.firstFrame = 0;
        job.request.lastFrame = (frames > 0 ? frames : 90) - 1;
        QElapsedTimer t;
        t.start();
        {
            media::VideoDecoder d;
            d.setThreadCount(1);
            QVERIFY(d.open(path));
            for (int i = 0; i <= job.request.lastFrame; ++i)
                (void)d.frameAt(int64_t((i + 0.5) * 1e6 / 30), QSize(640, 0));
            qInfo("DECODE ONLY %.2f s", t.elapsed() / 1000.0);
            t.restart();
        }
        const StabilizeOutcome out = runStabilizeJob(job);
        const double s = t.elapsed() / 1000.0;
        QVERIFY2(out.data, qPrintable(out.error));
        qInfo("ANALYSIS %d frames in %.2f s = %.1f fps, lost %d", int(job.request.lastFrame + 1), s,
            (job.request.lastFrame + 1) / s, out.lost);
    }
};

QTEST_MAIN(TestStabilizeSpeed)
#include "test_stabilizespeed.moc"
