// SPDX-License-Identifier: GPL-3.0-or-later
// Smart Reframe (spec section 300) on generated footage whose subject position is known.
#include "app/commands/Command.h"
#include "core/MediaPool.h"
#include "core/ParamKeys.h"
#include "core/Project.h"
#include "core/SelectionModel.h"
#include "core/Timeline.h"
#include "matting/ModelCatalog.h"
#include "reframe/ReframeJob.h"
#include "render/Compositor.h"
#include "render/TimelineEval.h"
#include "ui/common/AppContext.h"
#include "ui/dialogs/SmartReframeDialog.h"

#include <QDir>
#include <QJsonArray>
#include <QPainter>
#include <QProcess>
#include <QPushButton>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QUndoStack>

#include <cmath>

using namespace kk;

namespace {

constexpr int kSourceFrames = 100;

/// Centre of the square of "moving.mkv" in source frame n (640 x 360).
QPointF moving(int n)
{
    return QPointF(70 + 5.0 * n, 180);
}
/// Centre of the square of "cut.mkv": left in the first shot, right in the second.
QPointF cutting(int n)
{
    return n < 50 ? QPointF(110, 180) : QPointF(530, 180);
}

bool ffmpeg(const QStringList& arguments)
{
    QProcess p;
    p.start(QStringLiteral("ffmpeg"),
        QStringList {QStringLiteral("-hide_banner"), QStringLiteral("-loglevel"),
            QStringLiteral("error"), QStringLiteral("-y")}
            + arguments);
    return p.waitForFinished(120000) && p.exitCode() == 0;
}

struct Check
{
    int frames = 0;
    int inside = 0;
    int empty = 0; ///< frames with a corner outside the picture
    double acceleration = 0; ///< largest, px per frame squared, cuts left out
    int jumps = 0;
};

} // namespace

class TestSmartReframe : public QObject
{
    Q_OBJECT

    QTemporaryDir m_dir;
    std::unique_ptr<Compositor> m_compositor;
    std::unique_ptr<Project> m_project;
    QString m_path;

    reframe::ReframeRunner::Source source()
    {
        return [this](const std::shared_ptr<const TimelineData>& tl, int64_t frame, QSize size) {
            m_compositor->setMediaPaths(makeMediaPathMap(m_project->mediaPool()->state()));
            RenderRequest r;
            r.timeline = tl;
            r.frame = frame;
            r.outSize = size;
            r.outputs = OutputImage;
            r.subtitles = false;
            return m_compositor->renderAsync(std::move(r));
        };
    }

    /// A 640 x 360 project with @p files one after the other on V1.
    void open(const QStringList& files)
    {
        using commands::CommandRegistry;
        m_path = m_dir.filePath(QStringLiteral("p.kkproj"));
        auto call = [this](const QString& name, QJsonObject args) {
            args.insert(QStringLiteral("project"), m_path);
            const auto r = CommandRegistry::builtin().execute(name, args, {});
            [&] { QVERIFY2(r.ok, qPrintable(name + ": " + r.error)); }();
            return r;
        };
        call("project.new", {{"force", true}, {"width", 640}, {"height", 360}, {"fps", 25}});
        for (const QString& file : files) {
            const auto imported = call("media.import", {{"file", QJsonArray {file}}});
            call("clip.add",
                {{"media", imported.data["imported"].toArray().first().toObject()["id"]}});
        }
        m_project = std::make_unique<Project>();
        QString error;
        QVERIFY2(m_project->load(m_path, &error), qPrintable(error));
    }

    const ClipData& clip(int i = 0) const
    {
        return m_project->timeline()->data().videoTracks.front().clips.at(size_t(i));
    }
    ClipData& editClip(int i = 0)
    {
        return m_project->timeline()->mutableData().videoTracks.front().clips.at(size_t(i));
    }

    /// Analyses clip 0 for a 360 x 640 frame and writes the result into it.
    void reframeClip(double calm = 0.5)
    {
        const auto tl = m_project->timeline()->snapshot();
        QString why;
        auto plan = reframe::planClip(*tl, clip().id,
            reframe::sourcePixels(*m_project, clip()), QSize(360, 640), &why);
        QVERIFY2(plan.has_value(), qPrintable(why));
        reframe::ReframeRunner runner;
        QSignalSpy done(&runner, &reframe::ReframeRunner::finished);
        QVERIFY(runner.start({*plan}, source()));
        QVERIFY(done.wait(120000));
        QVERIFY(done.first().first().toBool());
        TimelineData& d = m_project->timeline()->mutableData();
        QCOMPARE(reframe::applyResults(d, runner.plans(), runner.results(), calm), 1);
        d.width = 360;
        d.height = 640;
    }

    Check check(const ClipData& c, const std::function<QPointF(int)>& subject) const
    {
        const TimelineData& tl = m_project->timeline()->data();
        const QSizeF frame(tl.width, tl.height);
        const QSizeF content = render::fitSize(QSizeF(640, 360), frame);
        const QRectF picture(-content.width() / 2, -content.height() / 2, content.width(),
            content.height());
        Check out;
        std::vector<QPointF> pos;
        for (int64_t local = 0; local < c.duration; ++local) {
            const int n = std::clamp(
                int(double(c.sourceTimeUsAt(c.start + local, tl.fps)) / 40000.0 + 0.01), 0,
                kSourceFrames - 1);
            const QTransform t = render::clipTransform(c, local, frame);
            const QPointF s = subject(n);
            const QPointF at = t.map(QPointF((s.x() / 640 - 0.5) * content.width(),
                (s.y() / 360 - 0.5) * content.height()));
            ++out.frames;
            out.inside += QRectF(QPointF(0, 0), frame).contains(at);
            const QTransform back = t.inverted();
            bool filled = true;
            for (const QPointF corner : {QPointF(0, 0), QPointF(frame.width(), 0),
                     QPointF(0, frame.height()), QPointF(frame.width(), frame.height())})
                filled = filled && picture.adjusted(-0.5, -0.5, 0.5, 0.5).contains(back.map(corner));
            out.empty += !filled;
            pos.emplace_back(c.transform.value(keys::PosX, local),
                c.transform.value(keys::PosY, local));
        }
        for (size_t i = 1; i < pos.size(); ++i) {
            const double step = QLineF(pos[i - 1], pos[i]).length();
            if (step > frame.width() * 0.25) {
                ++out.jumps;
            } else if (i >= 2 && QLineF(pos[i - 2], pos[i - 1]).length() <= frame.width() * 0.25) {
                const QPointF a = pos[i] - 2 * pos[i - 1] + pos[i - 2];
                out.acceleration = std::max(out.acceleration, std::hypot(a.x(), a.y()));
            }
        }
        return out;
    }

    static void verify(const Check& c, int jumps, const char* what)
    {
        qInfo("%s: %d/%d frames with the subject inside, %d not filled, max acceleration %.2f px, "
              "%d jumps",
            what, c.inside, c.frames, c.empty, c.acceleration, c.jumps);
        QVERIFY(c.frames > 0);
        QVERIFY(c.inside * 100 >= c.frames * 95);
        QCOMPARE(c.empty, 0);
        QVERIFY(c.acceleration < 360 * 0.015);
        QCOMPARE(c.jumps, jumps);
    }

    QString movingFile() const { return m_dir.filePath(QStringLiteral("moving.mkv")); }
    QString cutFile() const { return m_dir.filePath(QStringLiteral("cut.mkv")); }

private slots:
    void initTestCase()
    {
        const QStringList lossless {QStringLiteral("-frames:v"), QStringLiteral("100"),
            QStringLiteral("-c:v"), QStringLiteral("ffv1"), QStringLiteral("-pix_fmt"),
            QStringLiteral("yuv420p")};
        QVERIFY(ffmpeg(QStringList {"-f", "lavfi", "-i", "color=c=0x405060:s=640x360:r=25", "-f",
                           "lavfi", "-i", "color=c=0xff8000:s=60x60:r=25", "-filter_complex",
                           "overlay=x='40+5*n':y=150:eval=frame"}
            + lossless + QStringList {movingFile()}));
        QVERIFY(ffmpeg(
            QStringList {"-f", "lavfi", "-i", "color=c=0x405060:s=640x360:r=25:d=2", "-f", "lavfi",
                "-i", "color=c=0x104018:s=640x360:r=25:d=2", "-f", "lavfi", "-i",
                "color=c=0xff8000:s=60x60:r=25:d=2", "-f", "lavfi", "-i",
                "color=c=0xffe000:s=60x60:r=25:d=2", "-filter_complex",
                "[0][2]overlay=x=80:y=150[a];[1][3]overlay=x=500:y=150[b];[a][b]concat=n=2"}
            + lossless + QStringList {cutFile()}));
        m_compositor = std::make_unique<Compositor>();
    }

    void cleanupTestCase() { m_compositor.reset(); }

    void followsTrimmedRetimedAndRotatedClips_data()
    {
        QTest::addColumn<int>("variant");
        QTest::newRow("plain") << 0;
        QTest::newRow("trimmed") << 1;
        QTest::newRow("double speed") << 2;
        QTest::newRow("reversed") << 3;
        QTest::newRow("rotated, flipped, zoomed") << 4;
    }

    void followsTrimmedRetimedAndRotatedClips()
    {
        QFETCH(int, variant);
        open({movingFile()});
        ClipData& c = editClip();
        if (variant == 1) {
            c.sourceInUs = 1000000;
            c.duration = 60;
        } else if (variant == 2) {
            c.speed = 2.0;
            c.duration = 50;
        } else if (variant == 3) {
            c.speed = -1.0;
            c.sourceInUs = 99 * 40000;
        } else if (variant == 4) {
            c.transform.setBase(keys::Rotation, 12);
            c.transform.setStatic(keys::FlipH, true);
            c.transform.setBase(keys::ZoomX, 1.3);
            c.transform.setBase(keys::ZoomY, 1.3);
        }
        const double userZoom = c.transform.value(keys::ZoomX, 0);
        reframeClip();
        verify(check(clip(), moving), 0, QTest::currentDataTag());
        const AnimatedValue x = clip().transform.values.value(keys::PosX);
        QVERIFY(x.isAnimated());
        QVERIFY2(x.keys.size() <= 14, qPrintable(QString::number(x.keys.size())));
        QVERIFY(std::abs(clip().transform.value(keys::ZoomX, 0)) >= userZoom);
    }

    void sceneCutJumpsOnce()
    {
        open({cutFile()});
        reframeClip();
        verify(check(clip(), cutting), 1, "cut");
        const AnimatedValue x = clip().transform.values.value(keys::PosX);
        const qsizetype before = x.indexOf(49);
        QVERIFY(before >= 0 && x.keys.at(before).hold);
        QVERIFY(x.hasKeyAt(50));
    }

    void referencePointFollowsTheBoxedThing()
    {
        open({movingFile()});
        const auto tl = m_project->timeline()->snapshot();
        auto plan = reframe::planClip(*tl, clip().id, QSizeF(640, 360), QSize(360, 640), nullptr);
        QVERIFY(plan);
        plan->referenceFrame = 40; // forwards and backwards from here
        plan->reference = QRectF((moving(40).x() - 30) / 640, 150.0 / 360, 60.0 / 640, 60.0 / 360);
        reframe::ReframeRunner runner;
        QSignalSpy done(&runner, &reframe::ReframeRunner::finished);
        QVERIFY(runner.start({*plan}, source()));
        QVERIFY(done.wait(120000));
        const auto& frames = runner.results().at(clip().id);
        int followed = 0;
        for (size_t i = 0; i < frames.size(); ++i)
            followed += frames[i].detection
                && std::abs(frames[i].detection->x * 640 - moving(int(i)).x()) < 20;
        QVERIFY2(followed >= 90, qPrintable(QString::number(followed)));
    }

    void severalClipsAreOneUndoStepAndSurviveSaving()
    {
        open({movingFile(), cutFile()});
        SelectionModel selection;
        selection.setClips({clip(0).id, clip(1).id});
        AppContext ctx;
        ctx.project = m_project.get();
        ctx.selection = &selection;
        const ClipData first = clip(0), second = clip(1);

        SmartReframeDialog cancelled(ctx, SmartReframeDialog::Purpose::Clips);
        cancelled.setSource(source());
        cancelled.run();
        QVERIFY(cancelled.isRunning());
        cancelled.findChild<QPushButton*>(QStringLiteral("ReframeCancel"))->click();
        QVERIFY(!cancelled.isRunning());
        QCOMPARE(clip(0), first);
        QCOMPARE(clip(1), second);

        const int steps = m_project->undoStack()->count();
        SmartReframeDialog dialog(ctx, SmartReframeDialog::Purpose::Clips);
        dialog.setSource(source());
        dialog.run();
        QTRY_VERIFY_WITH_TIMEOUT(!dialog.isRunning(), 120000);
        QCOMPARE(m_project->undoStack()->count(), steps + 1);
        QVERIFY(reframe::hasUserAnimation(clip(0)));
        QVERIFY(reframe::hasUserAnimation(clip(1)));

        const ParamSet written = clip(0).transform;
        QString error;
        QVERIFY2(m_project->save(m_path, &error), qPrintable(error));
        Project loaded;
        QVERIFY2(loaded.load(m_path, &error), qPrintable(error));
        QCOMPARE(loaded.timeline()->data().videoTracks.front().clips.at(0).transform, written);

        // Existing keys are only replaced after a yes.
        int asked = 0;
        SmartReframeDialog again(ctx, SmartReframeDialog::Purpose::Clips);
        again.setSource(source());
        again.setConfirm([&asked] {
            ++asked;
            return false;
        });
        again.run();
        QCOMPARE(asked, 1);
        QVERIFY(!again.isRunning());

        m_project->undoStack()->undo();
        QCOMPARE(clip(0), first);
        QCOMPARE(clip(1), second);
    }

    void newTimelineInAnotherShape()
    {
        open({movingFile()});
        TimelineData& d = m_project->timeline()->mutableData();
        ClipData title;
        title.kind = ClipKind::Title;
        title.id = d.allocateId();
        title.duration = 50;
        TrackData upper;
        upper.id = d.allocateId();
        upper.clips.push_back(title);
        d.videoTracks.push_back(upper);
        const quint64 original = m_project->activeTimelineUid();
        const TimelineData before = d;

        AppContext ctx;
        SelectionModel selection;
        ctx.project = m_project.get();
        ctx.selection = &selection;
        SmartReframeDialog dialog(ctx, SmartReframeDialog::Purpose::NewTimeline);
        dialog.setSource(source());
        dialog.run();
        QTRY_VERIFY_WITH_TIMEOUT(!dialog.isRunning(), 120000);
        QVERIFY(m_project->activeTimelineUid() != original);
        const TimelineData& copy = m_project->timeline()->data();
        QCOMPARE(copy.width, 360); // 9:16 of a 640 x 360 timeline
        QCOMPARE(copy.height, 640);
        QVERIFY(!copy.useProjectSettings);
        verify(check(clip(), moving), 0, "new timeline");
        QCOMPARE(copy.videoTracks.at(1).clips.at(0).transform.value(keys::ZoomX, 0), 360.0 / 640);
        QCOMPARE(*m_project->timelineData(original), before);
        contactSheet(before);
        m_project->undoStack()->undo();
        QCOMPARE(m_project->activeTimelineUid(), original);
    }

    /// A real person, only when the optional model is there (KK_YOLOX_MODEL).
    void detectorFindsAPerson()
    {
        const QString model = qEnvironmentVariable("KK_YOLOX_MODEL");
        if (model.isEmpty() || !reframe::detectorAvailable())
            QSKIP("no model");
        QCOMPARE(matting::sha256OfFile(model), reframe::detectorModel().sha256);
        QString why;
        const auto detector = reframe::createDetector(model, &why);
        QVERIFY2(detector, qPrintable(why));
        const QImage photo(QStringLiteral(KK_TEST_DATA_DIR
            "/../../scripts/readme-media/photographer.jpg"));
        QVERIFY(!photo.isNull());
        const auto found = detector->detect(photo, std::nullopt);
        QVERIFY(found.has_value());
        qInfo("detector: %.2f %.2f confidence %.2f", found->x, found->y, found->weight);
        QVERIFY(found->weight > 0.5);
    }

private:
    /// Source (top) and reframed (bottom) pictures, for a human look.
    void contactSheet(const TimelineData& before)
    {
        const QString dir = qEnvironmentVariable("KK_REFRAME_SHEET_DIR");
        if (dir.isEmpty())
            return;
        QDir().mkpath(dir);
        const auto wide = std::make_shared<TimelineData>(before);
        wide->videoTracks.resize(1);
        const auto tall = std::make_shared<TimelineData>(m_project->timeline()->data());
        tall->videoTracks.resize(1);
        QImage sheet(5 * 328, 180 + 569 + 24, QImage::Format_RGB32);
        sheet.fill(Qt::white);
        QPainter painter(&sheet);
        for (int i = 0; i < 5; ++i) {
            const int frame = std::min(99, i * 25);
            const auto a = source()(wide, frame, QSize(320, 180)).get();
            const auto b = source()(tall, frame, QSize(320, 569)).get();
            QVERIFY(a && b && a->ok && b->ok);
            painter.drawImage(i * 328, 0, a->image);
            painter.drawImage(i * 328, 204, b->image);
            painter.drawText(i * 328 + 4, 196, QStringLiteral("frame %1").arg(frame));
        }
        painter.end();
        QVERIFY(sheet.save(dir + QStringLiteral("/contact-sheet.png")));
    }
};

QTEST_MAIN(TestSmartReframe)
#include "test_smartreframe.moc"
