// SPDX-License-Identifier: GPL-3.0-or-later
// Tests of Object Removal's AI fill (spec 354) with a stand-in model, so no model is needed: the
// camera motion between frames, background taken from other frames, what is never visible painted
// once and carried along, and the store of the made pictures.
#include "removal/FillMath.h"
#include "removal/FillModel.h"
#include "removal/FillService.h"
#include "removal/FillStore.h"

#include <QPainter>
#include <QRandomGenerator>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

#include <cmath>

using namespace kk::removal;

namespace {

constexpr int kW = 320, kH = 180;

/// A textured wall, wider than the picture, so a camera can pan over it.
const QImage& wall()
{
    static const QImage image = [] {
        QImage i(kW * 2, kH, QImage::Format_RGB32);
        QRandomGenerator random(7);
        QPainter p(&i);
        for (int y = 0; y < kH; y += 10)
            for (int x = 0; x < kW * 2; x += 10)
                p.fillRect(x, y, 10, 10,
                    QColor(random.bounded(40, 220), random.bounded(40, 220),
                        random.bounded(40, 220)));
        return i;
    }();
    return image;
}

QImage view(int pan)
{
    return wall().copy(pan, 0, kW, kH);
}

QImage mask(const QRect& r)
{
    QImage m(kW, kH, QImage::Format_Grayscale8);
    m.fill(0);
    QPainter p(&m);
    p.fillRect(r, Qt::white);
    return m;
}

/// Paints magenta, and counts how often it was asked.
class Magenta final : public Inpainter
{
public:
    explicit Magenta(int* calls)
        : m_calls(calls)
    { }
    QImage paint(const QImage& rgb, const QImage&) override
    {
        ++*m_calls;
        QImage out(rgb.size(), QImage::Format_RGB888);
        out.fill(QColor(255, 0, 255));
        return out;
    }

private:
    int* m_calls;
};

struct Result
{
    QVector<QImage> fills;
    int painted = 0;
};

/// Removes a red box that is at objectAt(i) on frame i of a camera panning panPerFrame px.
Result run(int count, int panPerFrame, const std::function<QRect(int)>& objectAt)
{
    Result r;
    r.fills.resize(count);
    QTemporaryDir work;
    Magenta model(&r.painted);
    FillJobInput in;
    in.count = count;
    in.chunk = 5;
    in.workDirectory = work.path();
    in.inpainter = &model;
    in.frame = [&](int i) {
        QImage f = view(i * panPerFrame);
        QPainter p(&f);
        p.fillRect(objectAt(i), QColor(220, 0, 0));
        p.end();
        return f;
    };
    in.hole = [&](int i, QSize) { return mask(objectAt(i)); };
    in.output = [&](int i, const QImage& fill) {
        r.fills[i] = fill;
        return true;
    };
    QString why;
    if (!fillSequence(in, &why))
        r.fills.clear();
    return r;
}

/// Mean difference between the fill and the real wall inside @p hole.
double error(const QImage& fill, int pan, const QRect& hole)
{
    const QImage truth = view(pan);
    double sum = 0;
    for (int y = hole.top(); y <= hole.bottom(); ++y)
        for (int x = hole.left(); x <= hole.right(); ++x) {
            const QRgb a = fill.pixel(x, y), b = truth.pixel(x, y);
            if (qAlpha(a) == 0)
                return 1000.0;
            sum += std::abs(qRed(a) - qRed(b)) + std::abs(qGreen(a) - qGreen(b))
                + std::abs(qBlue(a) - qBlue(b));
        }
    return sum / (3.0 * hole.width() * hole.height());
}

} // namespace

class TestObjectRemoval : public QObject
{
    Q_OBJECT
private slots:
    void theCameraMotionIsFound()
    {
        const QTransform pan = estimateMotion(view(40), view(46), {});
        QVERIFY2(std::abs(pan.dx() + 6.0) < 0.3, qPrintable(QString::number(pan.dx())));
        QVERIFY(std::abs(pan.dy()) < 0.3);
        QVERIFY(estimateMotion(view(40), view(40), {}).isIdentity());
    }

    void aGrownMaskReachesAsFarAsAsked()
    {
        const QImage m = grownMask(mask(QRect(100, 50, 10, 10)), 3);
        QCOMPARE(int(m.constScanLine(47)[97]), 255);
        QCOMPARE(int(m.constScanLine(46)[100]), 0);
        QCOMPARE(int(m.constScanLine(55)[113]), 0);
    }

    void backgroundSeenOnOtherFramesIsUsed_data()
    {
        QTest::addColumn<int>("pan");
        QTest::newRow("still camera") << 0;
        QTest::newRow("panning camera") << 3;
    }
    void backgroundSeenOnOtherFramesIsUsed()
    {
        QFETCH(int, pan);
        // A box walking across: every place it covers is visible earlier or later.
        const auto box = [](int i) { return QRect(20 + 14 * i, 60, 50, 60); };
        const Result r = run(16, pan, box);
        QCOMPARE(r.fills.size(), 16);
        QCOMPARE(r.painted, 0);
        for (int i : {0, 7, 15}) {
            const double e = error(r.fills[i], i * pan, box(i));
            QVERIFY2(e < 8.0, qPrintable(QStringLiteral("frame %1: %2").arg(i).arg(e)));
            QCOMPARE(qAlpha(r.fills[i].pixel(5, 5)), 0); // nothing outside the hole
        }
    }

    void whatNoFrameShowsIsPaintedOnceAndCarriedAlong()
    {
        const QRect box(130, 60, 50, 60); // never moves
        const Result r = run(12, 0, [box](int) { return box; });
        QCOMPARE(r.fills.size(), 12);
        QCOMPARE(r.painted, 1); // not once per frame: no flicker
        for (const QImage& f : r.fills)
            QCOMPARE(f.pixel(box.center()), qRgb(255, 0, 255));
    }

    void theStoreGivesTheNearestFrame()
    {
        QTemporaryDir dir;
        FillStore& store = FillStore::instance();
        store.setRoot(dir.path());
        QImage a(4, 4, QImage::Format_ARGB32);
        a.fill(qRgba(10, 20, 30, 255));
        const quint64 before = store.generation();
        store.put(5, 1000, a);
        QVERIFY(store.generation() != before);
        QVERIFY(store.get(5, 1012));
        QVERIFY(!store.get(5, 1100));
        QVERIFY(!store.get(6, 1000));
        store.setRoot(dir.path()); // a new session reads the disk
        QCOMPARE(store.count(5), 1);
        QCOMPARE(store.get(5, 1000)->pixel(1, 1), qRgba(10, 20, 30, 255));
        store.remove(5);
        QCOMPARE(store.count(5), 0);
    }

    void theServiceFillsTheStore()
    {
        QTemporaryDir dir;
        FillStore::instance().setRoot(dir.path());
        FillService& service = FillService::instance();
        int painted = 0;
        service.setInpainterFactory(
            [&painted](QString*) { return std::make_unique<Magenta>(&painted); });
        service.setFrameSource([](const QString&, int64_t) { return view(0); });
        FillRequest request;
        request.fillId = 9;
        request.ms = {0, 40, 80};
        request.hole = [](int, QSize) { return mask(QRect(10, 10, 20, 20)); };
        QSignalSpy spy(&service, &FillService::changed);
        QVERIFY(service.start(request));
        QTRY_VERIFY_WITH_TIMEOUT(!service.isRunning(), 20000);
        QCOMPARE(FillStore::instance().count(9), 3);
        QVERIFY(!service.message(9).isEmpty());
        service.setInpainterFactory({});
        service.setFrameSource({});
    }

    // Plate Follows Camera (spec 388): a pan with a zoom, the plate in the middle of the clip.
    void aCleanPlateFollowsAPanAndZoom()
    {
        constexpr int kFrames = 9, kPlate = 4;
        const auto seen = [](int t) {
            QImage i(kW, kH, QImage::Format_RGB32);
            i.fill(Qt::black);
            QPainter p(&i);
            p.setRenderHint(QPainter::SmoothPixmapTransform);
            const double zoom = 1.0 + 0.025 * t;
            p.translate(kW / 2.0, kH / 2.0);
            p.scale(zoom, zoom);
            p.translate(-kW / 2.0 - 9 * t, -kH / 2.0);
            p.drawImage(0, 0, wall());
            return i;
        };
        const QRect object(140, 70, 40, 40), hole = object.adjusted(-4, -4, 4, 4);
        std::vector<QImage> fills(kFrames);
        FillJobInput in;
        in.count = kFrames;
        in.plate = kPlate;
        in.frame = [&](int t) {
            QImage i = seen(t);
            if (t != kPlate) {
                QPainter p(&i);
                p.fillRect(object, Qt::red);
            }
            return i;
        };
        in.hole = [&](int, QSize) { return mask(hole); };
        in.output = [&](int t, const QImage& fill) {
            fills[size_t(t)] = fill;
            return true;
        };
        QString why;
        QVERIFY2(fillSequence(in, &why), qPrintable(why));
        for (int t = 0; t < kFrames; ++t) {
            const QImage truth = seen(t);
            double error = 0;
            int pixels = 0;
            for (int y = hole.top(); y <= hole.bottom(); ++y)
                for (int x = hole.left(); x <= hole.right(); ++x) {
                    const QColor a = fills[size_t(t)].pixelColor(x, y);
                    const QColor b = truth.pixelColor(x, y);
                    QCOMPARE(a.alpha(), 255);
                    error += std::abs(a.red() - b.red()) + std::abs(a.green() - b.green())
                        + std::abs(a.blue() - b.blue());
                    pixels += 3;
                }
            QVERIFY2(error / pixels < 14.0,
                qPrintable(QStringLiteral("frame %1: %2").arg(t).arg(error / pixels)));
            QCOMPARE(fills[size_t(t)].pixelColor(5, 5).alpha(), 0);
        }
    }

    // Moving Camera (spec 388): real background only, no model is asked for.
    void theServiceFillsAMovingCameraWithoutAModel()
    {
        QTemporaryDir dir;
        FillStore::instance().setRoot(dir.path());
        FillService& service = FillService::instance();
        int models = 0;
        service.setInpainterFactory([&models](QString*) {
            ++models;
            return std::unique_ptr<Inpainter>();
        });
        service.setFrameSource([](const QString&, int64_t) { return view(0); });
        FillRequest request;
        request.fillId = 10;
        request.ms = {0, 40, 80};
        request.hole = [](int, QSize) { return mask(QRect(10, 10, 20, 20)); };
        request.useModel = false;
        QVERIFY(service.start(request));
        QTRY_VERIFY_WITH_TIMEOUT(!service.isRunning(), 20000);
        QCOMPARE(models, 0);
        QCOMPARE(FillStore::instance().count(10), 3);
        service.setInpainterFactory({});
        service.setFrameSource({});
    }
};

QTEST_MAIN(TestObjectRemoval)
#include "test_objectremoval.moc"
