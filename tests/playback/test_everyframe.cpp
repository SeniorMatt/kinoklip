// SPDX-License-Identifier: GPL-3.0-or-later
// Show every frame (spec 337) and what Kinoklip does while nothing happens (spec 336).
#include "PlaybackTestUtil.h"
#include "app/IdleRest.h"
#include "core/Project.h"
#include "media/HwAccel.h"
#include "playback/AudioFeeder.h"
#include "playback/AudioRing.h"
#include "playback/PlaybackEngine.h"
#include "render/Compositor.h"

#include <QElapsedTimer>
#include <QTest>

#include <vector>

using namespace kk;

class TestEveryFrame : public QObject
{
    Q_OBJECT
private Q_SLOTS:
    void cleanup() { Compositor::setRenderDelayForTests(0); }

    /// 60 ms per picture at 25 fps: normal playback has to skip, this mode may not.
    void slowComputerShowsEveryFrame_data()
    {
        QTest::addColumn<bool>("every");
        QTest::newRow("every frame") << true;
        QTest::newRow("in time with the sound") << false;
    }
    void slowComputerShowsEveryFrame()
    {
        QFETCH(bool, every);
        // Normal playback goes up to 15 frames behind before it skips (FrameScheduler): long enough.
        const int frames = every ? 60 : 160;
        Fixture f(every, frames);
        Compositor::setRenderDelayForTests(60);
        QElapsedTimer t;
        t.start();
        f.engine.play();
        QVERIFY(QTest::qWaitFor([&] { return !f.engine.isPlaying(); }, 30000));
        const qint64 ms = t.elapsed();
        const int skipped = f.skipped();
        qInfo("%s: %d pictures, %d skipped, %lld ms for %d ms", every ? "every frame" : "normal",
            int(f.shown.size()), skipped, qlonglong(ms), frames * 40);
        if (every) {
            QCOMPARE(skipped, 0);
            QCOMPARE(f.shown.back(), int64_t(59));
            QVERIFY(ms > 60 * 55); // slower than real time (2400 ms)
            QCOMPARE(f.wrongPlace, 0);
        } else {
            QVERIFY(skipped > 0);
        }
    }

    /// A computer that is fast enough plays as always: in real time, with one unbroken sound.
    void fastComputerPlaysInTime()
    {
        Fixture f(true, 75);
        QElapsedTimer t;
        t.start();
        f.engine.play();
        QVERIFY(QTest::qWaitFor([&] { return !f.engine.isPlaying(); }, 20000));
        QCOMPARE(f.skipped(), 0);
        QVERIFY2(t.elapsed() < 6000, qPrintable(QString::number(t.elapsed())));
        QVERIFY(f.audio->starts() >= 1);
    }

    /// Slow for a while, then fast again: the sound comes back by itself.
    void soundComesBack()
    {
        Fixture f(true, 400);
        Compositor::setRenderDelayForTests(70);
        f.engine.play();
        QVERIFY(QTest::qWaitFor([&] { return f.shown.size() > 12; }, 15000));
        const int before = f.audio->starts();
        Compositor::setRenderDelayForTests(0);
        QVERIFY(QTest::qWaitFor([&] { return f.audio->starts() > before; }, 12000));
        const size_t at = f.shown.size();
        QVERIFY(QTest::qWaitFor([&] { return f.shown.size() > at + 10; }, 10000));
        f.engine.stop();
        QCOMPARE(f.skipped(), 0);
    }

    void idleFeederSleeps()
    {
        AudioRing ring(8192);
        AudioFeeder feeder(&ring);
        QTest::qWait(50);
        const int64_t before = feeder.idleWaits();
        QTest::qWait(400);
        // A condition variable may wake for no reason, but not 100 times.
        QVERIFY2(feeder.idleWaits() - before <= 3, qPrintable(QString::number(feeder.idleWaits())));
        // And it wakes for work.
        feeder.start(std::make_shared<TimelineData>(), 0, SampleLoop {}, 1.0);
        QVERIFY(feeder.waitForFill(2048, 5000) >= 2048);
        feeder.stop();
    }

    void restsWhileAnotherWindowIsActive()
    {
        int rests = 0;
        int wakes = 0;
        bool closed = false;
        IdleRest rest(
            [&] {
                ++rests;
                return closed;
            },
            [&] { ++wakes; }, 20, nullptr);
        rest.applicationStateChanged(Qt::ApplicationInactive);
        QTRY_VERIFY(rests >= 2); // still in use: asks again
        closed = true;
        const int then = rests;
        QTRY_VERIFY(rests > then);
        const int done = rests;
        QTest::qWait(120);
        QCOMPARE(rests, done); // closed: no more timers
        rest.applicationStateChanged(Qt::ApplicationActive);
        QCOMPARE(wakes, 1);
        rest.applicationStateChanged(Qt::ApplicationInactive);
        rest.applicationStateChanged(Qt::ApplicationActive);
        QTest::qWait(80);
        QCOMPARE(rests, done); // back in time: nothing closed
    }

    /// With an NVIDIA card: the connection closes when unused and opens again.
    void cudaClosesAndOpensAgain()
    {
        const auto cuda = [] {
            for (const media::HwDeviceInfo& i : media::hwCapabilities()) {
                if (i.mode == media::HwAccelMode::Cuda)
                    return i.available;
            }
            return false;
        };
        if (!cuda()) {
            QVERIFY(!media::restHwDecoding());
            QSKIP("no NVIDIA decoder here");
        }
        QVERIFY(media::restHwDecoding());
        QVERIFY(!media::restHwDecoding());
        QVERIFY(cuda());
    }

private:
    struct Fixture
    {
        Project project;
        test::FakeAudioOutput* audio = new test::FakeAudioOutput(10, 40);
        PlaybackEngine engine;
        std::vector<int64_t> shown;
        int wrongPlace = 0; ///< the playhead was not where the picture is

        static PlaybackEngine::Options options(test::FakeAudioOutput* a)
        {
            PlaybackEngine::Options o;
            o.audio.reset(a);
            return o;
        }
        Fixture(bool every, int frames)
            : engine(options(audio))
        {
            project.beginEdit(QStringLiteral("every"));
            TimelineData& tl = project.timeline()->mutableData();
            tl = makeDefaultTimeline(QStringLiteral("every"), {25, 1}, 320, 180, 1, 1);
            ClipData c;
            c.id = tl.allocateId();
            c.kind = ClipKind::Solid;
            c.solidColor = QColor(40, 90, 160);
            c.duration = frames;
            tl.videoTracks[0].clips.push_back(c);
            project.endEdit();
            PlaybackBehaviour b;
            b.everyFrame = every;
            engine.setBehaviour(b);
            engine.setMediaPool(project.mediaPool());
            engine.setTimeline(project.timeline());
            engine.setOutputClient(this, QSize(320, 180), false);
            (void)QTest::qWaitFor([&] { return engine.currentFrame() != nullptr; }, 10000);
            QObject::connect(&engine, &PlaybackEngine::frameReady, &engine, [this](const RenderedFramePtr& f) {
                if (engine.isPlaying() && (shown.empty() || shown.back() != f->frame))
                    shown.push_back(f->frame);
            });
            QObject::connect(&engine, &PlaybackEngine::positionChanged, &engine, [this](int64_t at) {
                if (engine.isPlaying() && !shown.empty() && at != shown.back())
                    ++wrongPlace;
            });
        }
        [[nodiscard]] int skipped() const
        {
            int n = 0;
            for (size_t i = 1; i < shown.size(); ++i)
                n += int(std::max<int64_t>(0, shown[i] - shown[i - 1] - 1));
            return n;
        }
    };
};

QTEST_MAIN(TestEveryFrame)
#include "test_everyframe.moc"
