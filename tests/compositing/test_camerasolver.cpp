// SPDX-License-Identifier: GPL-3.0-or-later
// Spec 305: the camera solver on feature tracks of synthetic scenes with an exactly known camera,
// the data kept in the node, the ground / origin / scale settings and the export.
#include "CameraScenes.h"
#include "compositing/tracking/camera/CameraExport.h"
#include "core/CompOps.h"
#include "core/NodeRegistry.h"
#include "core/Serialization.h"
#include "render/CompScene3D.h"

#include <QJsonDocument>
#include <QTest>

using namespace kk;
using namespace kk::test;
using namespace kk::camtrack;
namespace co = kk::compops;

namespace {

CameraData solved(Motion m, const SyntheticOptions& o = {}, bool lens = false)
{
    CameraData data;
    data.tracks = syntheticTracks(m, o);
    SolveOptions options;
    options.focalPx = focalOf(65, o.width); // a wrong guess
    options.refineK1 = lens;
    data.solve = solveCamera(data.tracks, options);
    return data;
}

QByteArray summary(const CameraData& d, const PoseErrors& e, double trueFocal)
{
    return QStringLiteral("status %1, error %2 px, rotation %3 deg, position %4 %, focal %5 %, %6 frames, %7 points, %8 rejected")
        .arg(int(d.solve.status))
        .arg(d.solve.averageError, 0, 'f', 3)
        .arg(e.degrees, 0, 'f', 3)
        .arg(100 * e.position, 0, 'f', 2)
        .arg(100 * (d.solve.focalPx / trueFocal - 1), 0, 'f', 2)
        .arg(e.frames)
        .arg(d.solve.points.size())
        .arg(d.solve.rejected.size())
        .toUtf8();
}

/// Ids of solved points whose true place is on the floor (the synthetic scenes' y = -0.7).
QSet<int> floorIds(const CameraData& d, Motion m, const SyntheticOptions& o = {})
{
    QSet<int> out;
    const double f = focalOf(o.angleOfView, o.width);
    for (const Track& t : d.tracks.tracks) {
        const ShotCamera a = shotCamera(m, t.first);
        const V3 ray = rotationOf(a.degrees)
            * V3 {(t.xy[0] - o.width / 2.0) / f, -(t.xy[1] - o.height / 2.0) / f, -1};
        if (ray.y > -0.02)
            continue;
        const V3 hit = a.position + ((-0.7 - a.position.y) / ray.y) * ray;
        double px = 0, py = 0;
        const int last = t.end() - 1;
        if (seen(shotCamera(m, last), hit, f, o.k1, o.width, o.height, px, py)
            && std::hypot(px - t.xy[t.xy.size() - 2], py - t.xy.back()) < 1.0)
            out.insert(t.id);
    }
    return out;
}

} // namespace

class TestCameraSolver : public QObject
{
    Q_OBJECT
private slots:
    void solvesAKnownCamera_data()
    {
        QTest::addColumn<int>("motion");
        QTest::addColumn<double>("noise");
        QTest::addColumn<double>("outliers");
        QTest::addColumn<double>("moving");
        QTest::addColumn<double>("degrees");
        QTest::addColumn<double>("position");
        const auto row = [](const char* name, Motion m, double noise, double outliers, double moving,
                             double degrees, double position) {
            QTest::newRow(name) << int(m) << noise << outliers << moving << degrees << position;
        };
        row("dolly", Motion::Dolly, 0.15, 0, 0, 0.5, 0.03);
        row("orbit", Motion::Orbit, 0.15, 0, 0, 0.5, 0.03);
        row("handheld", Motion::Handheld, 0.15, 0, 0, 0.5, 0.03);
        row("orbit with noise", Motion::Orbit, 0.5, 0, 0, 1.0, 0.06);
        row("handheld with outliers", Motion::Handheld, 0.15, 0.1, 0, 0.7, 0.05);
        row("orbit with moving things", Motion::Orbit, 0.15, 0, 0.15, 0.7, 0.05);
    }
    void solvesAKnownCamera()
    {
        QFETCH(int, motion);
        QFETCH(double, noise);
        QFETCH(double, outliers);
        QFETCH(double, moving);
        QFETCH(double, degrees);
        QFETCH(double, position);
        SyntheticOptions o;
        o.noise = noise;
        o.outliers = outliers;
        o.moving = moving;
        const CameraData d = solved(Motion(motion), o);
        const PoseErrors e = poseErrors(d, Motion(motion));
        const double f = focalOf(o.angleOfView, o.width);
        const QByteArray what = summary(d, e, f);
        qInfo() << what;
        QVERIFY2(d.solve.status == SolveStatus::Ok, what);
        QVERIFY2(d.solve.averageError < 1.0, what);
        QVERIFY2(e.frames == kShotFrames, what);
        QVERIFY2(e.degrees < degrees, what);
        QVERIFY2(e.position < position, what);
        QVERIFY2(std::abs(d.solve.focalPx / f - 1) < 0.04, what);
    }

    void findsLensDistortion()
    {
        SyntheticOptions o;
        o.k1 = -0.08;
        const CameraData d = solved(Motion::Orbit, o, true);
        const PoseErrors e = poseErrors(d, Motion::Orbit);
        const QByteArray what = summary(d, e, focalOf(o.angleOfView, o.width))
            + " k1 " + QByteArray::number(d.solve.k1);
        qInfo() << what;
        QVERIFY2(d.solve.status == SolveStatus::Ok, what);
        QVERIFY2(std::abs(d.solve.k1 + 0.08) < 0.02, what);
        QVERIFY2(d.solve.averageError < 0.5, what);
    }

    void aTripodPanIsSolvedAsTurningOnly()
    {
        SyntheticOptions o;
        const CameraData d = solved(Motion::Pan, o);
        const PoseErrors e = poseErrors(d, Motion::Pan);
        const QByteArray what = summary(d, e, focalOf(o.angleOfView, o.width));
        qInfo() << what;
        QVERIFY2(d.solve.status == SolveStatus::RotationOnly, what);
        QVERIFY2(d.solve.averageError < 1.0, what);
        QVERIFY2(e.degrees < 0.4, what);
        QVERIFY2(std::abs(d.solve.focalPx / focalOf(o.angleOfView, o.width) - 1) < 0.04, what);
        // The exported camera does not leave its place.
        const SceneMapping map(d);
        QVERIFY(camtrack::norm(map.pose(kShotFrames - 1).position - map.pose(0).position) < 1e-9);
        CameraData copy = d;
        QSet<int> some;
        for (int i = 0; i < 3; ++i)
            some.insert(d.solve.points[size_t(i)].trackId);
        QVERIFY(!setGroundPlane(copy, some));
    }

    void refusesWhatCannotBeSolved()
    {
        SyntheticOptions o;
        o.points = 14;
        TrackSet few = syntheticTracks(Motion::Orbit, o);
        few.tracks.resize(std::min<size_t>(few.tracks.size(), 7));
        QCOMPARE(solveCamera(few, {}).status, SolveStatus::TooFewPoints);
        // Nothing but noise: no nonsense comes out.
        TrackSet junk = syntheticTracks(Motion::Orbit);
        std::mt19937 rng(3);
        for (Track& t : junk.tracks) {
            for (size_t i = 0; i < t.xy.size(); ++i)
                t.xy[i] = float(rng() % (i % 2 ? 540 : 960));
        }
        const SolveResult r = solveCamera(junk, {});
        QVERIFY2(!r.ok(), qPrintable(QStringLiteral("status %1 error %2").arg(int(r.status)).arg(r.averageError)));
    }

    void canBeCancelled()
    {
        std::atomic_bool cancel {true};
        SolveOptions options;
        options.cancel = &cancel;
        QCOMPARE(solveCamera(syntheticTracks(Motion::Orbit), options).status, SolveStatus::Cancelled);
        cancel = false;
        options.progress = [&cancel](int percent) {
            if (percent > 0)
                cancel = true;
        };
        QCOMPARE(solveCamera(syntheticTracks(Motion::Orbit), options).status, SolveStatus::Cancelled);
    }

    void groundOriginAndScale()
    {
        CameraData d = solved(Motion::Orbit);
        QVERIFY(d.solve.ok());
        const QSet<int> floor = floorIds(d, Motion::Orbit);
        QVERIFY(floor.size() > 10);
        const SceneMapping before(d);
        const double path = camtrack::norm(before.pose(39).position - before.pose(0).position);
        QVERIFY(setGroundPlane(d, floor));
        const SceneMapping map(d);
        for (V3 p : map.points(floor))
            QVERIFY2(std::abs(p.y) < 0.03, qPrintable(QString::number(p.y)));
        QVERIFY(map.pose(0).position.y > 0.2);
        QVERIFY(std::abs(camtrack::norm(map.pose(39).position - map.pose(0).position) - path) < 1e-6);
        const int one = *floor.begin();
        QVERIFY(setOrigin(d, {one}));
        QVERIFY(camtrack::norm(SceneMapping(d).points({one}).front()) < 1e-6);
        QSet<int> two {one};
        for (int id : floor) {
            if (two.size() < 2)
                two.insert(id);
        }
        QVERIFY(setScale(d, two, 2.5));
        const std::vector<V3> ends = SceneMapping(d).points(two);
        QVERIFY(std::abs(camtrack::norm(ends[0] - ends[1]) - 2.5) < 1e-6);
        QVERIFY(!setScale(d, floor, 1));
        QVERIFY(!setGroundPlane(d, two));
    }

    void dataSurvivesSaveAndLoadAndExportIsOneSetOfNodes()
    {
        CameraData d = solved(Motion::Dolly);
        QVERIFY(d.solve.ok());
        QCOMPARE(CameraData::decode(d.encode()).value(), d);
        QVERIFY(!CameraData::decode(QStringLiteral("not data")).has_value());
        QVERIFY(!CameraData::decode(d.encode().left(200)).has_value());

        Composition c = co::defaultComposition();
        quint64 in = 0;
        for (const CompNode& n : c.nodes) {
            if (n.type == nodetypes::MediaIn)
                in = n.id;
        }
        const quint64 tracker = co::addNodeAfter(c, nodetypes::CameraTracker, in).node;
        QVERIFY(!exportCamera(c, tracker));
        storeData(*c.node(tracker), d, true);
        // A trimmed head moves the keys, the anchor with them.
        c.node(tracker)->params.shiftKeys(-5);
        QCOMPARE(dataOffset(*c.node(tracker)), int64_t(-5));
        ExportedNodes made;
        QVERIFY(exportCamera(c, tracker, &made));
        QCOMPARE(c.node(c.mediaOutId)->inputs.value(nodeports::Input).nodeId, made.merge);
        QCOMPARE(c.node(made.merge)->inputs.value(nodeports::Background).nodeId, tracker);
        QCOMPARE(c.node(made.merge)->inputs.value(nodeports::Foreground).nodeId, made.renderer);
        // No node lies on another one (they are about 3.5 x 0.8 units large).
        for (const CompNode& a : c.nodes) {
            for (const CompNode& b : c.nodes) {
                if (a.id < b.id)
                    QVERIFY2(std::abs(a.position.x() - b.position.x()) >= 4 || std::abs(a.position.y() - b.position.y()) >= 1.5,
                        qPrintable(a.type + QStringLiteral(" on ") + b.type));
            }
        }
        const CompNode* camera = c.node(made.camera);
        QCOMPARE(camera->params.values.value(nodekeys::TranslateX).keys.size(), kShotFrames);
        QCOMPARE(camera->params.values.value(nodekeys::TranslateX).keys.first().frame, int64_t(-5));
        const qsizetype nodes = c.nodes.size();
        QVERIFY(exportCamera(c, tracker));
        QCOMPARE(c.nodes.size(), nodes);
        const QByteArray text = QJsonDocument(serialization::compositionToJson(c)).toJson();
        QCOMPARE(serialization::compositionFromJson(QJsonDocument::fromJson(text).object()), c);
        // The cloud is in the 3D scene and not drawn by the renderer.
        const render::scene3d::Scene scene = render::scene3d::buildScene(
            c, made.merge3d, 0, {320, 180}, {320, 180}, 1.0);
        QCOMPARE(scene.clouds.size(), 1);
        QVERIFY(scene.clouds.first().points.size() > 50);
        QVERIFY(scene.meshes.isEmpty());

        const QSet<int> gone {d.solve.points.front().trackId};
        QVERIFY(deleteTracks(c, tracker, gone));
        QCOMPARE(nodeData(*c.node(tracker))->tracks.tracks.size(), d.tracks.tracks.size() - 1);
        QVERIFY(!deleteTracks(c, tracker, gone));
    }
};

QTEST_GUILESS_MAIN(TestCameraSolver)
#include "test_camerasolver.moc"
