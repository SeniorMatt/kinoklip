// SPDX-License-Identifier: GPL-3.0-or-later
// Data burn-in: drawn only when asked for, the same by the graphics card and the processor,
// a clip's own settings, and saved with the project.
#include "core/Project.h"
#include "core/Serialization.h"
#include "render/BurnInPainter.h"
#include "render/Compositor.h"

#include <QTest>

using namespace kk;

namespace {
TimelineData solidTimeline()
{
    TimelineData t;
    t.width = 320;
    t.height = 180;
    t.fps = {25, 1};
    TrackData v;
    v.id = t.allocateId();
    v.type = TrackType::Video;
    t.videoTracks.push_back(v);
    t.burnIn.field(BurnInItem::Timecode).on = true;
    t.burnIn.field(BurnInItem::CustomText).on = true;
    t.burnIn.text = QStringLiteral("Draft");
    t.burnIn.size = 10;
    return t;
}

QImage render(Compositor& compositor, const TimelineData& t, int64_t frame, bool burnIn)
{
    RenderRequest request;
    request.timeline = std::make_shared<TimelineData>(t);
    request.frame = frame;
    request.outSize = QSize(320, 180);
    request.outputs = OutputImage;
    request.burnIn = burnIn;
    const RenderedFramePtr result = compositor.renderAsync(std::move(request)).get();
    return result && result->ok ? result->image.convertToFormat(QImage::Format_ARGB32) : QImage();
}

int lit(const QImage& image)
{
    int count = 0;
    for (int y = 0; y < image.height(); ++y) {
        for (int x = 0; x < image.width(); ++x)
            count += qGreen(image.pixel(x, y)) > 128;
    }
    return count;
}
} // namespace

class TestBurnIn : public QObject
{
    Q_OBJECT
private slots:
    void drawnOnlyWhenAskedForAndAlikeOnBothRenderers()
    {
        const TimelineData t = solidTimeline();
        Compositor gpu;
        Compositor cpu(Compositor::Options {true});
        const QImage off = render(cpu, t, 3, false);
        QVERIFY(!off.isNull());
        QCOMPARE(lit(off), 0);
        const QImage a = render(cpu, t, 3, true);
        const QImage b = render(gpu, t, 3, true);
        QVERIFY(lit(a) > 20);
        QCOMPARE(b.size(), a.size());
        int different = 0;
        for (int y = 0; y < a.height(); ++y) {
            for (int x = 0; x < a.width(); ++x)
                different += std::abs(qGreen(a.pixel(x, y)) - qGreen(b.pixel(x, y))) > 2;
        }
        QCOMPARE(different, 0);
        QVERIFY(render(cpu, t, 4, true) != a); // the timecode moves on
    }

    void aClipsOwnSettingsReplaceTheProjects()
    {
        TimelineData t = solidTimeline();
        ClipData c;
        c.id = t.allocateId();
        c.kind = ClipKind::Media;
        c.duration = 10;
        c.burnIn = BurnInSettings {}; // everything off
        t.videoTracks[0].clips.push_back(c);
        QVERIFY(render::burnInBoxes(t, 3, QSize(320, 180), nullptr).isEmpty());
        QCOMPARE(render::burnInBoxes(t, 20, QSize(320, 180), nullptr).size(), 2);
    }

    void savedAndKeptOnEveryTimeline()
    {
        Project project;
        BurnInSettings s;
        s.field(BurnInItem::ClipName).on = true;
        s.opacity = 0.5;
        project.setBurnIn(s);
        QCOMPARE(project.burnIn(), s);
        QCOMPARE(burnInFromJson(burnInToJson(s)), s);
        TimelineData loaded;
        QString error;
        QVERIFY(serialization::timelineFromJson(
            serialization::timelineToJson(project.timeline()->data()), loaded, &error));
        QCOMPARE(loaded.burnIn, s);
        project.undo();
        QCOMPARE(project.burnIn(), BurnInSettings {});
    }
};

QTEST_MAIN(TestBurnIn)
#include "test_burnin.moc"
