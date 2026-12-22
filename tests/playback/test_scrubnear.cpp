// SPDX-License-Identifier: GPL-3.0-or-later
// Scrubbing shows the nearest picture first and the exact one once the hand rests (spec 331).
//
// * decoder: VideoDecoder::decodeFrameNear() on a clip with a keyframe only every 250 frames: it
//   always gives a picture, says truthfully whether it is the one asked for (compared with a
//   table of every frame), never decodes the same stretch twice for a resting or slowly moving
//   hand, and 400 random forward, backward, hurried and exact requests never return a wrong frame.
// * engine: a dragged playhead always ends on the exact picture, never steps to a picture farther
//   away than the one on screen, and an undisturbed jump shows something before the exact frame.
//
// KK_SCRUB_MEDIA=/a.mp4 measures a drag through that file instead of asserting (first picture and
// exact picture after a jump, pictures per second of a drag).
#include "PlaybackTestUtil.h"
#include "core/MediaPool.h"
#include "core/Project.h"
#include "media/VideoDecoder.h"
#include "playback/PlaybackEngine.h"
#include "render/Compositor.h"

#include <QElapsedTimer>
#include <QFileInfo>
#include <QProcess>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>

#include <algorithm>
#include <random>
#include <vector>

using namespace kk;

namespace {

constexpr int kFps = 30;
constexpr int kGop = 250;
constexpr int kFrames = 600;

int64_t frameUs(int64_t frame)
{
    return framesToUs(frame, Rational {kFps, 1});
}

quint64 lumaHash(const media::VideoFrame& f)
{
    quint64 h = 1469598103934665603ULL;
    for (int y = 0; y < f.height; y += 3) {
        const uint8_t* row = f.data[0] + size_t(y) * size_t(f.linesize[0]);
        for (int x = 0; x < f.width; x += 3)
            h = (h ^ row[x]) * 1099511628211ULL;
    }
    return h;
}

struct DragGuard
{
    explicit DragGuard(int state) { PlaybackEngine::setPlayheadDraggedForTests(state); }
    ~DragGuard() { PlaybackEngine::setPlayheadDraggedForTests(-1); }
};

} // namespace

class TestScrubNear : public QObject
{
    Q_OBJECT
private Q_SLOTS:
    void initTestCase()
    {
        if (QStandardPaths::findExecutable(QStringLiteral("ffmpeg")).isEmpty())
            QSKIP("no ffmpeg");
        qputenv("KINOKLIP_HWACCEL", "off");
        m_path = m_temp.path() + QStringLiteral("/gop250.mp4");
        QProcess ffmpeg;
        ffmpeg.setProcessChannelMode(QProcess::ForwardedChannels);
        ffmpeg.start(QStringLiteral("ffmpeg"),
            {"-hide_banner", "-loglevel", "error", "-nostdin", "-y", "-f", "lavfi", "-i",
                QStringLiteral("testsrc2=s=640x360:r=%1:d=%2").arg(kFps).arg(kFrames / kFps), "-c:v", "libx264",
                "-preset", "veryfast", "-crf", "20", "-g", QString::number(kGop), "-keyint_min",
                QString::number(kGop), "-sc_threshold", "0", "-bf", "2", "-pix_fmt", "yuv420p", m_path});
        QVERIFY(ffmpeg.waitForFinished(120000));
        QCOMPARE(ffmpeg.exitCode(), 0);
        media::VideoDecoder d;
        QVERIFY(d.open(m_path));
        for (int f = 0; f < kFrames; ++f) {
            const auto got = d.decodeFrame(frameUs(f));
            QVERIFY(got);
            m_hash.push_back(lumaHash(*got));
            m_pts.push_back(got->ptsUs);
        }
    }

    /// Asked again and again for the same far frame with no patience at all: every answer is a
    /// picture, each is nearer than the last, the end is exact, and nothing was decoded twice.
    void impatientRequestsReachTheFrame()
    {
        media::VideoDecoder d;
        QVERIFY(d.open(m_path));
        const int target = kGop + 180;
        const int64_t before = d.decodedFrameCount();
        int64_t last = -1;
        bool exact = false;
        int asked = 0;
        for (; asked < 400 && !exact; ++asked) {
            const auto got = d.decodeFrameNear(frameUs(target), [] { return true; }, &exact);
            QVERIFY(got);
            QVERIFY2(got->ptsUs >= last, "went back to an earlier picture");
            QVERIFY(got->ptsUs <= m_pts[target]);
            QVERIFY(exact || got->ptsUs < m_pts[target] || asked > 0);
            last = got->ptsUs;
        }
        QVERIFY(exact);
        QCOMPARE(last, m_pts[target]);
        QVERIFY2(asked > 20, "the first answers must come early");
        const int64_t decoded = d.decodedFrameCount() - before;
        QVERIFY2(decoded <= 180 + 12, qPrintable(QString::number(decoded)));
    }

    /// Patience makes it the ordinary decodeFrame().
    void patientRequestIsExact()
    {
        media::VideoDecoder d;
        QVERIFY(d.open(m_path));
        for (const int f : {430, 12, 249, 250, 251, 599, 0, 428, 426, 424}) {
            bool exact = false;
            const auto got = d.decodeFrameNear(frameUs(f), [] { return false; }, &exact);
            QVERIFY(got);
            QVERIFY(exact);
            QCOMPARE(got->ptsUs, m_pts[size_t(f)]);
            QCOMPARE(lumaHash(*got), m_hash[size_t(f)]);
        }
    }

    /// A slow drag backwards deep inside a GOP: the stretch started for the first position is kept
    /// working on while the hand moves on, so exact pictures come without starting over each time.
    void backwardDragDoesNotStartOver()
    {
        media::VideoDecoder d;
        QVERIFY(d.open(m_path));
        QVERIFY(d.decodeFrame(frameUs(kGop + 200)));
        const int64_t before = d.decodedFrameCount();
        int exactCount = 0;
        const int moves = 60;
        for (int i = 1; i <= moves; ++i) {
            const int f = kGop + 200 - 2 * i;
            int asked = 0;
            bool exact = false;
            const auto got = d.decodeFrameNear(frameUs(f), [&] { return ++asked >= 12; }, &exact);
            QVERIFY(got);
            if (exact) {
                ++exactCount;
                QCOMPARE(got->ptsUs, m_pts[size_t(f)]);
                QCOMPARE(lumaHash(*got), m_hash[size_t(f)]);
            }
        }
        const int64_t decoded = d.decodedFrameCount() - before;
        qInfo("backward drag: %d of %d exact, %lld frames decoded", exactCount, moves, qlonglong(decoded));
        QVERIFY2(exactCount > moves / 2, qPrintable(QString::number(exactCount)));
        QVERIFY2(decoded < 3 * kGop, qPrintable(QString::number(decoded)));
    }

    /// Having been somewhere once, a hurried request finds a picture within about half a second
    /// even in the middle of a long GOP.
    void passedFramesStayNear()
    {
        media::VideoDecoder d;
        QVERIFY(d.open(m_path));
        bool exact = false;
        QVERIFY(d.decodeFrameNear(frameUs(2 * kGop - 1), [] { return false; }, &exact));
        QVERIFY(exact);
        int worst = 0;
        for (const int f : {kGop + 200, kGop + 40, kGop + 130, kGop + 90, kGop + 230, kGop + 170}) {
            const auto got = d.decodeFrameNear(frameUs(f), [] { return true; }, &exact);
            QVERIFY(got);
            worst = std::max(worst, int(std::abs(got->ptsUs - m_pts[size_t(f)]) * kFps / 1'000'000));
        }
        QVERIFY2(worst <= kFps / 2 + 2, qPrintable(QString::number(worst)));
    }

    /// Whatever the hand does, a frame called exact is that frame, and the others are pictures of
    /// this file.
    void randomRequestsNeverLie()
    {
        media::VideoDecoder d;
        QVERIFY(d.open(m_path));
        std::mt19937 rng(20261223);
        int at = 300;
        int nearby = 0;
        for (int i = 0; i < 400; ++i) {
            const int kind = int(rng() % 10);
            if (kind < 2)
                at = int(rng() % kFrames);
            else if (kind < 6)
                at -= int(rng() % 7);
            else
                at += int(rng() % 7);
            at = std::clamp(at, 0, kFrames - 1);
            bool exact = true;
            std::shared_ptr<const media::VideoFrame> got;
            const int patience = int(rng() % 40);
            if (rng() % 5 == 0) {
                got = d.decodeFrame(frameUs(at));
            } else {
                int asked = 0;
                got = d.decodeFrameNear(frameUs(at), [&] { return ++asked > patience; }, &exact);
            }
            QVERIFY(got);
            const auto it = std::find(m_pts.begin(), m_pts.end(), got->ptsUs);
            QVERIFY(it != m_pts.end());
            QVERIFY(!exact || got->width == 640);
            QCOMPARE(lumaHash(*got), m_hash[size_t(it - m_pts.begin())]);
            if (exact) {
                QVERIFY2(got->ptsUs == m_pts[size_t(at)],
                    qPrintable(QStringLiteral("step %1: asked for frame %2, got %3")
                            .arg(i).arg(at).arg(it - m_pts.begin())));
            } else {
                ++nearby;
            }
        }
        qInfo("%d of 400 answers were nearby pictures", nearby);
        QVERIFY(nearby > 20);
    }

    /// The real engine: a drag through the clip. Each picture shown is nearer to its position than
    /// the one before it was, and the drag ends on the exact picture (the same as without a drag).
    void dragEndsOnTheExactPicture()
    {
        Project project;
        PlaybackEngine engine(makeOptions());
        setUp(project, engine, m_path);
        QVERIFY(QTest::qWaitFor([&] { return engine.currentFrame() != nullptr; }, 10000));
        std::vector<RenderedFramePtr> shown;
        connect(&engine, &PlaybackEngine::frameReady, &engine, [&](const RenderedFramePtr& f) {
            if (!shown.empty() && !f->exact()) {
                const double was = double(shown.back()->frame) - shown.back()->offFrames;
                QVERIFY(std::abs(f->offFrames) < std::abs(double(f->frame) - was));
            }
            shown.push_back(f);
        });
        std::vector<int> stops;
        {
            const DragGuard drag(1);
            for (int round = 0; round < 3; ++round) {
                for (int f = 20; f < kFrames - 10; f += 23) {
                    project.timeline()->setPlayhead(round == 1 ? kFrames - f : f);
                    QTest::qWait(8);
                }
                const int stop = std::vector<int> {470, 90, 240}[size_t(round)];
                project.timeline()->setPlayhead(stop);
                QVERIFY(QTest::qWaitFor(
                    [&] { return !engine.scheduler().busy() && engine.currentFrame()->frame == stop; }, 15000));
                QVERIFY(engine.currentFrame()->exact());
                stops.push_back(stop);
                m_dragged.push_back(engine.currentFrame()->sourceId);
            }
        }
        const DragGuard none(0);
        for (size_t i = 0; i < stops.size(); ++i) {
            project.timeline()->setPlayhead(stops[i] + 5);
            QVERIFY(QTest::qWaitFor([&] { return engine.currentFrame()->frame == stops[i] + 5; }, 15000));
            project.timeline()->setPlayhead(stops[i]);
            QVERIFY(QTest::qWaitFor([&] { return engine.currentFrame()->frame == stops[i]; }, 15000));
            QVERIFY(engine.currentFrame()->exact());
            QCOMPARE(engine.currentFrame()->sourceId, m_dragged[i]);
        }
    }

    /// Without a drag (a click on a button, a key, a script) every picture is exact.
    void withoutADragEveryPictureIsExact()
    {
        const DragGuard none(0);
        Project project;
        PlaybackEngine engine(makeOptions());
        setUp(project, engine, m_path);
        QVERIFY(QTest::qWaitFor([&] { return engine.currentFrame() != nullptr; }, 10000));
        int nearby = 0;
        connect(&engine, &PlaybackEngine::frameReady, &engine,
            [&](const RenderedFramePtr& f) { nearby += f->exact() ? 0 : 1; });
        for (const int f : {490, 30, 240, 498}) {
            project.timeline()->setPlayhead(f);
            QVERIFY(QTest::qWaitFor([&] { return engine.currentFrame()->frame == f; }, 15000));
        }
        QCOMPARE(nearby, 0);
    }

    /// Playing right after a drag starts from the exact picture, not from the nearby one.
    void playAfterADragIsExact()
    {
        Project project;
        PlaybackEngine engine(makeOptions());
        setUp(project, engine, m_path);
        QVERIFY(QTest::qWaitFor([&] { return engine.currentFrame() != nullptr; }, 10000));
        {
            const DragGuard drag(1);
            project.timeline()->setPlayhead(480);
            QTest::qWait(1);
        }
        const DragGuard none(0);
        engine.play();
        QVERIFY(QTest::qWaitFor([&] { return engine.currentFrame()->frame > 484; }, 15000));
        QVERIFY(engine.currentFrame()->exact());
        engine.stop();
    }

    void measure()
    {
        const QString file = qEnvironmentVariable("KK_SCRUB_MEDIA");
        if (file.isEmpty())
            QSKIP("measurement; set KK_SCRUB_MEDIA=/path/a.mp4");
        Project project;
        PlaybackEngine engine(makeOptions());
        const int64_t frames = setUp(project, engine, file);
        QVERIFY(QTest::qWaitFor([&] { return engine.currentFrame() != nullptr; }, 20000));
        for (const int state : {0, 1}) {
            const DragGuard drag(state);
            QElapsedTimer t;
            std::vector<qint64> first, exact;
            for (const double spot : {0.71, 0.23, 0.55, 0.12, 0.86, 0.41, 0.93, 0.05}) {
                const int64_t f = int64_t(spot * double(frames));
                t.start();
                project.timeline()->setPlayhead(f);
                QVERIFY(QTest::qWaitFor([&] { return engine.currentFrame()->frame == f; }, 20000));
                first.push_back(t.elapsed());
                QVERIFY(QTest::qWaitFor([&] { return engine.currentFrame()->frame == f && engine.currentFrame()->exact(); }, 20000));
                exact.push_back(t.elapsed());
            }
            int pictures = 0;
            const auto c = connect(&engine, &PlaybackEngine::frameReady, &engine, [&] { ++pictures; });
            t.start();
            while (t.elapsed() < 3000) { // through the file and back
                const double x = double(t.elapsed()) / 1500.0;
                project.timeline()->setPlayhead(int64_t((x < 1 ? x : 2 - x) * double(frames - 1)));
                QTest::qWait(8);
            }
            disconnect(c);
            std::sort(first.begin(), first.end());
            std::sort(exact.begin(), exact.end());
            qInfo("%s: jump: first picture %lld ms (worst %lld), exact %lld ms (worst %lld); drag: %.1f pictures/s",
                state ? "nearest first" : "exact only", qlonglong(first[4]), qlonglong(first.back()),
                qlonglong(exact[4]), qlonglong(exact.back()), pictures / 3.0);
            QVERIFY(QTest::qWaitFor([&] { return !engine.scheduler().busy(); }, 20000));
        }
    }

private:
    static PlaybackEngine::Options makeOptions()
    {
        PlaybackEngine::Options options;
        options.audio.reset(new test::FakeAudioOutput(10, 40));
        return options;
    }
    int64_t setUp(Project& project, PlaybackEngine& engine, const QString& file)
    {
        const ImportResult imported = project.importMedia({file});
        if (imported.importedIds.size() != 1)
            return 0;
        project.beginEdit(QStringLiteral("scrub"));
        TimelineData& tl = project.timeline()->mutableData();
        const media::MediaInfo& info = project.mediaPool()->item(imported.importedIds[0])->info;
        tl = makeDefaultTimeline(QStringLiteral("scrub"), {kFps, 1}, info.displayWidth, info.displayHeight, 1, 1);
        ClipData c;
        c.id = tl.allocateId();
        c.mediaId = imported.importedIds[0];
        c.duration = usToFrames(info.durationUs, Rational {kFps, 1});
        c.sourceDurationUs = info.durationUs;
        tl.videoTracks[0].clips.push_back(c);
        project.endEdit();
        engine.setMediaPool(project.mediaPool());
        engine.setTimeline(project.timeline());
        engine.setOutputClient(this, QSize(640, 360), engine.compositor()->isGpu());
        return c.duration;
    }

    QTemporaryDir m_temp;
    QString m_path;
    std::vector<quint64> m_hash;
    std::vector<int64_t> m_pts;
    std::vector<uint64_t> m_dragged;
};

QTEST_MAIN(TestScrubNear)
#include "test_scrubnear.moc"
