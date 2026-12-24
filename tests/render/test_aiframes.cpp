// SPDX-License-Identifier: GPL-3.0-or-later
// Speed Warp and Super Scale (spec 383) with a stand-in for the models: tiles, the cache, cancel,
// the viewer against a render that waits, saving and undo. No model file is needed.
#include "RenderTestUtil.h"
#include "aiframes/FrameMath.h"
#include "aiframes/FrameService.h"
#include "core/Project.h"
#include "core/Retime.h"
#include "core/RetimeOps.h"
#include "core/Serialization.h"
#include "render/Compositor.h"

#include <QElapsedTimer>
#include <QProcess>
#include <QRegion>
#include <QTemporaryDir>

using namespace kk;
using namespace kk::test;
using aiframes::FrameModel;
using aiframes::FrameService;
namespace rops = kk::retimeops;

namespace {

/// Speed Warp answers with the second frame (unlike a blend or optical flow), Super Scale with
/// the nearest pixel.
class FakeBackend : public aiframes::FrameBackend
{
public:
    QImage interpolate(const QImage&, const QImage& b, float) override { return b; }
    QImage upscale(const QImage& image) override
    {
        return image.scaled(image.size() * aiframes::kModelScale, Qt::IgnoreAspectRatio,
            Qt::FastTransformation);
    }
};

aiframes::BackendFactory fakeFactory()
{
    return [](FrameModel, const QString&, QString*) {
        return std::make_unique<FakeBackend>();
    };
}

/// A picture with no two neighbouring pixels alike.
QImage noise(int w, int h)
{
    QImage image(w, h, QImage::Format_RGBA64_Premultiplied);
    for (int y = 0; y < h; ++y) {
        auto* line = reinterpret_cast<quint16*>(image.scanLine(y));
        for (int x = 0; x < w; ++x) {
            for (int c = 0; c < 3; ++c)
                line[x * 4 + c] = quint16((x * 7919 + y * 104729 + c * 31) % 65536);
            line[x * 4 + 3] = 65535;
        }
    }
    return image;
}

aiframes::FrameRequest warpRequest(const QByteArray& key, float t)
{
    aiframes::FrameRequest r;
    r.key = key;
    r.t = t;
    return r;
}

} // namespace

class TestAiFrames : public QObject
{
    Q_OBJECT

    QTemporaryDir m_tmp;
    QString m_boxVideo; ///< white 40 px box moving 8 px per frame on black (empty = no ffmpeg)

    /// Calls frame() without waiting until the worker has made the picture.
    static aiframes::FramePtr eventually(
        const aiframes::FrameRequest& r, const FrameService::Inputs& inputs)
    {
        QElapsedTimer timer;
        timer.start();
        aiframes::FramePtr out;
        while (!(out = FrameService::instance().frame(r, inputs, false)) && timer.elapsed() < 20000)
            QTest::qWait(10);
        return out;
    }

    static QImage rendered(Compositor& c, const std::shared_ptr<const TimelineData>& shot,
        const std::shared_ptr<MediaPathMap>& media, int64_t frame, bool wait)
    {
        RenderRequest request {shot, media, frame, QSize(), Quality::Full, OutputImage};
        request.waitForAi = wait;
        const RenderedFramePtr out = c.renderAsync(std::move(request)).get();
        return out && out->ok ? out->image : QImage();
    }

private slots:
    void initTestCase()
    {
        QVERIFY(m_tmp.isValid());
        const QString out = m_tmp.filePath(QStringLiteral("box.mkv"));
        QProcess ff;
        ff.start(QStringLiteral("ffmpeg"),
            {QStringLiteral("-hide_banner"), QStringLiteral("-loglevel"), QStringLiteral("error"),
                QStringLiteral("-y"), QStringLiteral("-f"), QStringLiteral("lavfi"),
                QStringLiteral("-i"), QStringLiteral("color=c=black:s=320x180:r=25:d=1"),
                QStringLiteral("-f"), QStringLiteral("lavfi"), QStringLiteral("-i"),
                QStringLiteral("color=c=white:s=40x40:r=25:d=1"), QStringLiteral("-filter_complex"),
                QStringLiteral("[0][1]overlay=x='8*n':y=70"), QStringLiteral("-c:v"),
                QStringLiteral("ffv1"), QStringLiteral("-pix_fmt"), QStringLiteral("yuv444p"),
                out});
        if (ff.waitForFinished(60000) && ff.exitCode() == 0)
            m_boxVideo = out;
    }

    void init()
    {
        FrameService& s = FrameService::instance();
        s.setCacheRoot(m_tmp.filePath(QStringLiteral("cache")));
        s.setCacheLimit(1 << 30);
        s.setTileSize(0, 0);
        s.setBackendFactory(fakeFactory());
        s.clearCache();
    }

    void cleanupTestCase() { FrameService::instance().setBackendFactory({}); }

    void tilesCoverThePicture()
    {
        const QVector<QRect> tiles = aiframes::tileRects(QSize(100, 70), 32, 8);
        QRegion covered;
        for (const QRect& r : tiles) {
            QCOMPARE(r.size(), QSize(32, 32));
            QVERIFY(QRect(0, 0, 100, 70).contains(r));
            covered += r;
        }
        QCOMPARE(covered, QRegion(0, 0, 100, 70));
        QCOMPARE(aiframes::tileRects(QSize(20, 10), 32, 8).size(), 1);
    }

    void tiledEqualsWhole()
    {
        const QImage in = noise(100, 70);
        FakeBackend fake;
        const QImage whole = fake.upscale(in);
        const QImage tiled = aiframes::runTiled(
            in.size(), 32, 8, 4, [&](const QRect& r) { return fake.upscale(in.copy(r)); }, {});
        QCOMPARE(tiled, whole);
        // Stopped by the caller: no picture.
        QVERIFY(aiframes::runTiled(
            in.size(), 32, 8, 4, [&](const QRect& r) { return fake.upscale(in.copy(r)); },
            [](int i, int) { return i < 2; })
                    .isNull());
    }

    void tilesCrossFade()
    {
        // Every tile a different grey: the join has no step larger than one part of the fade.
        int n = 0;
        const QImage out = aiframes::runTiled(
            QSize(96, 96), 40, 16, 1,
            [&](const QRect& r) {
                QImage piece(r.size(), QImage::Format_RGBA64_Premultiplied);
                piece.fill(QColor(15 * n, 15 * n, 15 * n));
                ++n;
                return piece;
            },
            {});
        QVERIFY(n > 3);
        for (int y = 0; y < out.height(); ++y) {
            for (int x = 1; x < out.width(); ++x) {
                QVERIFY(std::abs(qRed(out.pixel(x, y)) - qRed(out.pixel(x - 1, y))) <= 8);
                QVERIFY(std::abs(qRed(out.pixel(y, x)) - qRed(out.pixel(y, x - 1))) <= 16);
            }
        }
    }

    void cacheKeysAndDisk()
    {
        FrameService& s = FrameService::instance();
        const QImage a = noise(64, 64), b = a.mirrored(true, false);
        int asked = 0;
        const auto inputs = [&] {
            ++asked;
            return std::pair(a, b);
        };
        const int before = s.runs();
        const auto first = eventually(warpRequest("k", 0.5f), inputs);
        QVERIFY(first);
        QCOMPARE(*first, b);
        QCOMPARE(s.runs(), before + 1);
        QCOMPARE(asked, 1);
        // Kept: no inputs, no run. Also after the memory is dropped (disk).
        QVERIFY(s.frame(warpRequest("k", 0.5f), inputs, false));
        s.unload();
        const auto disk = s.frame(warpRequest("k", 0.5f), inputs, false);
        QVERIFY(disk);
        QCOMPARE(*disk, b);
        QCOMPARE(asked, 1);
        QVERIFY(s.cacheBytes() > 0);
        // Another weight or another source is another picture.
        QVERIFY(eventually(warpRequest("k", 0.25f), inputs));
        QVERIFY(eventually(warpRequest("other", 0.5f), inputs));
        QCOMPARE(asked, 3);
        // The size limit removes files.
        s.setCacheLimit(1);
        QVERIFY(eventually(warpRequest("k3", 0.5f), inputs));
        QCOMPARE(s.cacheBytes(), qint64(0));
    }

    void cancelEndsAWait()
    {
        FrameService& s = FrameService::instance();
        const QImage a = noise(64, 64);
        const std::atomic<bool> cancelled {true};
        s.setTileSize(16, 4); // several parts, so there is a place to stop between them
        const auto result = s.frame(warpRequest("c", 0.5f),
            [&] { return std::pair(a, a); }, true, &cancelled);
        QVERIFY(!result || *result == a); // finished first or given up, never half a picture
        QTRY_COMPARE(s.progress().waiting, 0);
        s.cancel();
        QCOMPARE(s.progress().waiting, 0);
    }

    void speedWarpViewerAndExport()
    {
        Compositor gpu;
        if (!gpu.isGpu() || m_boxVideo.isEmpty())
            QFAIL("skipped: no OpenGL or no ffmpeg");
        TimelineData tl = emptyTimeline(320, 180);
        ClipData c = mediaClip(tl, QStringLiteral("v"), 0, 50, 0, 1'000'000);
        c.speed = 0.5;
        c.retimeProcess = RetimeProcess::SpeedWarp;
        addClip(tl, TrackType::Video, 0, c);
        auto media = std::make_shared<MediaPathMap>();
        media->insert(QStringLiteral("v"), m_boxVideo);
        const auto shot = snap(tl);
        const auto boxLeft = [](const QImage& image) {
            for (int x = 0; x < image.width(); ++x) {
                if (qGray(image.pixel(x, 90)) > 200)
                    return x;
            }
            return -1;
        };
        const int x0 = boxLeft(rendered(gpu, shot, media, 10, true));
        QVERIFY(x0 >= 0);
        // Without the model: Optical Flow, the box halfway.
        FrameService::instance().setBackendFactory({});
        if (!FrameService::instance().available(FrameModel::SpeedWarp))
            QVERIFY(std::abs(boxLeft(rendered(gpu, shot, media, 11, true)) - (x0 + 4)) <= 1);
        // With the model a render waits for its picture (here: the next frame), and the viewer
        // then shows exactly the same.
        FrameService::instance().setBackendFactory(fakeFactory());
        const QImage exported = rendered(gpu, shot, media, 11, true);
        QCOMPARE(boxLeft(exported), x0 + 8);
        QCOMPARE(rendered(gpu, shot, media, 11, false), exported);
        // Exact source frames need no model.
        const int runs = FrameService::instance().runs();
        QCOMPARE(boxLeft(rendered(gpu, shot, media, 12, true)), x0 + 8);
        QCOMPARE(FrameService::instance().runs(), runs);
    }

    void superScaleFactors()
    {
        QCOMPARE(aiframes::superScaleFactor(0, 640, 1920), 1);
        QCOMPARE(aiframes::superScaleFactor(kSuperScaleAuto, 640, 1920), 3);
        QCOMPARE(aiframes::superScaleFactor(kSuperScaleAuto, 720, 1920), 3);
        QCOMPARE(aiframes::superScaleFactor(kSuperScaleAuto, 1920, 1920), 1);
        QCOMPARE(aiframes::superScaleFactor(kSuperScaleAuto, 100, 1920), 4);
        QCOMPARE(aiframes::superScaleFactor(2, 1920, 1920), 2);
    }

    void superScaleViewerAndExport()
    {
        Compositor gpu;
        if (!gpu.isGpu() || m_boxVideo.isEmpty())
            QFAIL("skipped: no OpenGL or no ffmpeg");
        TimelineData tl = emptyTimeline(640, 360);
        ClipData c = mediaClip(tl, QStringLiteral("v"), 0, 20, 0, 1'000'000);
        c.attributes.superScale = kSuperScaleAuto;
        c.attributes.superScaleSharpness = 0;
        addClip(tl, TrackType::Video, 0, c);
        auto media = std::make_shared<MediaPathMap>();
        media->insert(QStringLiteral("v"), m_boxVideo);
        const auto shot = snap(tl);
        const auto midGreys = [](const QImage& image) {
            int n = 0;
            for (int x = 0; x < image.width(); ++x) {
                const int g = qGray(image.pixel(x, 180));
                n += g > 30 && g < 225;
            }
            return n;
        };
        const int runs = FrameService::instance().runs();
        const QImage exported = rendered(gpu, shot, media, 3, true);
        QVERIFY(FrameService::instance().runs() > runs); // 320x180 goes to the model in parts
        QCOMPARE(midGreys(exported), 0); // the stand-in repeats pixels: hard edges
        QCOMPARE(rendered(gpu, shot, media, 3, false), exported);
        // Without the model the clip is scaled as before (soft edges).
        FrameService::instance().setBackendFactory({});
        if (!FrameService::instance().available(FrameModel::SuperScale))
            QVERIFY(midGreys(rendered(gpu, shot, media, 3, true)) > 0);
    }

    void superScaleIsSaved()
    {
        TimelineData tl = emptyTimeline();
        ClipData c = mediaClip(tl, QStringLiteral("v"), 0, 20, 0, 1'000'000);
        QVERIFY(!serialization::clipToJson(c).contains(QLatin1String("attributes")));
        c.attributes.superScale = 3;
        c.attributes.superScaleSharpness = 2;
        const ClipData back = serialization::clipFromJson(serialization::clipToJson(c));
        QCOMPARE(back.attributes, c.attributes);
    }

    void speedWarpIsSavedAndUndone()
    {
        Project p;
        p.beginEdit(QStringLiteral("Place"));
        TimelineData& data = p.timeline()->mutableData();
        ClipData c = mediaClip(data, QStringLiteral("v"), 0, 40, 0, 1'000'000);
        const quint64 id = c.id;
        addClip(data, TrackType::Video, 0, c);
        p.endEdit();
        p.beginEdit(QStringLiteral("Retime Process"));
        QVERIFY(rops::setProcess(p.timeline()->mutableData(), id, RetimeProcess::SpeedWarp));
        p.endEdit();
        const ClipData changed = p.timeline()->data().videoTracks[0].clips[0];
        QCOMPARE(serialization::clipFromJson(serialization::clipToJson(changed)).retimeProcess,
            RetimeProcess::SpeedWarp);
        p.undo();
        QCOMPARE(p.timeline()->data().videoTracks[0].clips[0].retimeProcess,
            RetimeProcess::ProjectDefault);
    }
};

QTEST_MAIN(TestAiFrames)
#include "test_aiframes.moc"
