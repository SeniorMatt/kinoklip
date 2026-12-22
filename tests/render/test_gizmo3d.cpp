// SPDX-License-Identifier: GPL-3.0-or-later
// Spec 349, 350: the maths of the 3D viewer's handles and of moving a camera by navigating, and
// the placing, framing and fixed views of the 3D viewer.
#include "core/CompOps.h"
#include "core/NodeRegistry.h"
#include "render/CompScene3D.h"
#include "render/Gizmo3D.h"

#include <QTest>

#include <cmath>

using namespace kk;
namespace co = kk::compops;
namespace s3 = kk::render::scene3d;
namespace g3 = kk::render::gizmo3d;
namespace k = kk::nodekeys;

namespace {

g3::View viewOf(const s3::Camera& camera, const QSize& size = {320, 180})
{
    g3::View v;
    v.viewProj = s3::projectionMatrix(camera, double(size.width()) / size.height())
        * s3::viewMatrix(camera);
    v.eye = camera.model.column(3).toVector3D();
    v.forward = -camera.model.column(2).toVector3D().normalized();
    v.orthographic = camera.orthographic;
    v.rect = QRectF(QPointF(0, 0), QSizeF(size));
    return v;
}

g3::Values identity()
{
    return {{k::TranslateX, 0.0}, {k::TranslateY, 0.0}, {k::TranslateZ, 0.0}, {k::RotateX, 0.0},
        {k::RotateY, 0.0}, {k::RotateZ, 0.0}, {k::ScaleUniform, 1.0}, {k::ScaleX, 1.0},
        {k::ScaleY, 1.0}, {k::ScaleZ, 1.0}};
}

bool near(double a, double b, double tolerance = 1e-3)
{
    return std::abs(a - b) <= tolerance;
}

bool sameMatrix(const QMatrix4x4& a, const QMatrix4x4& b, float tolerance = 1e-3f)
{
    for (int r = 0; r < 4; ++r)
        for (int c = 0; c < 4; ++c)
            if (std::abs(a(r, c) - b(r, c)) > tolerance)
                return false;
    return true;
}

/// The middle of the line handle @p part.
QPointF middleOf(const QVector<g3::Shape>& shapes, g3::Part part)
{
    for (const g3::Shape& s : shapes)
        if (s.part == part && !s.area)
            return (s.points.first() + s.points.last()) / 2;
    return {};
}

} // namespace

class TestGizmo3D : public QObject
{
    Q_OBJECT
private slots:
    void moveAlongAnAxisFollowsThePointer()
    {
        const g3::View view = viewOf(s3::defaultCamera());
        const g3::Gizmo g = g3::gizmoFor(view, QMatrix4x4(), g3::Mode::Move, false);
        const auto shapes = g3::shapesOf(g, view);
        const QPointF on = middleOf(shapes, g3::Part::X);
        QCOMPARE(g3::hit(shapes, on), g3::Part::X);
        const g3::Values v = g3::dragged(
            g, view, g3::Part::X, on, on + QPointF(32, 10), identity(), QMatrix4x4(), false);
        QCOMPARE(v.size(), 1); // only X, whatever the pointer does across the axis
        QVERIFY2(near(v.value(k::TranslateX), 32 * view.unitsPerPixel({0, 0, 0}), 2e-3),
            qPrintable(QString::number(v.value(k::TranslateX))));
        const g3::Values snapped = g3::dragged(
            g, view, g3::Part::X, on, on + QPointF(57, 0), identity(), QMatrix4x4(), true);
        const double s = snapped.value(k::TranslateX);
        QVERIFY(s > 0 && near(std::remainder(s, 0.1), 0));
    }

    void moveIsWrittenInTheParentsSpace()
    {
        const g3::View view = viewOf(s3::defaultCamera());
        QMatrix4x4 parent;
        parent.rotate(90, 0, 0, 1); // the parent's X points up
        const g3::Gizmo g = g3::gizmoFor(view, parent, g3::Mode::Move, false);
        const QPointF on = middleOf(g3::shapesOf(g, view), g3::Part::X);
        const g3::Values v = g3::dragged(
            g, view, g3::Part::X, on, on + QPointF(40, 0), identity(), parent, false);
        QVERIFY(v.value(k::TranslateY, 0) < -0.01); // world right is the parent's minus Y
        QVERIFY(!v.contains(k::TranslateX));
        // Local axes: the same handle moves along the parent's X.
        const g3::Gizmo local = g3::gizmoFor(view, parent, g3::Mode::Move, true);
        QVERIFY((local.axes[0] - QVector3D(0, 1, 0)).length() < 1e-4f);
    }

    void planeHandleMovesTwoAxes()
    {
        const g3::View view = viewOf(s3::defaultCamera());
        const g3::Gizmo g = g3::gizmoFor(view, QMatrix4x4(), g3::Mode::Move, false);
        const auto shapes = g3::shapesOf(g, view);
        QPointF centre;
        for (const g3::Shape& s : shapes)
            if (s.part == g3::Part::XY)
                centre = s.points.boundingRect().center();
        QCOMPARE(g3::hit(shapes, centre), g3::Part::XY);
        const g3::Values v = g3::dragged(
            g, view, g3::Part::XY, centre, centre + QPointF(20, -30), identity(), QMatrix4x4(), false);
        QVERIFY(v.value(k::TranslateX) > 0 && v.value(k::TranslateY) > 0);
        QVERIFY(!v.contains(k::TranslateZ));
    }

    void ringTurnsAboutItsAxis()
    {
        const g3::View view = viewOf(s3::defaultCamera());
        const g3::Gizmo g = g3::gizmoFor(view, QMatrix4x4(), g3::Mode::Rotate, false);
        const QPointF c = *view.project({0, 0, 0});
        const g3::Values v = g3::dragged(g, view, g3::Part::Z, c + QPointF(60, 0),
            c + QPointF(0, -60), identity(), QMatrix4x4(), false);
        QVERIFY2(near(v.value(k::RotateZ), 90, 0.01), qPrintable(QString::number(v.value(k::RotateZ))));
        QVERIFY(!v.contains(k::RotateX) && !v.contains(k::RotateY));
        const g3::Values snapped = g3::dragged(g, view, g3::Part::Z, c + QPointF(60, 0),
            c + QPointF(55, -22), identity(), QMatrix4x4(), true);
        QVERIFY(near(snapped.value(k::RotateZ), 15 * std::round(snapped.value(k::RotateZ) / 15)));
    }

    void eulerGivesTheSameTurnBack()
    {
        for (const QVector3D& e : {QVector3D(10, 20, 30), QVector3D(-170, 45, 100),
                 QVector3D(0, 90, 0), QVector3D(370, 0, 0), QVector3D(30, 135, -20)}) {
            QMatrix4x4 m;
            m.rotate(e.z(), 0, 0, 1);
            m.rotate(e.y(), 0, 1, 0);
            m.rotate(e.x(), 1, 0, 0);
            const QVector3D back = g3::eulerOf(m, e);
            QVERIFY2((back - e).length() < 0.1f,
                qPrintable(QStringLiteral("%1 %2 %3").arg(back.x()).arg(back.y()).arg(back.z())));
        }
    }

    void scaleGrowsWithTheDistanceFromTheCentre()
    {
        const g3::View view = viewOf(s3::defaultCamera());
        const g3::Gizmo g = g3::gizmoFor(view, QMatrix4x4(), g3::Mode::Scale, false);
        const QPointF c = *view.project({0, 0, 0});
        const g3::Values v = g3::dragged(g, view, g3::Part::X, c + QPointF(40, 0),
            c + QPointF(80, 0), identity(), QMatrix4x4(), false);
        QCOMPARE(v.size(), 1);
        QVERIFY(near(v.value(k::ScaleX), 2.0));
        const g3::Values all = g3::dragged(g, view, g3::Part::Centre, c, c + QPointF(50, 0),
            identity(), QMatrix4x4(), false);
        QVERIFY(near(all.value(k::ScaleUniform), 1.5));
    }

    void navigatingACameraMovesLikeTheFreeCamera()
    {
        s3::Orbit o;
        const QMatrix4x4 start = s3::orbitCamera(o).model;
        const auto turned = g3::navigated(start, o.distance, g3::Navigation::Orbit, 40, 16, 320, 39.6);
        QVERIFY(sameMatrix(turned.first, s3::orbitCamera(s3::orbited(o, 40, 16)).model));
        const auto moved = g3::navigated(start, o.distance, g3::Navigation::Pan, 25, -10, 320,
            s3::kDefaultAngleOfView);
        QVERIFY(sameMatrix(moved.first, s3::orbitCamera(s3::panned(o, 25, -10, 320)).model));
        const auto in = g3::navigated(start, o.distance, g3::Navigation::Zoom, 0, 2, 320, 39.6);
        QVERIFY(sameMatrix(in.first, s3::orbitCamera(s3::zoomed(o, 2)).model));
        QVERIFY(near(in.second, s3::zoomed(o, 2).distance));
        QMatrix4x4 parent;
        parent.translate(1, 2, 3);
        parent.rotate(33, 0, 1, 0);
        const g3::Values v = g3::cameraValues(turned.first, parent, identity());
        QMatrix4x4 local;
        local.translate(float(v.value(k::TranslateX)), float(v.value(k::TranslateY)),
            float(v.value(k::TranslateZ)));
        local.rotate(float(v.value(k::RotateZ)), 0, 0, 1);
        local.rotate(float(v.value(k::RotateY)), 0, 1, 0);
        local.rotate(float(v.value(k::RotateX)), 1, 0, 0);
        QVERIFY(sameMatrix(parent * local, turned.first));
    }

    void placingFramingAndFixedViews()
    {
        Composition c;
        const quint64 cube = co::addNode(c, nodetypes::Shape3D, {});
        c.node(cube)->params.setBase(k::TranslateX, 2);
        const quint64 merge = co::addNode(c, nodetypes::Merge3D, {});
        c.node(merge)->params.setBase(k::TranslateY, 3);
        co::connect(c, cube, 0, merge, nodeports::Scene1);
        const auto at = s3::placementOf(c, merge, cube, 0);
        QVERIFY(at);
        QVERIFY((at->world.column(3).toVector3D() - QVector3D(2, 3, 0)).length() < 1e-4f);
        QVERIFY((at->parent.column(3).toVector3D() - QVector3D(0, 3, 0)).length() < 1e-4f);
        const auto box = s3::boundsOf(c, merge, cube, 0, {320, 180}, {320, 180}, 1.0);
        QVERIFY(box);
        QVERIFY((box->centre() - QVector3D(2, 3, 0)).length() < 1e-4f);
        const s3::Orbit framed = s3::framed(s3::Orbit(), *box, 320.0 / 180.0);
        QVERIFY((framed.target - QVector3D(2, 3, 0)).length() < 1e-4f);
        for (int view : {s3::TopView, s3::FrontView, s3::RightView}) {
            s3::Orbit o = framed;
            o.view = view;
            QVERIFY(s3::orbitCamera(o).orthographic);
            const QImage picture = s3::viewerNode(c, merge, 0, {320, 180}, {320, 180}, 1.0, o, {});
            // The framed cube is in the middle of every view.
            QVERIFY2(picture.pixelColor(150, 80).lightness() > 150,
                qPrintable(QString::number(view)));
        }
        // Looking through a camera of the scene.
        const quint64 camera = co::addNode(c, nodetypes::Camera3D, {});
        co::connect(c, camera, 0, merge, nodeports::Scene2);
        s3::Orbit through;
        through.cameraNode = camera;
        const s3::Scene fixtures = s3::fixturesOf(c, merge, 0);
        QCOMPARE(fixtures.cameras.size(), 1);
        QVERIFY(sameMatrix(s3::viewerCamera(fixtures, through).model, fixtures.cameras[0].model));
    }
};

QTEST_MAIN(TestGizmo3D)
#include "test_gizmo3d.moc"
