// SPDX-License-Identifier: GPL-3.0-or-later
// The AI tools with their REAL models, through the renderer and the services the program uses:
// Depth Map / Rack Focus / Relight, Speed Warp, Super Scale, Background Removal with the Keep /
// Remove brush and Magic Mask (specs 375, 382, 383, 353). Skipped unless KK_AI_DIR names a folder
// for the models (they are fetched into it by the program's own downloader, which checks size and
// SHA-256) and KK_AI_CLIP a short clip of Tears of Steel (CC BY 3.0, (c) Blender Foundation,
// mango.blender.org; 1280x534, from 0:25). KK_AI_OUT receives one contact sheet per feature.
// The "ai" input of .github/workflows/linux-build.yml runs it; nothing of it is in the repository.
#include "RenderTestUtil.h"
#include "aiframes/FrameModels.h"
#include "aiframes/FrameService.h"
#include "core/EffectRegistry.h"
#include "core/VideoEffectKeys.h"
#include "magicmask/MagicMaskModels.h"
#include "magicmask/MaskPropagation.h"
#include "matting/MatteService.h"
#include "matting/MatteStrokes.h"
#include "matting/ModelDownload.h"
#include "render/Compositor.h"

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QPainter>
#include <QProcess>
#include <QRandomGenerator>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

#include <algorithm>
#include <cmath>

using namespace kk;
using namespace kk::test;
using aiframes::FrameModel;
using aiframes::FrameService;
using matting::MatteService;
namespace k = kk::fxkeys;

namespace {

constexpr int kW = 1280, kH = 534;

/// Peak resident memory since the last reset, MiB (Linux; 0 elsewhere).
void resetPeak()
{
    QFile f(QStringLiteral("/proc/self/clear_refs"));
    if (f.open(QIODevice::WriteOnly))
        f.write("5");
}

long peakMiB()
{
    QFile f(QStringLiteral("/proc/self/status"));
    if (!f.open(QIODevice::ReadOnly))
        return 0;
    for (const QByteArray& line : f.readAll().split('\n'))
        if (line.startsWith("VmHWM:"))
            return line.mid(6).trimmed().split(' ').value(0).toLong() / 1024;
    return 0;
}

double difference(const QImage& a, const QImage& b, QRect area = {})
{
    if (a.size() != b.size() || a.isNull())
        return 1e9;
    if (area.isNull())
        area = a.rect();
    double sum = 0;
    for (int y = area.top(); y <= area.bottom(); ++y) {
        for (int x = area.left(); x <= area.right(); ++x) {
            const QRgb p = a.pixel(x, y), q = b.pixel(x, y);
            sum += std::abs(qRed(p) - qRed(q)) + std::abs(qGreen(p) - qGreen(q))
                + std::abs(qBlue(p) - qBlue(q));
        }
    }
    return sum / (3.0 * area.width() * area.height());
}

/// Mean step between neighbours: how much fine detail an area has.
double detail(const QImage& a, const QRect& area)
{
    double sum = 0;
    for (int y = area.top(); y <= area.bottom(); ++y)
        for (int x = area.left(); x <= area.right(); ++x)
            sum += std::abs(qGray(a.pixel(x + 1, y)) - qGray(a.pixel(x, y)))
                + std::abs(qGray(a.pixel(x, y + 1)) - qGray(a.pixel(x, y)));
    return sum / (double(area.width()) * area.height());
}

/// Difference of the edge pictures: how far the fine detail is from the original's.
double edgeDifference(const QImage& a, const QImage& b)
{
    double sum = 0;
    for (int y = 0; y + 1 < a.height(); ++y) {
        for (int x = 0; x + 1 < a.width(); ++x) {
            const int g = qGray(a.pixel(x, y)), h = qGray(b.pixel(x, y));
            const int ax = qGray(a.pixel(x + 1, y)) - g, ay = qGray(a.pixel(x, y + 1)) - g;
            const int bx = qGray(b.pixel(x + 1, y)) - h, by = qGray(b.pixel(x, y + 1)) - h;
            sum += std::abs(std::hypot(ax, ay) - std::hypot(bx, by));
        }
    }
    return sum / (double(a.width() - 1) * (a.height() - 1));
}

int median(const QImage& a, QPoint at, int radius = 8)
{
    std::vector<int> v;
    for (int y = at.y() - radius; y <= at.y() + radius; ++y)
        for (int x = at.x() - radius; x <= at.x() + radius; ++x)
            v.push_back(qGray(a.pixel(x, y)));
    std::nth_element(v.begin(), v.begin() + std::ptrdiff_t(v.size() / 2), v.end());
    return v[v.size() / 2];
}

/// A moving picture with known motion: a fixed textured wall, a textured disc that moves 16 px
/// right and a square that moves 10 px up per step of @p t.
QImage scene(int t, const QImage& wall, const QImage& cloth)
{
    QImage out = wall.copy();
    QPainter p(&out);
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(Qt::NoPen);
    QBrush brush(cloth);
    brush.setTransform(QTransform::fromTranslate(60 + 16 * t, 190));
    p.setBrush(brush);
    p.drawEllipse(QPointF(140 + 16 * t, 270), 90, 90);
    QBrush second(cloth.mirrored(true, true));
    second.setTransform(QTransform::fromTranslate(900, 330 - 10 * t));
    p.setBrush(second);
    p.drawRect(900, 330 - 10 * t, 150, 150);
    return out;
}

QImage texture(int w, int h, int cell, quint32 seed)
{
    QRandomGenerator random(seed);
    QImage small((w + cell - 1) / cell, (h + cell - 1) / cell, QImage::Format_RGB32);
    for (int y = 0; y < small.height(); ++y)
        for (int x = 0; x < small.width(); ++x)
            small.setPixel(x, y,
                qRgb(random.bounded(40, 215), random.bounded(40, 215), random.bounded(40, 215)));
    return small.scaled(w, h, Qt::IgnoreAspectRatio, Qt::SmoothTransformation)
        .convertToFormat(QImage::Format_RGB32);
}

bool ffmpeg(const QStringList& arguments)
{
    QProcess process;
    process.setProcessChannelMode(QProcess::ForwardedChannels);
    process.start(QStringLiteral("ffmpeg"),
        QStringList {QStringLiteral("-y"), QStringLiteral("-v"), QStringLiteral("error")}
            + arguments);
    return process.waitForFinished(600000) && process.exitCode() == 0;
}

/// PNG files n000.png... of a folder as a lossless 25 fps video.
bool encode(const QString& folder, const QString& out)
{
    return ffmpeg({QStringLiteral("-framerate"), QStringLiteral("25"), QStringLiteral("-i"),
        folder + QStringLiteral("/n%03d.png"), QStringLiteral("-c:v"), QStringLiteral("ffv1"),
        QStringLiteral("-pix_fmt"), QStringLiteral("yuv444p"), out});
}

} // namespace

class TestAiReal : public QObject
{
    Q_OBJECT

    QTemporaryDir m_tmp;
    QString m_out;
    std::unique_ptr<Compositor> m_gpu;
    std::shared_ptr<MediaPathMap> m_media = std::make_shared<MediaPathMap>();
    QVector<QImage> m_real; ///< the clip's frames, 1280x534

    QString file(const QString& name) const { return m_tmp.filePath(name); }

    void sheet(const QString& name, const QVector<std::pair<QString, QImage>>& tiles,
        int columns = 3)
    {
        if (m_out.isEmpty() || tiles.isEmpty())
            return;
        const int w = 640;
        int h = 0;
        for (const auto& t : tiles)
            if (!t.second.isNull())
                h = std::max(h, t.second.height() * w / t.second.width());
        const int rows = int((tiles.size() + columns - 1) / columns);
        QImage page(w * columns, rows * (h + 22), QImage::Format_RGB32);
        page.fill(QColor(30, 30, 30));
        QPainter p(&page);
        p.setRenderHint(QPainter::SmoothPixmapTransform);
        p.setPen(Qt::white);
        for (int i = 0; i < tiles.size(); ++i) {
            const int x = (i % columns) * w, y = (i / columns) * (h + 22);
            p.drawText(x + 6, y + 16, tiles[i].first);
            if (!tiles[i].second.isNull())
                p.drawImage(QRect(x, y + 22, w, tiles[i].second.height() * w
                                    / tiles[i].second.width()),
                    tiles[i].second);
        }
        p.end();
        page.save(m_out + QLatin1Char('/') + name + QStringLiteral(".png"));
    }

    QImage render(const ClipData& clip, int64_t frame, QSize size)
    {
        TimelineData tl = emptyTimeline(size.width(), size.height());
        ClipData c = clip;
        c.id = tl.allocateId();
        addClip(tl, TrackType::Video, 0, std::move(c));
        RenderRequest rq {snap(tl), m_media, frame, QSize(), Quality::Full, OutputImage};
        rq.waitForAi = true;
        const RenderedFramePtr out = m_gpu->renderAsync(std::move(rq)).get();
        return out && out->ok ? out->image.convertToFormat(QImage::Format_RGB32) : QImage();
    }

    static ClipData clipOf(const char* media, double speed = 1.0)
    {
        ClipData c;
        c.kind = ClipKind::Media;
        c.mediaId = QLatin1String(media);
        c.duration = 90;
        c.speed = speed;
        return c;
    }

    static EffectInstance effect(const char* id)
    {
        return EffectRegistry::instance().createEffect(QLatin1String(id), 900);
    }

private slots:
    void initTestCase()
    {
        const QString models = qEnvironmentVariable("KK_AI_DIR");
        if (models.isEmpty())
            QSKIP("KK_AI_DIR is not set");
        const QString clip = qEnvironmentVariable("KK_AI_CLIP");
        QVERIFY2(QFile::exists(clip), "KK_AI_CLIP");
        m_out = qEnvironmentVariable("KK_AI_OUT");
        if (!m_out.isEmpty())
            QVERIFY(QDir().mkpath(m_out));
        QVERIFY(m_tmp.isValid());
        QVERIFY(QDir().mkpath(models));
        matting::setModelsDirectoryForTests(models);
        MatteService::instance().setCacheRoot(file(QStringLiteral("mattes")));
        FrameService::instance().setCacheRoot(file(QStringLiteral("frames")));
        FrameService::instance().setCacheLimit(qint64(2) << 30);

        QVector<matting::ModelInfo> wanted {matting::depthModel(), matting::defaultModel(),
            aiframes::frameModel(FrameModel::SpeedWarp),
            aiframes::frameModel(FrameModel::SuperScale)};
        wanted += magicmask::sam2Models();
        for (const matting::ModelInfo& info : std::as_const(wanted)) {
            if (matting::isInstalled(info))
                continue;
            matting::ModelDownload job(info);
            QSignalSpy done(&job, &matting::ModelDownload::finished);
            job.start();
            QVERIFY2(done.wait(900000), qPrintable(info.name));
            QVERIFY2(done.first().at(0).toBool(), qPrintable(done.first().at(1).toString()));
        }

        m_gpu = std::make_unique<Compositor>();
        QVERIFY2(m_gpu->isGpu(), "OpenGL is needed");

        // The clip's frames, and the videos the features are tried on.
        QVERIFY(QDir().mkpath(file(QStringLiteral("real"))));
        QVERIFY(ffmpeg({QStringLiteral("-i"), clip, QStringLiteral("-frames:v"),
            QStringLiteral("32"), QStringLiteral("-vf"), QStringLiteral("scale=1280:534"),
            QStringLiteral("-start_number"), QStringLiteral("0"),
            file(QStringLiteral("real/n%03d.png"))}));
        for (int i = 0; i < 32; ++i) {
            QImage image(file(QStringLiteral("real/n%1.png").arg(i, 3, 10, QLatin1Char('0'))));
            QVERIFY(!image.isNull());
            m_real.append(image.convertToFormat(QImage::Format_RGB888));
        }
        QVERIFY(encode(file(QStringLiteral("real")), file(QStringLiteral("full.mkv"))));
        QVERIFY(QDir().mkpath(file(QStringLiteral("half"))));
        for (int i = 0; i < 16; ++i)
            QVERIFY(m_real[2 * i].save(
                file(QStringLiteral("half/n%1.png").arg(i, 3, 10, QLatin1Char('0')))));
        QVERIFY(encode(file(QStringLiteral("half")), file(QStringLiteral("half.mkv"))));
        m_media->insert(QStringLiteral("full"), file(QStringLiteral("full.mkv")));
        m_media->insert(QStringLiteral("half"), file(QStringLiteral("half.mkv")));
        QVERIFY(QDir().mkpath(file(QStringLiteral("quarter"))));
        for (int i = 0; i < 8; ++i)
            QVERIFY(m_real[4 * i].save(
                file(QStringLiteral("quarter/n%1.png").arg(i, 3, 10, QLatin1Char('0')))));
        QVERIFY(encode(file(QStringLiteral("quarter")), file(QStringLiteral("quarter.mkv"))));
        m_media->insert(QStringLiteral("quarter"), file(QStringLiteral("quarter.mkv")));
    }

    /// Every feature starts without the others' models, so its peak memory is its own.
    void init()
    {
        MatteService::instance().unload();
        FrameService::instance().unload();
        resetPeak();
        qInfo("memory before: %ld MiB", peakMiB());
    }

    void cleanupTestCase()
    {
        m_gpu.reset();
        matting::setModelsDirectoryForTests({});
    }

    void depthRackFocusRelight()
    {
        auto& service = MatteService::instance();
        const QSize size(kW, kH);
        ClipData c = clipOf("full");
        c.effects = {effect(fxid::DepthMap)};
        c.effects[0].params.setBase(k::DepthSteady, 0);
        resetPeak();
        QElapsedTimer timer;
        timer.start();
        const QImage map = render(c, 5, size);
        const qint64 first = timer.restart();
        const QImage next = render(c, 6, size);
        const qint64 perFrame = timer.restart();
        const int runs = service.runs();
        service.unload();
        QCOMPARE(render(c, 5, size), map);
        const qint64 cached = timer.elapsed();
        QCOMPARE(service.runs(), runs);
        qInfo("DEPTH first %lld ms (with model load), per frame %lld ms, from cache %lld ms, "
              "peak %ld MiB",
            qlonglong(first), qlonglong(perFrame), qlonglong(cached), peakMiB());
        qInfo("DEPTH flicker between two frames %.2f levels", difference(map, next));

        const QImage plain = render(clipOf("full"), 5, size);
        const int man = median(map, {460, 260}), woman = median(map, {835, 270});
        const int rail = median(map, {610, 450}, 4);
        const int house = median(map, {390, 55}), houses = median(map, {1200, 120});
        const int trees = median(map, {120, 150});
        qInfo("DEPTH grey: man %d woman %d rail post %d | house %d houses %d trees %d", man, woman,
            rail, house, houses, trees);
        QVERIFY(std::min({man, woman, rail}) > std::max({house, houses, trees}) + 30);

        ClipData focus = clipOf("full");
        focus.effects = {effect(fxid::RackFocus)};
        const double distance = 100.0 * (255 - (man + woman) / 2) / 255.0;
        focus.effects[0].params.setBase(k::FocusDistance, distance);
        focus.effects[0].params.setBase(k::FocusBlur, 24);
        timer.restart();
        const QImage near = render(focus, 5, size);
        const qint64 focusMs = timer.elapsed();
        focus.effects[0].params.setBase(k::FocusDistance, 100);
        const QImage far = render(focus, 5, size);
        const QRect back(1080, 40, 180, 200), body(420, 220, 90, 90);
        qInfo("RACK FOCUS on the people: background detail %.2f -> %.2f, man %.2f -> %.2f, "
              "%lld ms (llvmpipe)",
            detail(plain, back), detail(near, back), detail(plain, body), detail(near, body),
            qlonglong(focusMs));
        QVERIFY(detail(near, back) < 0.6 * detail(plain, back));
        QVERIFY(detail(near, body) > 0.85 * detail(plain, body));
        QVERIFY(detail(far, body) < 0.7 * detail(plain, body));

        ClipData light = clipOf("full");
        light.effects = {effect(fxid::Relight)};
        light.effects[0].params.setBase(k::LightX, 5);
        light.effects[0].params.setBase(k::LightStrength, 150);
        const QImage lit = render(light, 5, size);
        QVERIFY(difference(lit, plain) > 2.0);

        sheet(QStringLiteral("depth"),
            {{QStringLiteral("original"), plain}, {QStringLiteral("depth map"), map},
                {QStringLiteral("focus on the people"), near},
                {QStringLiteral("focus far"), far},
                {QStringLiteral("relight from the left"), lit},
                {QStringLiteral("focus: crop at 2x"), near.copy(620, 20, 320, 180)}});

        // Cancel: the whole clip is queued and stopped at once.
        service.queueRange(file(QStringLiteral("full.mkv")), 0.0, 1.2, matting::MatteQuality::Full,
            matting::MatteModel::Depth);
        QTest::qWait(1500);
        service.cancelBackground();
        QTRY_VERIFY_WITH_TIMEOUT(!service.busy(), 30000);
        QCOMPARE(service.backgroundProgress().total, 0);
    }

    void speedWarp()
    {
        const QImage wall = texture(kW, kH, 12, 1), cloth = texture(256, 256, 9, 2);
        QVERIFY(QDir().mkpath(file(QStringLiteral("gen"))));
        QVERIFY(QDir().mkpath(file(QStringLiteral("genhalf"))));
        for (int t = 0; t < 24; ++t) {
            const QString n = QStringLiteral("/n%1.png");
            QVERIFY(scene(t, wall, cloth)
                        .save(file(QStringLiteral("gen")) + n.arg(t, 3, 10, QLatin1Char('0'))));
            if (t % 2 == 0)
                QVERIFY(scene(t, wall, cloth)
                            .save(file(QStringLiteral("genhalf"))
                                + n.arg(t / 2, 3, 10, QLatin1Char('0'))));
        }
        QVERIFY(encode(file(QStringLiteral("gen")), file(QStringLiteral("gen.mkv"))));
        QVERIFY(encode(file(QStringLiteral("genhalf")), file(QStringLiteral("genhalf.mkv"))));
        m_media->insert(QStringLiteral("gen"), file(QStringLiteral("gen.mkv")));
        m_media->insert(QStringLiteral("genhalf"), file(QStringLiteral("genhalf.mkv")));

        auto& service = FrameService::instance();
        const QSize size(kW, kH);
        QVector<std::pair<QString, QImage>> tiles;
        // "step" frames of the true clip lie between two frames of the source; the middle one is
        // the hardest to make.
        for (const auto& [name, source, full, step] : {std::tuple("generated", "genhalf", "gen", 2),
                 std::tuple("film", "half", "full", 2),
                 std::tuple("film, twice the motion", "quarter", "full", 4)}) {
            double error[3] = {0, 0, 0};
            const RetimeProcess process[3] = {RetimeProcess::FrameBlend,
                RetimeProcess::OpticalFlow, RetimeProcess::SpeedWarp};
            QImage shown[3], truthShown;
            qint64 warpMs = 0;
            resetPeak();
            for (int k : {1, 2, 3}) {
                const int frame = step == 2 ? 6 * k - 1 : 8 * k - 2;
                const QImage truth = render(clipOf(full), frame, size);
                for (int i = 0; i < 3; ++i) {
                    ClipData c = clipOf(source, 1.0 / step);
                    c.retimeProcess = process[i];
                    QElapsedTimer timer;
                    timer.start();
                    const QImage out = render(c, frame, size);
                    if (i == 2)
                        warpMs += timer.elapsed();
                    error[i] += difference(out, truth) / 3.0;
                    if (k == 2) {
                        shown[i] = out;
                        truthShown = truth;
                    }
                }
            }
            qInfo("SPEED WARP %s: mean error against the true frame: blend %.3f, optical flow "
                  "%.3f, speed warp %.3f; %lld ms a frame, peak %ld MiB",
                name, error[0], error[1], error[2], qlonglong(warpMs / 3), peakMiB());
            tiles.append({QStringLiteral("%1: true middle frame").arg(QLatin1String(name)),
                truthShown});
            tiles.append({QStringLiteral("frame blend, error %1").arg(error[0], 0, 'f', 2),
                shown[0]});
            tiles.append({QStringLiteral("optical flow, error %1").arg(error[1], 0, 'f', 2),
                shown[1]});
            tiles.append({QStringLiteral("speed warp, error %1").arg(error[2], 0, 'f', 2),
                shown[2]});
            QVERIFY(error[2] < error[0]);
            // Small motion in film: optical flow is already nearly right, a tie is the honest result.
            QVERIFY(error[2] < error[1] * (step == 2 && full == std::string("full") ? 1.03 : 1.0));
        }
        sheet(QStringLiteral("speedwarp"), tiles, 4);

        ClipData c = clipOf("half", 0.5);
        c.retimeProcess = RetimeProcess::SpeedWarp;
        const QImage once = render(c, 11, size);
        const int runs = service.runs();
        service.unload();
        QElapsedTimer timer;
        timer.start();
        QCOMPARE(render(c, 11, size), once);
        QCOMPARE(service.runs(), runs);
        qInfo("SPEED WARP from the disk cache: %lld ms", qlonglong(timer.elapsed()));
    }

    void speedWarp4kSeamsAndCancel()
    {
        auto& service = FrameService::instance();
        const auto large = [&](int i) {
            return m_real[i]
                .scaled(3840, 2160, Qt::IgnoreAspectRatio, Qt::SmoothTransformation)
                .convertToFormat(QImage::Format_RGBA64_Premultiplied);
        };
        const auto inputs = [&] { return std::pair(large(0), large(4)); };
        aiframes::FrameRequest r;
        r.key = "4k-tiles";
        r.t = 0.5f;

        // Cancel first: a picture being made is stopped and not kept.
        QVERIFY(!service.frame(r, inputs, false));
        QTRY_VERIFY_WITH_TIMEOUT(service.progress().total > 0, 120000);
        service.cancel();
        QElapsedTimer timer;
        timer.start();
        QTRY_VERIFY_WITH_TIMEOUT(service.progress().waiting == 0, 300000);
        qInfo("SPEED WARP 4K cancel: stopped after %lld ms", qlonglong(timer.elapsed()));

        resetPeak();
        timer.restart();
        const auto tiled = service.frame(r, inputs, true);
        QVERIFY(tiled);
        qInfo("SPEED WARP 4K, 1024 px tiles: %lld ms, peak %ld MiB", qlonglong(timer.elapsed()),
            peakMiB());
        service.setTileSize(4096, 0);
        r.key = "4k-whole";
        resetPeak();
        timer.restart();
        const auto whole = service.frame(r, inputs, true);
        service.setTileSize(0, 0);
        QVERIFY(whole);
        const QImage a = tiled->convertToFormat(QImage::Format_RGB32);
        const QImage b = whole->convertToFormat(QImage::Format_RGB32);
        const QImage truth = large(2).convertToFormat(QImage::Format_RGB32);
        const double apart = difference(a, b);
        double worst = 0;
        QRect at;
        for (int y = 0; y + 64 <= a.height(); y += 64) {
            for (int x = 0; x + 64 <= a.width(); x += 64) {
                const double d = difference(a, b, QRect(x, y, 64, 64));
                if (d > worst) {
                    worst = d;
                    at = QRect(x, y, 64, 64);
                }
            }
        }
        qInfo("SPEED WARP 4K whole frame: %lld ms, peak %ld MiB; tiled against whole: mean %.3f, "
              "worst 64 px block %.2f at %d,%d; against the true frame: tiled %.3f whole %.3f",
            qlonglong(timer.elapsed()), peakMiB(), apart, worst, at.x(), at.y(),
            difference(a, truth), difference(b, truth));
        const QRect crop = QRect(at.center() - QPoint(320, 180), QSize(640, 360)) & a.rect();
        sheet(QStringLiteral("speedwarp-4k-seams"),
            {{QStringLiteral("tiled"), a}, {QStringLiteral("whole frame"), b},
                {QStringLiteral("true frame"), truth}, {QStringLiteral("worst block, tiled"),
                                                           a.copy(crop)},
                {QStringLiteral("same, whole"), b.copy(crop)},
                {QStringLiteral("same, true"), truth.copy(crop)}});
        QVERIFY(apart < 2.0);
    }

    void superScale()
    {
        const QSize full(1280, 532), small(320, 133);
        QVERIFY(QDir().mkpath(file(QStringLiteral("sr"))));
        const QImage original = m_real[5].copy(0, 0, full.width(), full.height());
        QVERIFY(original.save(file(QStringLiteral("sr/big.png"))));
        const auto video = [&](const QString& filter, const QString& out) {
            return ffmpeg({QStringLiteral("-loop"), QStringLiteral("1"), QStringLiteral("-i"),
                file(QStringLiteral("sr/big.png")), QStringLiteral("-vf"), filter,
                QStringLiteral("-frames:v"), QStringLiteral("10"), QStringLiteral("-c:v"),
                QStringLiteral("ffv1"), QStringLiteral("-pix_fmt"), QStringLiteral("yuv444p"),
                file(out)});
        };
        QVERIFY(video(QStringLiteral("null"), QStringLiteral("orig.mkv")));
        QVERIFY(video(QStringLiteral("scale=320:133:flags=bicubic"), QStringLiteral("small.mkv")));
        QVERIFY(video(QStringLiteral("scale=320:133:flags=bicubic,scale=1280:532:flags=bicubic"),
            QStringLiteral("bicubic.mkv")));
        for (const char* n : {"orig", "small", "bicubic"})
            m_media->insert(QLatin1String(n), file(QLatin1String(n) + QStringLiteral(".mkv")));
        const QImage truth = render(clipOf("orig"), 0, full);
        const QImage bicubic = render(clipOf("bicubic"), 0, full);
        ClipData c = clipOf("small");
        c.attributes.superScale = 4;
        c.attributes.superScaleSharpness = 0;
        auto& service = FrameService::instance();
        resetPeak();
        QElapsedTimer timer;
        timer.start();
        const QImage scaled = render(c, 0, full);
        const qint64 ms = timer.restart();
        const int runs = service.runs();
        service.unload();
        QCOMPARE(render(c, 0, full), scaled);
        QCOMPARE(service.runs(), runs);
        qInfo("SUPER SCALE 320x133 x4: %lld ms, from cache %lld ms, peak %ld MiB", qlonglong(ms),
            qlonglong(timer.elapsed()), peakMiB());
        qInfo("SUPER SCALE against the original: pixel error bicubic %.3f, model %.3f; edge error "
              "bicubic %.3f, model %.3f",
            difference(bicubic, truth), difference(scaled, truth), edgeDifference(bicubic, truth),
            edgeDifference(scaled, truth));
        const QRect crop(720, 40, 320, 180);
        sheet(QStringLiteral("superscale"),
            {{QStringLiteral("original"), truth}, {QStringLiteral("bicubic"), bicubic},
                {QStringLiteral("Super Scale"), scaled},
                {QStringLiteral("original (crop)"), truth.copy(crop)},
                {QStringLiteral("bicubic (crop)"), bicubic.copy(crop)},
                {QStringLiteral("Super Scale (crop)"), scaled.copy(crop)}});
        if (!m_out.isEmpty()) {
            truth.save(m_out + QStringLiteral("/sr-truth.png"));
            scaled.save(m_out + QStringLiteral("/sr-model.png"));
            bicubic.save(m_out + QStringLiteral("/sr-bicubic.png"));
            render(clipOf("small"), 0, small).save(m_out + QStringLiteral("/sr-small.png"));
        }

        // 960x540 to 3840x2160: tiles against a run with larger tiles.
        const QImage in = m_real[5]
                              .scaled(960, 540, Qt::IgnoreAspectRatio, Qt::SmoothTransformation)
                              .convertToFormat(QImage::Format_RGBA64_Premultiplied);
        aiframes::FrameRequest r;
        r.model = FrameModel::SuperScale;
        r.outSize = QSize(3840, 2160);
        r.key = "4k-a";
        const auto inputs = [&] { return std::pair(in, QImage()); };
        resetPeak();
        timer.restart();
        const auto tiled = service.frame(r, inputs, true);
        QVERIFY(tiled);
        qInfo("SUPER SCALE to 4K: %lld ms, peak %ld MiB", qlonglong(timer.elapsed()), peakMiB());
        service.setTileSize(384, 32);
        r.key = "4k-b";
        const auto larger = service.frame(r, inputs, true);
        service.setTileSize(0, 0);
        QVERIFY(larger);
        const QImage a = tiled->convertToFormat(QImage::Format_RGB32);
        const QImage b = larger->convertToFormat(QImage::Format_RGB32);
        double worst = 0;
        QRect at;
        for (int y = 0; y + 32 <= a.height(); y += 32) {
            for (int x = 0; x + 32 <= a.width(); x += 32) {
                const double d = difference(a, b, QRect(x, y, 32, 32));
                if (d > worst) {
                    worst = d;
                    at = QRect(x, y, 32, 32);
                }
            }
        }
        qInfo("SUPER SCALE 4K, 192 px tiles against 384 px: mean %.3f, worst 32 px block %.2f",
            difference(a, b), worst);
        const QRect around = QRect(at.center() - QPoint(160, 90), QSize(320, 180)) & a.rect();
        sheet(QStringLiteral("superscale-4k-seams"),
            {{QStringLiteral("4K"), a}, {QStringLiteral("worst block, 192 px tiles"),
                                            a.copy(around)},
                {QStringLiteral("same, 384 px tiles"), b.copy(around)}});
        QVERIFY(difference(a, b) < 2.0);
    }

    void backgroundRemovalAndBrush()
    {
        auto& service = MatteService::instance();
        const QSize size(kW, kH);
        ClipData c = clipOf("full");
        c.effects = {effect(fxid::BackgroundRemoval)};
        c.effects[0].params.setStatic(k::BgOutput, fxchoice::BgMatte);
        resetPeak();
        QElapsedTimer timer;
        timer.start();
        const QImage matte = render(c, 5, size);
        const qint64 first = timer.restart();
        (void)render(c, 6, size);
        const qint64 perFrame = timer.restart();
        QTRY_VERIFY_WITH_TIMEOUT(!service.busy(), 60000); // the frames ahead are made as well
        const int runs = service.runs();
        service.unload();
        QCOMPARE(render(c, 6, size).isNull(), false);
        QCOMPARE(service.runs(), runs);
        qInfo("MATTE first %lld ms, per frame %lld ms, from cache %lld ms, peak %ld MiB",
            qlonglong(first), qlonglong(perFrame), qlonglong(timer.elapsed()), peakMiB());
        const QPoint man(460, 260), woman(835, 270), sky(1180, 140);
        qInfo("MATTE model: man %d woman %d background %d", median(matte, man),
            median(matte, woman), median(matte, sky));
        QVERIFY(median(matte, man) > 200);
        QVERIFY(median(matte, woman) > 200);
        QVERIFY(median(matte, sky) < 50);

        const auto stroke = [](matting::BrushStroke::Tool tool, QPoint from, QPoint to) {
            matting::BrushStroke s;
            s.tool = tool;
            s.range = matting::BrushStroke::Range::Clip;
            s.size = 0.07;
            s.softness = 0.2;
            s.points = {QPointF(from.x() / double(kW), from.y() / double(kH)),
                QPointF(to.x() / double(kW), to.y() / double(kH))};
            return s;
        };
        c.effects[0].params.setStatic(k::BgStrokes,
            matting::strokesToText({stroke(matting::BrushStroke::Tool::Remove, {460, 220},
                                        {460, 300}),
                stroke(matting::BrushStroke::Tool::Keep, {1180, 100}, {1180, 180})}));
        const QImage corrected = render(c, 5, size);
        QCOMPARE(service.runs(), runs); // strokes never run the model again
        QVERIFY(median(corrected, man) < 30);
        QVERIFY(median(corrected, sky) > 225);
        QCOMPARE(median(corrected, woman), median(matte, woman));
        c.effects[0].params.setStatic(k::BgOutput, fxchoice::BgForeground);
        const QImage cut = render(c, 5, size);
        sheet(QStringLiteral("matte"),
            {{QStringLiteral("original"), render(clipOf("full"), 5, size)},
                {QStringLiteral("model's matte"), matte},
                {QStringLiteral("after Remove (man) and Keep (right)"), corrected},
                {QStringLiteral("foreground with the strokes"), cut}},
            2);
    }

    void magicMask()
    {
        QStringList paths;
        for (const matting::ModelInfo& m : magicmask::sam2Models())
            paths << matting::modelPath(m);
        QString why;
        const auto segmenter = magicmask::createSam2Segmenter(paths, &why);
        QVERIFY2(segmenter, qPrintable(why));
        QVector<std::pair<QString, QImage>> tiles;
        const auto overlay = [](const QImage& frame, const QImage& mask) {
            QImage out = frame.convertToFormat(QImage::Format_RGB32);
            const QImage m = mask.scaled(out.size()).convertToFormat(QImage::Format_Grayscale8);
            for (int y = 0; y < out.height(); ++y) {
                auto* line = reinterpret_cast<QRgb*>(out.scanLine(y));
                for (int x = 0; x < out.width(); ++x)
                    if (m.constScanLine(y)[x] > 127)
                        line[x] = qRgb((qRed(line[x]) + 255) / 2, qGreen(line[x]) / 2,
                            qBlue(line[x]) / 2);
            }
            return out;
        };
        const auto run = [&](const QVector<QImage>& frames, QRect box,
                             const magicmask::ProgressFn& progress) {
            magicmask::PromptSet prompts;
            prompts.box = box;
            magicmask::PropagateOptions o;
            o.lastFrame = int(frames.size()) - 1;
            return magicmask::propagate(*segmenter, [&](int f) { return frames.value(f); },
                prompts, magicmask::Direction::Forward, o, progress);
        };

        // The generated disc: its true outline is known on every frame.
        const QImage wall = texture(kW, kH, 12, 1), cloth = texture(256, 256, 9, 2);
        QVector<QImage> generated;
        for (int t = 0; t < 12; ++t)
            generated.append(scene(t, wall, cloth).convertToFormat(QImage::Format_RGB888));
        const auto disc = run(generated, QRect(45, 175, 190, 190), {});
        QCOMPARE(disc.size(), generated.size());
        double worst = 1.0;
        for (int t = 0; t < 12; ++t) {
            const QImage m
                = disc[t].scaled(kW, kH).convertToFormat(QImage::Format_Grayscale8);
            long both = 0, either = 0;
            for (int y = 0; y < kH; ++y) {
                for (int x = 0; x < kW; ++x) {
                    const bool got = m.constScanLine(y)[x] > 127;
                    const bool is = std::hypot(x - (140.0 + 16 * t), y - 270.0) <= 90.0;
                    both += got && is;
                    either += got || is;
                }
            }
            worst = std::min(worst, double(both) / double(std::max(1L, either)));
        }
        qInfo("MAGIC MASK generated disc: worst overlap with the true outline %.3f", worst);
        tiles.append({QStringLiteral("disc, frame 0"), overlay(generated[0], disc[0])});
        tiles.append({QStringLiteral("disc, frame 11"), overlay(generated[11], disc[11])});
        QVERIFY(worst > 0.85);

        // The film: a box around the woman on the first frame.
        const QVector<QImage> film = m_real.mid(0, 24);
        resetPeak();
        QElapsedTimer timer;
        timer.start();
        const auto masks = run(film, QRect(680, 60, 310, 474), {});
        qInfo("MAGIC MASK film: %lld masks, %lld ms a frame, peak %ld MiB",
            qlonglong(masks.size()), qlonglong(timer.elapsed() / film.size()), peakMiB());
        QCOMPARE(masks.size(), film.size());
        for (int i : {0, 8, 16, 23}) {
            const QImage m = masks[i].scaled(kW, kH).convertToFormat(QImage::Format_Grayscale8);
            tiles.append({QStringLiteral("woman, frame %1").arg(i), overlay(film[i], masks[i])});
            QVERIFY2(median(m, {835, 270}) > 127, "the woman is in the mask");
            QVERIFY2(median(m, {460, 260}) < 127, "the man is not");
        }
        sheet(QStringLiteral("magicmask"), tiles, 3);

        const auto cancelled
            = run(film, QRect(680, 60, 310, 474), [](int done, int) { return done < 3; });
        QVERIFY2(cancelled.size() < 8, qPrintable(QString::number(cancelled.size())));
    }
};

QTEST_MAIN(TestAiReal)
#include "test_aireal.moc"
