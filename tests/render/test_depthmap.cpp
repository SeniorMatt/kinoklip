// SPDX-License-Identifier: GPL-3.0-or-later
// Depth Map, Rack Focus, Relight and the Color page's Depth Range (spec 382), with a stand-in
// depth source (the left half near, the right half far): the real model is never needed.
#include "RenderTestUtil.h"
#include "core/EffectRegistry.h"
#include "core/Grade.h"
#include "core/Project.h"
#include "core/Serialization.h"
#include "core/VideoEffectKeys.h"
#include "matting/DepthMap.h"
#include "matting/MatteService.h"
#include "render/Compositor.h"
#include "render/GradeEval.h"

#include <QTemporaryDir>
#include <QTest>

#include <atomic>

using namespace kk;
using namespace kk::test;
using namespace kk::matting;
namespace k = kk::fxkeys;

namespace {

constexpr int kW = 320, kH = 180;

/// 255 on the left half, 0 on the right; its grey level follows the frame source's picture so
/// that neighbouring frames can differ.
class SplitDepth final : public MatteBackend
{
public:
    QImage process(const QImage& rgb, MatteQuality, bool) override
    {
        QImage m(rgb.size(), QImage::Format_Grayscale8);
        const int base = qGray(rgb.pixel(0, 0));
        for (int y = 0; y < m.height(); ++y)
            for (int x = 0; x < m.width(); ++x)
                m.scanLine(y)[x] = uchar(x < m.width() / 2 ? 255 - base : base);
        return m;
    }
};

int meanDiff(const QImage& a, const QImage& b, const QRect& area)
{
    long sum = 0;
    for (int y = area.top(); y <= area.bottom(); ++y)
        for (int x = area.left(); x <= area.right(); ++x)
            sum += std::abs(qGray(a.pixel(x, y)) - qGray(b.pixel(x, y)));
    return int(sum / (long(area.width()) * area.height()));
}

} // namespace

class TestDepthMap : public QObject
{
    Q_OBJECT
    std::unique_ptr<Compositor> m_gpu;
    QTemporaryDir m_dir;
    QString m_fixtureError;
    std::shared_ptr<MediaPathMap> m_map = std::make_shared<MediaPathMap>();
    std::atomic<bool> m_moving {false}; ///< the source picture brightens from frame to frame

    bool gpuReady() const { return m_gpu && m_gpu->isGpu(); }

    void useStandIn()
    {
        auto& s = MatteService::instance();
        s.unload();
        s.setBackendFactory(
            [](const QString&, QString*) { return std::make_unique<SplitDepth>(); });
        s.setFrameSource([this](const QString&, int64_t ms, int) {
            QImage i(160, 90, QImage::Format_RGB32);
            const int v = m_moving ? int((ms / 40) % 5) * 20 : 0;
            i.fill(QColor(v, v, v));
            return i;
        });
    }

    QImage render(const QVector<EffectInstance>& effects)
    {
        TimelineData tl = emptyTimeline(kW, kH);
        ClipData clip = mediaClip(tl, QStringLiteral("v"), 0, 40);
        clip.effects = effects;
        addClip(tl, TrackType::Video, 0, std::move(clip));
        RenderRequest rq {snap(tl), nullptr, 10, {}, Quality::Full, OutputImage};
        rq.waitForAi = true;
        return m_gpu->renderAsync(std::move(rq)).get()->image;
    }

    static EffectInstance effect(const char* id)
    {
        EffectInstance e = EffectRegistry::instance().createEffect(QLatin1String(id), 900);
        e.params.setBase(k::DepthSteady, 0);
        return e;
    }

private slots:
    void initTestCase()
    {
        QVERIFY(m_dir.isValid());
        setModelsDirectoryForTests(m_dir.path() + QStringLiteral("/models"));
        MatteService::instance().setCacheRoot(m_dir.path() + QStringLiteral("/cache"));
        m_gpu = std::make_unique<Compositor>();
        QString why;
        if (ensureFixtures(&why))
            m_map->insert(QStringLiteral("v"), fixture("h264_25fps.mp4"));
        else
            m_fixtureError = why;
        m_gpu->setMediaPaths(m_map);
    }
    void cleanupTestCase()
    {
        MatteService::instance().setBackendFactory({});
        MatteService::instance().setFrameSource({});
        m_gpu.reset();
        setModelsDirectoryForTests({});
    }

    void modelIsTheSmallApacheOne()
    {
        const ModelInfo& m = depthModel();
        QCOMPARE(m.licence, QStringLiteral("Apache-2.0"));
        QVERIFY(m.name.contains(QStringLiteral("Small")));
        QCOMPARE(m.sha256.size(), 64);
        QVERIFY(isAllowedDownloadUrl(m.url));
    }

    void rangeMaskAndScaling()
    {
        QImage map(3, 1, QImage::Format_Grayscale8);
        map.scanLine(0)[0] = 255; // distance 0
        map.scanLine(0)[1] = 128; // distance 50
        map.scanLine(0)[2] = 0; // distance 100
        const QImage front = depthRangeMask(map, 0, 25, 0, false);
        QCOMPARE(int(front.constScanLine(0)[0] == 255 ? 1 : 0), 1);
        QCOMPARE(int(front.constScanLine(0)[1]), 0);
        QCOMPARE(int(front.constScanLine(0)[2]), 0);
        const QImage all = depthRangeMask(map, 0, 100, 10, false);
        QCOMPARE(int(all.constScanLine(0)[2]), 255);
        const QImage out = depthRangeMask(map, 0, 25, 0, true);
        QCOMPARE(int(out.constScanLine(0)[0]), 0);
        QCOMPARE(int(out.constScanLine(0)[2]), 255);

        const float values[4] = {1.f, 2.f, 3.f, 5.f};
        const QImage scaled = depthFromValues(values, 4, 1);
        QCOMPARE(int(scaled.constScanLine(0)[0]), 0);
        QCOMPARE(int(scaled.constScanLine(0)[3]), 255);
    }

    void steadyOverTimeIsTheSameHoweverTheFrameIsReached()
    {
        useStandIn();
        m_moving = true;
        const QString path = m_dir.filePath(QStringLiteral("a.mp4"));
        const auto alone = depthMap(path, 0.4, 25.0, 0.0, false, true);
        const auto steady = depthMap(path, 0.4, 25.0, 0.5, false, true);
        QVERIFY(alone && steady);
        QVERIFY(*alone != *steady); // the neighbours are darker and brighter
        MatteService::instance().unload(); // from the disk cache, after other frames
        useStandIn();
        (void)depthMap(path, 2.0, 25.0, 0.5, false, true);
        const auto again = depthMap(path, 0.4, 25.0, 0.5, false, true);
        QVERIFY(again);
        QCOMPARE(*again, *steady);
        m_moving = false;
    }

    void effectsDoNothingWithoutTheModel()
    {
        if (!gpuReady())
            QSKIP("no OpenGL");
        QVERIFY2(m_fixtureError.isEmpty(), qPrintable(m_fixtureError));
        MatteService::instance().unload();
        MatteService::instance().setBackendFactory({});
        MatteService::instance().setFrameSource({});
        QVERIFY(!MatteService::instance().status(MatteModel::Depth).ready);
        const QImage plain = render({});
        // (An effect in the stack may round a level differently from none at all.)
        for (const char* id : {fxid::DepthMap, fxid::RackFocus, fxid::Relight}) {
            const QImage with = render({effect(id)});
            QVERIFY2(meanDiff(with, plain, plain.rect()) <= 1, id);
        }
    }

    void depthMapShowsTheMapAndKeepsARange()
    {
        if (!gpuReady())
            QSKIP("no OpenGL");
        useStandIn();
        EffectInstance e = effect(fxid::DepthMap);
        const QImage map = render({e});
        QVERIFY(qGray(map.pixel(kW / 4, kH / 2)) > 240);
        QVERIFY(qGray(map.pixel(kW * 3 / 4, kH / 2)) < 15);
        e.params.setStatic(k::DepthOutput, fxchoice::DepthCut);
        const QImage cut = render({e});
        QCOMPARE(cut.pixelColor(kW / 4, kH / 2).alpha(), 255);
        QCOMPARE(cut.pixelColor(kW * 3 / 4, kH / 2).alpha(), 0);
    }

    void rackFocusBlursWhatIsOutOfFocus()
    {
        if (!gpuReady())
            QSKIP("no OpenGL");
        useStandIn();
        const QImage plain = render({});
        const QRect left(20, 20, kW / 2 - 60, kH - 40);
        const QRect right = left.translated(kW / 2 + 20, 0);
        EffectInstance e = effect(fxid::RackFocus);
        e.params.setBase(k::FocusDistance, 0); // the near half
        const QImage nearFocus = render({e});
        QCOMPARE(meanDiff(nearFocus, plain, left), 0);
        QVERIFY(meanDiff(nearFocus, plain, right) > 0);
        // Again: the same picture (Apple's software OpenGL repeats a blur within a level only).
        QCOMPARE(meanDiff(render({e}), nearFocus, plain.rect()), 0);
        e.params.setBase(k::FocusDistance, 100);
        const QImage farFocus = render({e});
        QCOMPARE(meanDiff(farFocus, plain, right), 0);
        QVERIFY(meanDiff(farFocus, plain, left) > 0);
        e.params.setBase(k::FocusBlur, 0);
        QCOMPARE(render({e}), plain);
    }

    void relightAddsLightAndNothingAtZero()
    {
        if (!gpuReady())
            QSKIP("no OpenGL");
        useStandIn();
        const QImage plain = render({});
        EffectInstance e = effect(fxid::Relight);
        const QImage lit = render({e});
        QVERIFY(meanDiff(lit, plain, QRect(20, 20, 80, 60)) > 0);
        e.params.setBase(k::LightStrength, 0);
        QCOMPARE(render({e}), plain);
    }

    void depthRangeLimitsAGradeNode()
    {
        ClipGrade g;
        const quint64 n = gradeops::initialize(g);
        g.node(n)->params.setBase(gradekeys::GainR, 1.5);
        g.node(n)->depth.enabled = true;
        g.node(n)->depth.farLimit = 30;
        QCOMPARE(serialization::gradeFromJson(serialization::gradeToJson(g)), g);

        QImage base(40, 20, QImage::Format_ARGB32_Premultiplied);
        base.fill(QColor(100, 100, 100));
        QImage map(4, 2, QImage::Format_Grayscale8);
        for (int y = 0; y < 2; ++y)
            for (int x = 0; x < 4; ++x)
                map.scanLine(y)[x] = x < 2 ? 255 : 0;
        grademath::PictureGeometry geometry;
        geometry.width = 40;
        geometry.height = 20;
        render::PreparedGrade prepared = render::prepareGrade(g, 0, geometry);
        QVERIFY(render::usesDepth(prepared));
        render::applyDepthRanges(prepared, std::make_shared<const QImage>(map), geometry);
        QImage out = base;
        render::applyGrade(prepared, out);
        QVERIFY(std::abs(qRed(out.pixel(5, 10)) - 150) <= 1);
        QVERIFY(std::abs(qRed(out.pixel(35, 10)) - 100) <= 1);
        // No map (no model): the node changes nothing.
        prepared = render::prepareGrade(g, 0, geometry);
        render::applyDepthRanges(prepared, {}, geometry);
        out = base;
        render::applyGrade(prepared, out);
        QCOMPARE(out, base);
    }
};

QTEST_MAIN(TestDepthMap)
#include "test_depthmap.moc"
