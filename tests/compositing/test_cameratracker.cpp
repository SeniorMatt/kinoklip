// SPDX-License-Identifier: GPL-3.0-or-later
// Spec 305 end to end: a 3D scene filmed by a known Camera3D through our own Renderer3D, the
// features followed by the CameraTrackRunner, the camera solved and exported, and an object put
// on the ground through the exported camera compared with where it belongs. With
// KK_SCREENSHOT_DIR set, a contact sheet of the result is written there.
#include "../render/RenderTestUtil.h"
#include "CameraScenes.h"
#include "compositing/tracking/camera/CameraExport.h"
#include "compositing/tracking/camera/CameraTrackRunner.h"
#include "core/CompOps.h"
#include "core/NodeRegistry.h"
#include "render/CompScene3D.h"
#include "render/Compositor.h"

#include <QDir>
#include <QPainter>
#include <QSignalSpy>
#include <QTest>

#include <memory>

using namespace kk;
using namespace kk::test;
using namespace kk::camtrack;
namespace co = kk::compops;
namespace s3 = kk::render::scene3d;

namespace {

constexpr int kW = 960;
constexpr int kH = 540;
constexpr double kAov = 55;
constexpr double kGround = -0.7;

/// A textured plane of the filmed set.
quint64 addPlane(Composition& c, quint64 merge, const QString& port, double size, V3 at, V3 turn,
    int seed, double noiseScale)
{
    const quint64 noise = co::addNode(c, nodetypes::FastNoise, {});
    c.node(noise)->params.setBase(nodekeys::Scale, noiseScale);
    c.node(noise)->params.setBase(nodekeys::Detail, 6);
    c.node(noise)->params.setBase(nodekeys::Contrast, 2.5);
    c.node(noise)->params.setBase(nodekeys::Seed, seed);
    const quint64 plane = co::addNode(c, nodetypes::ImagePlane3D, {});
    co::connect(c, noise, 0, plane, nodeports::Texture);
    ParamSet& p = c.node(plane)->params;
    p.setBase(nodekeys::Size, size);
    p.setBase(nodekeys::TranslateX, at.x);
    p.setBase(nodekeys::TranslateY, at.y);
    p.setBase(nodekeys::TranslateZ, at.z);
    p.setBase(nodekeys::RotateX, turn.x);
    p.setBase(nodekeys::RotateY, turn.y);
    co::connect(c, plane, 0, merge, port);
    return plane;
}

/// The filmed set and its camera: Renderer3D into the MediaOut. @p footage is the Renderer3D.
Composition filmedSet(Motion m, quint64* footage)
{
    Composition c = co::defaultComposition();
    const quint64 merge = co::addNode(c, nodetypes::Merge3D, {});
    const quint64 wall = co::addNode(c, nodetypes::Merge3D, {});
    const quint64 things = co::addNode(c, nodetypes::Merge3D, {});
    const quint64 camera = co::addNode(c, nodetypes::Camera3D, {});
    co::connect(c, camera, 0, merge, nodeports::Scene1);
    co::connect(c, wall, 0, merge, nodeports::Scene2);
    co::connect(c, things, 0, merge, nodeports::Scene3);
    addPlane(c, wall, nodeports::Scene1, 7, {0, 0.6, -2.4}, {0, 0, 0}, 13, 22);
    addPlane(c, wall, nodeports::Scene2, 5, {0, kGround, 0.1}, {-90, 0, 0}, 47, 26);
    addPlane(c, things, nodeports::Scene1, 0.9, {-0.85, -0.35, -0.7}, {0, 28, 0}, 71, 40);
    addPlane(c, things, nodeports::Scene2, 0.8, {0.95, -0.4, 0.1}, {0, -32, 0}, 99, 40);
    addPlane(c, things, nodeports::Scene3, 0.6, {0.15, 0.25, -1.4}, {0, 10, 0}, 124, 45);
    CompNode* cam = c.node(camera);
    cam->params.setStatic(nodekeys::ViewBy, cameraviews::AngleOfView);
    cam->params.setBase(nodekeys::AngleOfView, kAov);
    for (int f = 0; f < kShotFrames; ++f) {
        const ShotCamera s = shotCamera(m, f);
        const std::pair<QString, double> keys[] = {{nodekeys::TranslateX, s.position.x},
            {nodekeys::TranslateY, s.position.y}, {nodekeys::TranslateZ, s.position.z},
            {nodekeys::RotateX, s.degrees.x}, {nodekeys::RotateY, s.degrees.y},
            {nodekeys::RotateZ, s.degrees.z}};
        for (const auto& [key, value] : keys)
            cam->params.animated(key, 0).setKey(f, value, Interp::Linear);
    }
    const quint64 renderer = co::addNode(c, nodetypes::Renderer3D, {});
    co::connect(c, merge, 0, renderer, nodeports::Input);
    co::connect(c, renderer, 0, c.mediaOutId, nodeports::Input);
    *footage = renderer;
    return c;
}

TimelineData compTimeline(const Composition& comp)
{
    TimelineData tl = emptyTimeline(kW, kH);
    ClipData clip = solidClip(tl, QColor(40, 40, 40), 0, kShotFrames);
    clip.composition = comp;
    addClip(tl, TrackType::Video, 0, clip);
    return tl;
}

QPointF project(const QMatrix4x4& viewProjection, QVector3D p)
{
    const QVector4D c = viewProjection.map(QVector4D(p, 1));
    return QPointF((c.x() / c.w() * 0.5 + 0.5) * kW, (0.5 - c.y() / c.w() * 0.5) * kH);
}

/// How well the tracks agree with the true camera: each is triangulated with the true poses.
void reportTracking(const TrackSet& set, Motion m, const QString& name)
{
    const double f = focalOf(kAov, kW);
    std::vector<double> errors;
    for (const Track& t : set.tracks) {
        M3 a;
        a.m.fill(0);
        V3 b;
        for (int fr = t.first; fr < t.end(); ++fr) {
            const ShotCamera c = shotCamera(m, fr);
            const size_t at = size_t(2 * (fr - t.first));
            const V3 d = camtrack::normalised(rotationOf(c.degrees)
                * V3 {(t.xy[at] - kW / 2.0) / f, -(t.xy[at + 1] - kH / 2.0) / f, -1});
            for (int r = 0; r < 3; ++r) {
                for (int col = 0; col < 3; ++col) {
                    const double v = (r == col ? 1.0 : 0.0) - d[r] * d[col];
                    a(r, col) += v;
                    b[r] += v * c.position[col];
                }
            }
        }
        const V3 c0 = camtrack::cross(a.row(1), a.row(2)), c1 = camtrack::cross(a.row(2), a.row(0)),
                 c2 = camtrack::cross(a.row(0), a.row(1));
        const double det = camtrack::det(a);
        if (std::abs(det) < 1e-12)
            continue;
        const V3 x = M3::cols((1 / det) * c0, (1 / det) * c1, (1 / det) * c2) * b;
        double squares = 0;
        for (int fr = t.first; fr < t.end(); ++fr) {
            double px = 0, py = 0;
            const size_t at = size_t(2 * (fr - t.first));
            if (seen(shotCamera(m, fr), x, f, 0, kW, kH, px, py))
                squares += std::pow(px - t.xy[at], 2) + std::pow(py - t.xy[at + 1], 2);
            else
                squares += 1e4;
        }
        errors.push_back(std::sqrt(squares / t.length()));
    }
    std::sort(errors.begin(), errors.end());
    if (errors.empty())
        return;
    const auto at = [&](double part) { return errors[size_t(part * double(errors.size() - 1))]; };
    qInfo() << name << "tracks" << errors.size() << "against the true camera, px: median" << at(0.5)
            << "75%" << at(0.75) << "90%" << at(0.9) << "99%" << at(0.99);
}

QMatrix4x4 viewProjectionOf(const CompNode& camera, int frame)
{
    const s3::Camera c = s3::cameraOf(camera, frame, QMatrix4x4());
    return s3::projectionMatrix(c, double(kW) / kH) * s3::viewMatrix(c);
}

} // namespace

class TestCameraTracker : public QObject
{
    Q_OBJECT
    std::unique_ptr<Compositor> m_comp;

    std::function<std::future<RenderedFramePtr>(int64_t)> frames(const Composition& c, quint64 node)
    {
        const TimelineData tl = compTimeline(c);
        const quint64 clip = tl.videoTracks[0].clips[0].id;
        const auto shared = snap(tl);
        Compositor* comp = m_comp.get();
        return [comp, shared, clip, node](int64_t f) {
            return comp->renderCompositionNode(shared, clip, node, f, {}, Quality::Full, OutputImage);
        };
    }

private slots:
    void initTestCase() { m_comp = std::make_unique<Compositor>(); }
    void cleanupTestCase() { m_comp.reset(); }

    void anObjectOnTheGroundStaysPut_data()
    {
        QTest::addColumn<int>("motion");
        QTest::addColumn<QString>("name");
        QTest::newRow("dolly") << int(Motion::Dolly) << QStringLiteral("dolly");
        QTest::newRow("orbit") << int(Motion::Orbit) << QStringLiteral("orbit");
        QTest::newRow("handheld") << int(Motion::Handheld) << QStringLiteral("handheld");
    }
    void anObjectOnTheGroundStaysPut()
    {
        QFETCH(int, motion);
        QFETCH(QString, name);
        const Motion m = Motion(motion);
        quint64 footage = 0;
        const Composition set = filmedSet(m, &footage);

        CameraTrackRunner runner;
        QSignalSpy tracked(&runner, &CameraTrackRunner::tracked);
        QSignalSpy progress(&runner, &CameraTrackRunner::progress);
        FeatureJob job;
        job.frames = kShotFrames;
        job.source = frames(set, footage);
        QVERIFY(runner.track(job));
        QVERIFY(runner.isRunning());
        QVERIFY(tracked.wait(240000));
        QVERIFY(tracked.first().first().toBool());
        QCOMPARE(progress.last().first().toInt(), 100);
        CameraData data;
        data.tracks = runner.trackResult();
        QVERIFY2(data.tracks.tracks.size() > 80, qPrintable(QString::number(data.tracks.tracks.size())));

        reportTracking(data.tracks, m, name);
        QSignalSpy solvedSpy(&runner, &CameraTrackRunner::solved);
        SolveOptions options;
        options.focalPx = focalOf(65, kW);
        QVERIFY(runner.solve(data.tracks, options));
        QVERIFY(solvedSpy.wait(240000));
        data.solve = runner.solveResult();
        const PoseErrors errors = poseErrors(data, m);
        const double f = focalOf(kAov, kW);
        const QString what = QStringLiteral("status %1, error %2 px, rotation %3 deg, position %4 %, focal %5 %, %6 points")
                                 .arg(int(data.solve.status))
                                 .arg(data.solve.averageError, 0, 'f', 3)
                                 .arg(errors.degrees, 0, 'f', 3)
                                 .arg(100 * errors.position, 0, 'f', 2)
                                 .arg(100 * (data.solve.focalPx / f - 1), 0, 'f', 2)
                                 .arg(data.solve.points.size());
        qInfo() << name << what;
        QVERIFY2(data.solve.status == SolveStatus::Ok, qPrintable(what));
        QVERIFY2(data.solve.averageError < 1.0, qPrintable(what));
        QVERIFY2(errors.degrees < 0.7, qPrintable(what));
        QVERIFY2(errors.position < 0.05, qPrintable(what));
        QVERIFY2(std::abs(data.solve.focalPx / f - 1) < 0.04, qPrintable(what));

        // The points on the ground, as the user would pick them.
        QSet<int> floor;
        QHash<int, double> error;
        for (const SolvedPoint& p : data.solve.points)
            error.insert(p.trackId, p.error);
        for (const Track& t : data.tracks.tracks) {
            if (!error.contains(t.id))
                continue;
            const ShotCamera a = shotCamera(m, t.first);
            const V3 ray = rotationOf(a.degrees) * V3 {(t.xy[0] - kW / 2.0) / f, -(t.xy[1] - kH / 2.0) / f, -1};
            if (ray.y > -0.02)
                continue;
            const V3 hit = a.position + ((kGround - a.position.y) / ray.y) * ray;
            double px = 0, py = 0;
            if (std::abs(hit.x) < 2.4 && seen(shotCamera(m, t.end() - 1), hit, f, 0, kW, kH, px, py)
                && std::hypot(px - t.xy[t.xy.size() - 2], py - t.xy.back()) < 1.0)
                floor.insert(t.id);
        }
        QVERIFY2(floor.size() >= 8, qPrintable(QString::number(floor.size())));
        QVERIFY(setGroundPlane(data, floor));

        Composition out = set;
        const quint64 tracker = co::addNode(out, nodetypes::CameraTracker, {});
        co::connect(out, footage, 0, tracker, nodeports::Input);
        co::connect(out, tracker, 0, out.mediaOutId, nodeports::Input);
        storeData(*out.node(tracker), data, true);
        ExportedNodes made;
        QVERIFY(exportCamera(out, tracker, &made));

        // A spot on the floor, picked in the first frame, carried through the exported camera.
        const V3 truth {0.1, kGround, -0.2};
        double px = 0, py = 0;
        QVERIFY(seen(shotCamera(m, 0), truth, f, 0, kW, kH, px, py));
        const QMatrix4x4 first = viewProjectionOf(*out.node(made.camera), 0);
        const QMatrix4x4 back = first.inverted();
        const float nx = float(px / kW * 2 - 1), ny = float(1 - py / kH * 2);
        const QVector3D a = back.map(QVector3D(nx, ny, -0.5f)), b = back.map(QVector3D(nx, ny, 0.5f));
        QVERIFY(std::abs(b.y() - a.y()) > 1e-9);
        const QVector3D spot = a + (b - a) * (-a.y() / (b.y() - a.y()));
        double worst = 0;
        QVector<QPointF> placed, wanted;
        for (int fr = 0; fr < kShotFrames; ++fr) {
            double tx = 0, ty = 0;
            QVERIFY(seen(shotCamera(m, fr), truth, f, 0, kW, kH, tx, ty));
            placed << project(viewProjectionOf(*out.node(made.camera), fr), spot);
            wanted << QPointF(tx, ty);
            worst = std::max(worst, QLineF(placed.last(), wanted.last()).length());
        }
        qInfo() << name << "object on the ground: worst distance" << worst << "px of 960 x 540";
        QVERIFY2(worst < 1.5, qPrintable(QStringLiteral("%1 px; %2").arg(worst).arg(what)));

        const QString shots = qEnvironmentVariable("KK_SCREENSHOT_DIR");
        if (shots.isEmpty())
            return;
        // A cube on the spot, rendered over the footage through the exported camera.
        const quint64 cube = co::addNode(out, nodetypes::Shape3D, {});
        ParamSet& p = out.node(cube)->params;
        p.setStatic(nodekeys::Shape, shapes3d::Cube);
        p.setBase(nodekeys::Size, 0.14);
        p.setStatic(nodekeys::Color, QColor(230, 60, 40));
        p.setBase(nodekeys::TranslateX, spot.x());
        p.setBase(nodekeys::TranslateY, spot.y() + 0.07);
        p.setBase(nodekeys::TranslateZ, spot.z());
        co::connect(out, cube, 0, made.merge3d, nodeports::Scene3);
        const auto picture = frames(out, 0);
        QImage sheet(3 * kW / 2, kH, QImage::Format_RGB32);
        sheet.fill(Qt::black);
        QPainter painter(&sheet);
        for (int i = 0; i < 6; ++i) {
            const int fr = i * (kShotFrames - 1) / 5;
            const RenderedFramePtr r = picture(fr).get();
            QVERIFY(r && r->ok);
            const QRect cell(i % 3 * kW / 2, i / 3 * kH / 2, kW / 2, kH / 2);
            painter.drawImage(cell, r->image);
            painter.setPen(QPen(Qt::green, 2));
            const QPointF at = cell.topLeft() + wanted[fr] / 2;
            painter.drawLine(at - QPointF(6, 0), at + QPointF(6, 0));
            painter.drawLine(at - QPointF(0, 6), at + QPointF(0, 6));
            painter.setPen(Qt::yellow);
            painter.drawText(cell.adjusted(6, 4, 0, 0), Qt::AlignTop,
                QStringLiteral("%1, frame %2, %3 px").arg(name).arg(fr).arg(
                    QLineF(placed[fr], wanted[fr]).length(), 0, 'f', 2));
        }
        painter.end();
        QDir().mkpath(shots);
        QVERIFY(sheet.save(QDir(shots).filePath(QStringLiteral("camera-tracker-%1.png").arg(name))));
    }

    void trackingCanBeCancelled()
    {
        quint64 footage = 0;
        const Composition set = filmedSet(Motion::Orbit, &footage);
        CameraTrackRunner runner;
        QSignalSpy tracked(&runner, &CameraTrackRunner::tracked);
        FeatureJob job;
        job.frames = kShotFrames;
        job.source = frames(set, footage);
        QVERIFY(runner.track(job));
        runner.cancel();
        QCOMPARE(tracked.count(), 1);
        QVERIFY(!tracked.first().first().toBool());
        QVERIFY(!runner.isRunning());
        QTest::qWait(300);
        QCOMPARE(tracked.count(), 1);

        QSignalSpy solvedSpy(&runner, &CameraTrackRunner::solved);
        QVERIFY(runner.solve(syntheticTracks(Motion::Orbit), {}));
        runner.cancel();
        QVERIFY(solvedSpy.wait(60000));
        QCOMPARE(runner.solveResult().status, SolveStatus::Cancelled);
    }

    void theExclusionMaskLeavesThingsOut()
    {
        tracking::GrayImage picture;
        picture.width = 320;
        picture.height = 180;
        picture.data.resize(320 * 180);
        std::mt19937 rng(5);
        for (int y = 0; y < 180; ++y)
            for (int x = 0; x < 320; ++x)
                picture.data[size_t(y * 320 + x)] = ((x / 7 + y / 9) % 2) * 0.6f + (rng() % 100) / 500.0f;
        tracking::GrayImage mask = picture;
        for (int y = 0; y < 180; ++y)
            for (int x = 0; x < 320; ++x)
                mask.data[size_t(y * 320 + x)] = x < 160 ? 1.0f : 0.0f;
        FeatureTracker tracker(100);
        for (int f = 0; f < 4; ++f)
            tracker.addFrame(picture, &mask);
        const TrackSet set = tracker.tracks(3);
        QVERIFY(set.tracks.size() > 10);
        for (const Track& t : set.tracks)
            QVERIFY(t.xy[0] >= 160);
    }

    // The same frame drawn again, also after others, is the same picture (the pictures on the
    // planes once came from an earlier frame on software OpenGL).
    void aFrameIsTheSamePictureEveryTime()
    {
        quint64 footage = 0;
        const Composition c = filmedSet(Motion::Orbit, &footage);
        const auto source = frames(c, footage);
        const RenderedFramePtr first = source(0).get();
        QVERIFY(first && first->ok);
        for (int f : {0, 1, 2, 0, 1, 0}) {
            const RenderedFramePtr again = source(f).get();
            QVERIFY(again && again->ok);
            if (f == 0)
                QVERIFY(again->image == first->image);
        }
    }

    void theRendererBendsLikeTheLens()
    {
        quint64 footage = 0;
        Composition c = filmedSet(Motion::Orbit, &footage);
        const auto straight = frames(c, footage)(0).get();
        c.node(footage)->params.setBase(nodekeys::LensK1, -0.15);
        const auto bent = frames(c, footage)(0).get();
        QVERIFY(straight && bent && straight->ok && bent->ok);
        const auto differ = [&](int x, int y) {
            return std::abs(qGray(straight->image.pixel(x, y)) - qGray(bent->image.pixel(x, y)));
        };
        QVERIFY(differ(kW / 2, kH / 2) < 25);
        int far = 0;
        for (int i = 0; i < 100; ++i)
            far += differ(40 + i % 10 * 12, 30 + i / 10 * 8) > 10 ? 1 : 0;
        QVERIFY(far > 20);
    }
};

int main(int argc, char** argv)
{
    return kk::test::glTestMain<TestCameraTracker>(argc, argv);
}
#include "test_cameratracker.moc"
