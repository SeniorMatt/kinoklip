// SPDX-License-Identifier: GPL-3.0-or-later
// Effect-heavy compositor benchmark at 1080p25 (prints ms/frame, asserts only that frames
// render): plain, a four-node colour grade with curves + qualifier, a 2D title, a node graph
// (Transform, Blur, Matte Control, Background, Merge), a 3D text scene (extruded Text3D +
// Renderer3D), a cross dissolve. Each as viewer path (texture) and export path (image readback,
// 3 requests in flight). Measurement: only runs with KK_PERF_FX=1.
//   KK_FX_FRAMES=<frames per measurement, default 75>  KK_FX_ONLY=<scenario name filter>
#include "RenderTestUtil.h"
#include "core/CompOps.h"
#include "core/Grade.h"
#include "core/NodeRegistry.h"
#include "render/Compositor.h"

#include <QElapsedTimer>

#include <deque>

using namespace kk;
using namespace kk::test;
namespace co = kk::compops;
namespace go = kk::gradeops;
namespace gk = kk::gradekeys;

namespace {

const QString kVideo = QStringLiteral("perf");
const int kClipFrames = 200;

TimelineData base()
{
    TimelineData tl = emptyTimeline(1920, 1080);
    tl.videoTracks.resize(3);
    for (TrackData& t : tl.videoTracks) {
        if (!t.id)
            t.id = tl.allocateId();
    }
    return tl;
}

ClipData video(TimelineData& tl, int64_t start = 0)
{
    return mediaClip(tl, kVideo, start, kClipFrames, 0, 8'000'000);
}

TimelineData plain()
{
    TimelineData tl = base();
    addClip(tl, TrackType::Video, 0, video(tl));
    return tl;
}

TimelineData grade()
{
    TimelineData tl = base();
    ClipData c = video(tl);
    const quint64 n1 = go::initialize(c.grade);
    c.grade.node(n1)->params.setBase(gk::LiftR, 0.03);
    c.grade.node(n1)->params.setBase(gk::GainB, 1.1);
    c.grade.node(n1)->params.setBase(gk::Contrast, 1.2);
    GradeCurves& curves = c.grade.node(n1)->curves;
    curves[GradeCurve::Luma] = {{0, 0}, {0.25, 0.2}, {0.75, 0.82}, {1, 1}};
    const quint64 n2 = go::addSerialNode(c.grade, n1);
    c.grade.node(n2)->params.setBase(gk::Saturation, 1.3);
    c.grade.node(n2)->params.setBase(gk::Temperature, 0.2);
    const quint64 n3 = go::addSerialNode(c.grade, n2);
    GradeQualifier& q = c.grade.node(n3)->qualifier;
    q.enabled = true;
    q.hueCenter = 0.1;
    q.hueWidth = 0.3;
    c.grade.node(n3)->params.setBase(gk::Hue, 30);
    const quint64 n4 = go::addSerialNode(c.grade, n3);
    c.grade.node(n4)->params.setBase(gk::Shadows, 0.3);
    c.grade.node(n4)->params.setBase(gk::MidtoneDetail, 0.4);
    addClip(tl, TrackType::Video, 0, c);
    return tl;
}

TimelineData title2d()
{
    TimelineData tl = plain();
    ClipData title = titleClip(tl, QStringLiteral("Kinoklip benchmark"), 0, kClipFrames, 120);
    title.title.setBase(keys::OutlineWidth, 4);
    title.title.setStatic(keys::Shadow, true);
    addClip(tl, TrackType::Video, 1, title);
    return tl;
}

TimelineData nodes()
{
    TimelineData tl = base();
    ClipData c = video(tl);
    Composition comp = co::defaultComposition();
    quint64 in = 0;
    for (const CompNode& n : comp.nodes) {
        if (n.type == nodetypes::MediaIn)
            in = n.id;
    }
    const co::AddResult tr = co::addNodeAfter(comp, nodetypes::Transform, in);
    comp.node(tr.node)->params.setBase(nodekeys::Angle, 4.0);
    const co::AddResult bl
        = co::addNodeAfter(comp, nodetypes::EffectPrefix + QStringLiteral("gaussian_blur"), tr.node);
    const co::AddResult mc = co::addNodeAfter(comp, nodetypes::MatteControl, bl.node);
    co::addNodeAfter(comp, nodetypes::Background, mc.node);
    c.composition = comp;
    addClip(tl, TrackType::Video, 0, c);
    return tl;
}

TimelineData text3d(bool spin = false)
{
    TimelineData tl = base();
    ClipData c = video(tl);
    Composition comp = co::defaultComposition();
    const quint64 tx = co::addNode(comp, nodetypes::Text3D, {});
    comp.node(tx)->params.setBase(nodekeys::ExtrudeDepth, 0.15);
    comp.node(tx)->params.setBase(nodekeys::BevelDepth, 0.03);
    comp.node(tx)->params.setBase(nodekeys::BevelWidth, 0.02);
    if (spin) {
        comp.node(tx)->params.animated(nodekeys::RotateY, 0).setKey(0, 0.0);
        comp.node(tx)->params.animated(nodekeys::RotateY, 0).setKey(200, 90.0);
    }
    const quint64 mg = co::addNode(comp, nodetypes::Merge3D, {});
    const quint64 rn = co::addNode(comp, nodetypes::Renderer3D, {});
    co::connect(comp, tx, 0, mg, nodeports::Scene1);
    co::connect(comp, mg, 0, rn, nodeports::Input);
    quint64 in = 0;
    for (const CompNode& n : comp.nodes) {
        if (n.type == nodetypes::MediaIn)
            in = n.id;
    }
    const quint64 mer = co::addNode(comp, nodetypes::Merge, {});
    co::connect(comp, rn, 0, mer, nodeports::Foreground);
    co::connect(comp, in, 0, mer, nodeports::Background);
    co::connect(comp, mer, 0, comp.mediaOutId, nodeports::Input);
    c.composition = comp;
    addClip(tl, TrackType::Video, 0, c);
    return tl;
}

TimelineData text3dSpin()
{
    return text3d(true);
}

TimelineData dissolve()
{
    TimelineData tl = base();
    ClipData a = video(tl, 0);
    a.duration = 100;
    ClipData b = mediaClip(tl, kVideo, 100, 100, 3'000'000, 8'000'000);
    b.transitionIn = TransitionData {};
    b.transitionIn->duration = 100;
    addClip(tl, TrackType::Video, 0, a);
    addClip(tl, TrackType::Video, 0, b);
    return tl;
}

} // namespace

class TestFxPerf : public QObject
{
    Q_OBJECT

    std::unique_ptr<Compositor> m_gpu;
    int m_frames = 75;

    double measure(const std::shared_ptr<const TimelineData>& tl, unsigned outputs, int inFlight,
        int from)
    {
        (void)m_gpu->render(tl, from, {}, Quality::Full, outputs);
        QElapsedTimer timer;
        timer.start();
        std::deque<std::future<RenderedFramePtr>> queue;
        int done = 0;
        for (int f = 1; f <= m_frames; ++f) {
            RenderRequest rq;
            rq.timeline = tl;
            rq.frame = from + f;
            rq.quality = Quality::Full;
            rq.outputs = outputs;
            queue.push_back(m_gpu->renderAsync(rq));
            while (int(queue.size()) >= inFlight) {
                const RenderedFramePtr r = queue.front().get();
                queue.pop_front();
                if (!r->ok)
                    return -1;
                ++done;
            }
        }
        while (!queue.empty()) {
            queue.front().get();
            queue.pop_front();
            ++done;
        }
        return timer.nsecsElapsed() / 1e6 / done;
    }

private slots:
    void initTestCase()
    {
        if (qEnvironmentVariableIsEmpty("KK_PERF_FX"))
            QSKIP("measurement; set KK_PERF_FX=1");
        QString why;
        if (!ensureFixtures(&why))
            QSKIP(qPrintable(why));
        if (const int n = qEnvironmentVariableIntValue("KK_FX_FRAMES"); n > 0)
            m_frames = n;
        m_gpu = std::make_unique<Compositor>();
        auto paths = std::make_shared<MediaPathMap>();
        paths->insert(kVideo, fixture("perf_1080p.mp4"));
        m_gpu->setMediaPaths(paths);
        qInfo("backend: %s, %d frames per measurement", qPrintable(m_gpu->backendDescription()),
            m_frames);
    }

    void benchmark()
    {
        if (!m_gpu || !m_gpu->isGpu())
            QSKIP("no OpenGL");
        struct Row
        {
            const char* name;
            TimelineData (*make)();
            int from;
        };
        const Row rows[] = {{"plain", plain, 0}, {"grade x4", grade, 0}, {"title 2D", title2d, 0},
            {"node graph", nodes, 0}, {"3D text", [] { return text3d(); }, 0}, {"3D spin", text3dSpin, 0}, {"dissolve", dissolve, 60}};
        const QString only = qEnvironmentVariable("KK_FX_ONLY");
        for (const Row& r : rows) {
            if (!only.isEmpty() && !QString::fromLatin1(r.name).contains(only))
                continue;
            const auto tl = snap(r.make());
            const double texture = measure(tl, OutputTexture, 1, r.from);
            const double exportMs = measure(tl, OutputImage, 3, r.from);
            QVERIFY(texture > 0 && exportMs > 0);
            qInfo("FX %-12s texture %7.2f ms | export (readback x3) %7.2f ms", r.name, texture,
                exportMs);
        }
    }

    void cleanupTestCase() { m_gpu.reset(); }
};

int main(int argc, char** argv)
{
    return kk::test::glTestMain<TestFxPerf>(argc, argv);
}

#include "test_fxperf.moc"
