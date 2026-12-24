// SPDX-License-Identifier: GPL-3.0-or-later
// Speed of an ordinary editing session on the program engine (spec 379), lines starting with
// SESSION. Only with KK_PERF=1.
//   firstPlay: a 4K HEVC clip (KK_CLIP, else made with libx265), frames dropped in the first
//   3 s after opening and after a seek. KINOKLIP_HWACCEL=off forces software decoding.
//   playAndScrub: two 1080p video tracks with titles and a grade, played for
//   KK_SESSION_SECONDS (default 20), then scrubbed for half as long (run it under a profiler).
#include "../app/PerfUtil.h"
#include "PlaybackTestUtil.h"
#include "core/ParamKeys.h"
#include "core/Project.h"
#include "render/GlApi.h"
#include "playback/PlaybackEngine.h"
#include "render/Compositor.h"

#include <QGuiApplication>
#include <QStandardPaths>
#include <QRandomGenerator>
#include <QTemporaryDir>
#include <QTest>

using namespace kk;

namespace {

QString threadsSince(const QHash<QString, double>& before)
{
    QString out;
    const QHash<QString, double> after = perf::threadCpuMs();
    for (auto it = after.begin(); it != after.end(); ++it) {
        const double used = it.value() - before.value(it.key());
        if (used >= 50)
            out += QStringLiteral(" %1=%2").arg(it.key()).arg(used, 0, 'f', 0);
    }
    return out;
}

void report(const char* what, const PlaybackEngine::Stats& s)
{
    qInfo("SESSION %s: %lld presented, %lld dropped, %lld repeated, %.1f fps, render %.1f ms "
          "[decode %.1f upload %.1f composite %.1f output %.1f]",
        what, qlonglong(s.presented), qlonglong(s.dropped), qlonglong(s.repeatedFrames), s.fps(),
        s.averageRenderMs, s.averageDecodeMs, s.averageUploadMs, s.averageCompositeMs,
        s.averageOutputMs);
}

} // namespace

class TestSessionPerf : public QObject
{
    Q_OBJECT
    QTemporaryDir m_dir;

private Q_SLOTS:
    void initTestCase()
    {
        if (qEnvironmentVariableIsEmpty("KK_PERF"))
            QSKIP("measurement; set KK_PERF=1");
        QStandardPaths::setTestModeEnabled(true);
        QCoreApplication::setOrganizationName(QStringLiteral("kinoklip-tests"));
        QCoreApplication::setApplicationName(QStringLiteral("test_sessionperf"));
        qInfo("SESSION processor: %s", perf::cpuName().constData());
    }

    void firstPlay()
    {
        QString clip = qEnvironmentVariable("KK_CLIP");
        if (clip.isEmpty()) {
            clip = m_dir.filePath(QStringLiteral("hevc4k.mp4"));
            QVERIFY(perf::makeClip(clip, QStringLiteral("3840x2160"), 12, QStringLiteral("libx265")));
        }
        for (int run = 0; run < 3; ++run) {
            Project project;
            const QString id = project.importMedia({clip}).importedIds.value(0);
            QVERIFY(!id.isEmpty());
            const media::MediaInfo info = project.mediaPool()->item(id)->info;
            project.beginEdit(QStringLiteral("clip"));
            TimelineData& tl = project.timeline()->mutableData();
            tl = makeDefaultTimeline(QStringLiteral("t"), {30, 1}, 3840, 2160, 1, 1);
            ClipData c;
            c.id = tl.allocateId();
            c.mediaId = id;
            c.sourceDurationUs = info.durationUs;
            c.duration = info.durationUs * 30 / 1'000'000 - 1;
            tl.videoTracks[0].clips.push_back(c);
            project.endEdit();
            PlaybackEngine::Options options;
            options.audio = std::make_unique<test::FakeAudioOutput>(10, 40);
            QElapsedTimer opening;
            opening.start();
            PlaybackEngine engine(std::move(options));
            engine.setMediaPool(project.mediaPool());
            engine.setTimeline(project.timeline());
            int client = 0;
            engine.setOutputClient(&client, QSize(1280, 720), engine.compositor()->isGpu());
            QVERIFY(QTest::qWaitFor([&] { return engine.currentFrame() != nullptr; }, 20000));
            qInfo("SESSION first picture after %lld ms on %s", qlonglong(opening.elapsed()),
                qPrintable(engine.compositor()->backendDescription()));
            QTest::qWait(300); // the user reaches for Space
            const auto play = [&](const char* what) {
                engine.resetStats();
                QElapsedTimer t;
                t.start();
                const int64_t from = project.timeline()->playhead();
                engine.play();
                const bool moved = QTest::qWaitFor(
                    [&] { return engine.currentFrame()->frame > from; }, 5000);
                const qint64 movedMs = t.elapsed();
                QTest::qWait(int(std::max<qint64>(0, 3000 - t.elapsed())));
                const PlaybackEngine::Stats s = engine.stats();
                engine.pause();
                QVERIFY(moved);
                report(what, s);
                qInfo("SESSION %s: the picture moved after %lld ms", what, qlonglong(movedMs));
            };
            play("first 3 s after opening");
            engine.seek(180);
            project.timeline()->setPlayhead(180);
            QVERIFY(QTest::qWaitFor(
                [&] { return engine.currentFrame()->frame == 180; }, 20000));
            QTest::qWait(300);
            play("3 s after a seek");
        }
    }

    void playAndScrub()
    {
        const QString clip = m_dir.filePath(QStringLiteral("hd.mp4"));
        QVERIFY(perf::makeClip(clip, QStringLiteral("1920x1080"), 20, QStringLiteral("libx264")));
        Project project;
        const QString id = project.importMedia({clip}).importedIds.value(0);
        QVERIFY(!id.isEmpty());
        project.beginEdit(QStringLiteral("session"));
        TimelineData& tl = project.timeline()->mutableData();
        tl = makeDefaultTimeline(QStringLiteral("t"), {30, 1}, 1920, 1080, 2, 2);
        ClipGrade grade;
        GradeNode node;
        node.id = 1;
        node.params.setBase(gradekeys::Saturation, 1.3);
        node.params.setBase(gradekeys::Contrast, 1.15);
        grade.nodes = {node};
        grade.output = 1;
        constexpr int kLength = 150; // 5 s clips
        constexpr int kClips = 24;
        for (int i = 0; i < kClips; ++i) {
            ClipData c;
            c.id = tl.allocateId();
            c.mediaId = id;
            c.sourceDurationUs = 20'000'000;
            c.sourceInUs = (i % 3) * 5'000'000;
            c.start = i * kLength;
            c.duration = kLength;
            c.grade = grade;
            tl.videoTracks[0].clips.push_back(c);
            ClipData title;
            title.id = tl.allocateId();
            title.kind = ClipKind::Title;
            title.start = i * kLength + 30;
            title.duration = 90;
            title.title.setStatic(keys::Text, QStringLiteral("Chapter %1 of the holiday").arg(i));
            title.title.setBase(keys::Size, 90);
            tl.videoTracks[1].clips.push_back(title);
        }
        project.endEdit();
        PlaybackEngine::Options options;
        options.audio = std::make_unique<test::FakeAudioOutput>(10, 40);
        PlaybackEngine engine(std::move(options));
        engine.setMediaPool(project.mediaPool());
        engine.setTimeline(project.timeline());
        int client = 0;
        engine.setOutputClient(&client, QSize(1280, 720), engine.compositor()->isGpu());
        QVERIFY(QTest::qWaitFor([&] { return engine.currentFrame() != nullptr; }, 20000));
        const int seconds = qEnvironmentVariableIntValue("KK_SESSION_SECONDS") ?: 20;
        QHash<QString, double> before = perf::threadCpuMs();
        engine.play();
        engine.resetStats();
        QTest::qWait(seconds * 1000);
        report("play", engine.stats());
        engine.pause();
        qInfo("SESSION play %d s, thread ms:%s", seconds, qPrintable(threadsSince(before)));
        before = perf::threadCpuMs();
        QRandomGenerator rng(379);
        QElapsedTimer t;
        t.start();
        int asked = 0, shown = 0;
        int64_t last = -1;
        int64_t frame = 0;
        while (t.elapsed() < seconds * 500) {
            // A drag: mostly small steps, now and then a jump.
            frame = rng.bounded(10) == 0 ? rng.bounded(kClips * kLength - 1)
                                         : std::clamp<int64_t>(frame + rng.bounded(-6, 12), 0,
                                               kClips * kLength - 1);
            project.timeline()->setPlayhead(frame);
            engine.seek(frame);
            ++asked;
            QTest::qWait(16);
            if (engine.currentFrame()->frame != last) {
                last = engine.currentFrame()->frame;
                ++shown;
            }
        }
        qInfo("SESSION scrub: %d moves, %d pictures shown in %lld ms, thread ms:%s", asked, shown,
            qlonglong(t.elapsed()), qPrintable(threadsSince(before)));
    }
};

int main(int argc, char** argv)
{
    QCoreApplication::setAttribute(Qt::AA_ShareOpenGLContexts);
    render::applyGlApiFromEnvironment();
    QGuiApplication app(argc, argv);
    TestSessionPerf test;
    return QTest::qExec(&test, argc, argv);
}

#include "test_sessionperf.moc"
